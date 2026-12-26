using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using Playnite.SDK;
using Playnite.SDK.Data;
using Playnite.SDK.Events;
using Playnite.SDK.Models;
using Playnite.SDK.Plugins;

namespace SunshineLaunch
{
    /// <summary>Starts games for Sunshine's Playnite plugin, tells it when they end and lists them for it.</summary>
    public class SunshineLaunchPlugin : GenericPlugin
    {
        private static readonly ILogger logger = LogManager.GetLogger();
        private static readonly TimeSpan CloseGrace = TimeSpan.FromSeconds(8);
        private static readonly TimeSpan WindowTimeout = TimeSpan.FromMinutes(2);
        private static readonly TimeSpan EndSettle = TimeSpan.FromSeconds(1);

        /// <summary>A game Sunshine started.</summary>
        private class Launch
        {
            public int Pid;
            public DateTime StartedAt;
        }

        private readonly object sync = new object();
        private readonly List<Connection> followers = new List<Connection>();
        private readonly Dictionary<Guid, Launch> launches = new Dictionary<Guid, Launch>();
        private readonly PipeServer server;
        private GameListWriter list;

        public override Guid Id { get; } = Guid.Parse("6f0c1d1e-4a57-4c39-9a57-0f3f5b0f5a21");

        public SunshineLaunchPlugin(IPlayniteAPI api) : base(api)
        {
            Properties = new GenericPluginProperties { HasSettings = false };
            server = new PipeServer(OnLine, OnClosed);
        }

        public override void OnApplicationStarted(OnApplicationStartedEventArgs args)
        {
            server.Start();
            list = new GameListWriter(PlayniteApi, GetPluginUserDataPath());
            list.Start();
        }

        public override void OnApplicationStopped(OnApplicationStoppedEventArgs args)
        {
            server.Dispose();
            list?.Dispose();
        }

        public override void OnGameStarted(OnGameStartedEventArgs args)
        {
            lock (sync)
            {
                if (launches.TryGetValue(args.Game.Id, out var launch))
                {
                    launch.Pid = args.StartedProcessId;
                    launch.StartedAt = DateTime.Now;
                }
            }
            Tell(args.Game.Id, new { type = "started", pid = args.StartedProcessId });
            WatchWindow(args.Game, args.StartedProcessId);
        }

        public override void OnGameStopped(OnGameStoppedEventArgs args)
        {
            // Playnite turns HDR off again after a game it turned it on for
            Tell(args.Game.Id, new { type = "stopped", restoring = args.Game.EnableSystemHdr });
            Forget(args.Game.Id);
        }

        public override void OnGameStartupCancelled(OnGameStartupCancelledEventArgs args)
        {
            Tell(args.Game.Id, new { type = "cancelled" });
            Forget(args.Game.Id);
        }

        /// <summary>Say when the game's window is on the screen, for a client that follows it.</summary>
        private void WatchWindow(Game game, int pid)
        {
            bool Followed()
            {
                lock (sync)
                {
                    return followers.Any(c => c.Game == game.Id);
                }
            }

            var folder = PlayniteApi.ExpandGameVariables(game, game.InstallDirectory);
            Task.Run(async () =>
            {
                var until = DateTime.UtcNow + WindowTimeout;
                while (Followed() && DateTime.UtcNow < until)
                {
                    if (GameCloser.IsShown(pid, folder, 640, 360))
                    {
                        // Its first frames are often blank
                        await Task.Delay(500).ConfigureAwait(false);
                        Tell(game.Id, new { type = "shown" });
                        if (!game.EnableSystemHdr)
                        {
                            _ = Task.Factory.StartNew(() => WatchEnd(game.Id, pid, folder), TaskCreationOptions.LongRunning);
                        }
                        return;
                    }
                    await Task.Delay(100).ConfigureAwait(false);
                }
            });
        }

        /// <summary>Say when the game ends, which Playnite itself only checks for every few seconds.</summary>
        private void WatchEnd(Guid game, int pid, string folder)
        {
            if (GameCloser.WaitForEnd(pid, DateTime.Now, folder, EndSettle))
            {
                logger.Info("The game's processes are gone");
                Forget(game);
                Tell(game, new { type = "stopped", restoring = false });
            }
        }

        private void Forget(Guid game)
        {
            lock (sync)
            {
                launches.Remove(game);
            }
        }

        private void Tell(Guid game, object message)
        {
            List<Connection> following;
            lock (sync)
            {
                following = followers.Where(c => c.Game == game).ToList();
            }
            // A client that doesn't read mustn't hold Playnite up
            Task.Run(() => following.ForEach(c => c.Send(message)));
        }

        private void OnClosed(Connection connection)
        {
            lock (sync)
            {
                followers.Remove(connection);
            }
        }

        private void OnLine(Connection connection, string line)
        {
            if (!Serialization.TryFromJson<Request>(line, out var request) || (request?.Type != "start" && request?.Type != "stop"))
            {
                connection.Send(new { type = "error", message = "Unknown request" });
                return;
            }

            var dispatcher = PlayniteApi.MainView.UIDispatcher;
            var game = dispatcher.Invoke(() => GameMatcher.Find(PlayniteApi.Database.Games, request.Game));
            if (game == null)
            {
                connection.Send(new { type = "error", message = $"Playnite has no game '{request.Game}'" });
                return;
            }
            connection.Send(new { type = "found", id = game.Id, name = game.Name });

            lock (sync)
            {
                connection.Game = game.Id;
                if (!followers.Contains(connection))
                {
                    followers.Add(connection);
                }
            }

            if (request.Type == "start")
            {
                Start(connection, game);
            }
            else
            {
                Stop(connection, game);
            }
        }

        private void Start(Connection connection, Game game)
        {
            if (game.IsRunning)
            {
                connection.Send(new { type = "started", pid = 0 });
                WatchWindow(game, 0);
                return;
            }
            if (!game.IsInstalled)
            {
                // Playnite would offer to install it instead
                connection.Send(new { type = "error", message = $"'{game.Name}' isn't installed" });
                return;
            }

            logger.Info($"Starting {game.Name} for Sunshine");
            lock (sync)
            {
                launches[game.Id] = new Launch();
            }
            PlayniteApi.MainView.UIDispatcher.BeginInvoke(new Action(() => PlayniteApi.StartGame(game.Id)));
        }

        private void Stop(Connection connection, Game game)
        {
            Launch launch;
            lock (sync)
            {
                launches.TryGetValue(game.Id, out launch);
            }
            // A game that was already running before the stream isn't Sunshine's to close
            if (launch == null || !(game.IsRunning || game.IsLaunching))
            {
                connection.Send(new { type = "stopped" });
                return;
            }
            var folder = PlayniteApi.ExpandGameVariables(game, game.InstallDirectory);
            GameCloser.Close(launch.Pid, launch.StartedAt, folder, CloseGrace);
        }
    }
}
