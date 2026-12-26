using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading;
using Playnite.SDK;
using Playnite.SDK.Data;
using Playnite.SDK.Models;

namespace SunshineLaunch
{
    /// <summary>Keeps a file with the list of games, which Sunshine reads whether Playnite is open or not.</summary>
    public class GameListWriter : IDisposable
    {
        public const string FileName = "games.json";
        // The library changes many times in a row, such as while it updates
        private static readonly TimeSpan Settle = TimeSpan.FromSeconds(2);
        private static readonly ILogger logger = LogManager.GetLogger();

        private readonly object writing = new object();
        private readonly IPlayniteAPI api;
        private readonly string file;
        private readonly Timer timer;
        private int pending;

        public GameListWriter(IPlayniteAPI api, string folder)
        {
            this.api = api;
            file = Path.Combine(folder, FileName);
            timer = new Timer(_ => WritePending());
        }

        public void Start()
        {
            api.Database.Games.ItemUpdated += (sender, args) => Schedule();
            api.Database.Games.ItemCollectionChanged += (sender, args) => Schedule();
            api.Database.Categories.ItemUpdated += (sender, args) => Schedule();
            api.Database.Categories.ItemCollectionChanged += (sender, args) => Schedule();
            api.Database.Platforms.ItemUpdated += (sender, args) => Schedule();
            api.Database.Platforms.ItemCollectionChanged += (sender, args) => Schedule();
            Schedule();
        }

        /// <summary>Write the last changes, as Playnite closes.</summary>
        public void Dispose()
        {
            timer.Dispose();
            WritePending();
        }

        private void Schedule()
        {
            // The first change sets the time, so a library that keeps changing is still written
            if (Interlocked.Exchange(ref pending, 1) == 0)
            {
                try
                {
                    timer.Change(Settle, Timeout.InfiniteTimeSpan);
                }
                catch (ObjectDisposedException)
                {
                }
            }
        }

        private void WritePending()
        {
            if (Interlocked.Exchange(ref pending, 0) == 0)
            {
                return;
            }
            try
            {
                // Outside the lock, which Playnite's own thread also takes as it closes
                var games = api.MainView.UIDispatcher.Invoke(() => GameList.Build(
                    api.Database.Games,
                    api.Database.Categories.Cast<DatabaseObject>().Concat(api.Database.Platforms).ToDictionary(o => o.Id, o => o.Name)));
                var text = Serialization.ToJson(new Dictionary<string, object> { { "games", games } }, false);
                lock (writing)
                {
                    if (GameList.Save(file, text))
                    {
                        logger.Info($"Listed {games.Count} games for Sunshine");
                    }
                }
            }
            catch (Exception e)
            {
                logger.Error(e, "Couldn't list the games for Sunshine");
            }
        }
    }
}
