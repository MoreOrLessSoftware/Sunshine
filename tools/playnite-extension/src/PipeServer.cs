using System;
using System.IO;
using System.IO.Pipes;
using System.Security.AccessControl;
using System.Security.Principal;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Playnite.SDK;

namespace SunshineLaunch
{
    /// <summary>One client of the pipe.</summary>
    public class Connection
    {
        private readonly StreamWriter writer;

        public Connection(Stream stream)
        {
            writer = new StreamWriter(stream, new UTF8Encoding(false)) { NewLine = "\n", AutoFlush = true };
        }

        /// <summary>The game the client follows, or an empty ID for none yet.</summary>
        public Guid Game { get; set; }

        /// <summary>Send one JSON object. A client that left is ignored: its reader notices too.</summary>
        public void Send(object message)
        {
            var line = Playnite.SDK.Data.Serialization.ToJson(message, false);
            lock (writer)
            {
                try
                {
                    writer.WriteLine(line);
                }
                catch (Exception e) when (e is IOException || e is ObjectDisposedException || e is InvalidOperationException)
                {
                }
            }
        }
    }

    /// <summary>Serves the pipe to programs that run as the same user.</summary>
    public class PipeServer : IDisposable
    {
        public const string PipeName = "Sunshine.Playnite";
        private const int MaxClients = 8;
        private const int MaxLine = 16 * 1024;
        private static readonly ILogger logger = LogManager.GetLogger();

        private readonly CancellationTokenSource stop = new CancellationTokenSource();
        private readonly Action<Connection, string> onLine;
        private readonly Action<Connection> onClosed;

        public PipeServer(Action<Connection, string> onLine, Action<Connection> onClosed)
        {
            this.onLine = onLine;
            this.onClosed = onClosed;
        }

        public void Start()
        {
            Task.Run(AcceptAsync);
        }

        public void Dispose()
        {
            stop.Cancel();
        }

        private static NamedPipeServerStream Create()
        {
            var security = new PipeSecurity();
            security.AddAccessRule(new PipeAccessRule(WindowsIdentity.GetCurrent().User, PipeAccessRights.FullControl, AccessControlType.Allow));
            return new NamedPipeServerStream(PipeName, PipeDirection.InOut, MaxClients, PipeTransmissionMode.Byte, PipeOptions.Asynchronous, 0, 0, security);
        }

        private async Task AcceptAsync()
        {
            while (!stop.IsCancellationRequested)
            {
                NamedPipeServerStream pipe = null;
                try
                {
                    pipe = Create();
                    await pipe.WaitForConnectionAsync(stop.Token).ConfigureAwait(false);
                    var connected = pipe;
                    pipe = null;
                    var ignored = Task.Run(() => Serve(connected));
                }
                catch (OperationCanceledException)
                {
                    pipe?.Dispose();
                }
                catch (Exception e)
                {
                    pipe?.Dispose();
                    logger.Error(e, "Couldn't wait for a client of the Sunshine pipe");
                    await Task.Delay(1000).ConfigureAwait(false);
                }
            }
        }

        private void Serve(NamedPipeServerStream pipe)
        {
            var connection = new Connection(pipe);
            using (pipe)
            using (stop.Token.Register(pipe.Dispose))
            {
                try
                {
                    var reader = new StreamReader(pipe, new UTF8Encoding(false));
                    string line;
                    while ((line = reader.ReadLine()) != null && line.Length <= MaxLine)
                    {
                        onLine(connection, line);
                    }
                }
                catch (Exception e) when (e is IOException || e is ObjectDisposedException || e is OperationCanceledException)
                {
                }
                catch (Exception e)
                {
                    logger.Error(e, "A Sunshine request failed");
                }
                finally
                {
                    onClosed(connection);
                }
            }
        }
    }
}
