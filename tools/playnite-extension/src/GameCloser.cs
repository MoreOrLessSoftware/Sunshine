using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using Playnite.SDK;

namespace SunshineLaunch
{
    /// <summary>Closes a game's processes: asks its windows to close first, then ends what's left.</summary>
    public static class GameCloser
    {
        private static readonly ILogger logger = LogManager.GetLogger();

        private const int ProcessQueryLimitedInformation = 0x1000;

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern IntPtr OpenProcess(int access, bool inherit, int pid);

        [DllImport("kernel32.dll")]
        private static extern bool CloseHandle(IntPtr handle);

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern bool QueryFullProcessImageName(IntPtr process, int flags, StringBuilder name, ref int size);

        /// <summary>Get a process's program file, or null when it can't be read.</summary>
        /// <remarks>Process.MainModule fails for 64-bit programs here, since Playnite 10 is 32-bit.</remarks>
        private static string PathOf(int pid)
        {
            var handle = OpenProcess(ProcessQueryLimitedInformation, false, pid);
            if (handle == IntPtr.Zero)
            {
                return null;
            }
            try
            {
                var name = new StringBuilder(32768);
                var size = name.Capacity;
                return QueryFullProcessImageName(handle, 0, name, ref size) ? name.ToString() : null;
            }
            finally
            {
                CloseHandle(handle);
            }
        }

        /// <summary>Check whether a program is in a folder or one below it.</summary>
        public static bool IsInside(string file, string folder)
        {
            if (string.IsNullOrWhiteSpace(file) || string.IsNullOrWhiteSpace(folder))
            {
                return false;
            }
            try
            {
                var root = Path.GetFullPath(folder).TrimEnd('\\', '/');
                // Never a whole drive
                return Path.GetPathRoot(root).TrimEnd('\\', '/') != root &&
                    Path.GetFullPath(file).StartsWith(root + "\\", StringComparison.OrdinalIgnoreCase);
            }
            catch (Exception e) when (e is ArgumentException || e is NotSupportedException || e is PathTooLongException)
            {
                return false;
            }
        }

        public static void Close(int startedPid, DateTime startedAt, string installFolder, TimeSpan grace)
        {
            var processes = Find(startedPid, startedAt, installFolder);
            logger.Info($"Closing for Sunshine: {string.Join(", ", processes.Select(p => $"{p.ProcessName} ({p.Id})"))}");
            foreach (var process in processes)
            {
                Try(() => process.CloseMainWindow());
            }

            var until = DateTime.UtcNow + grace;
            while (DateTime.UtcNow < until && processes.Any(IsRunning))
            {
                Thread.Sleep(200);
            }

            foreach (var process in Find(startedPid, startedAt, installFolder))
            {
                Try(process.Kill);
            }
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct Rect
        {
            public int Left, Top, Right, Bottom;
        }

        private delegate bool EnumWindowsProc(IntPtr window, IntPtr param);

        [DllImport("user32.dll")]
        private static extern bool EnumWindows(EnumWindowsProc callback, IntPtr param);

        [DllImport("user32.dll")]
        private static extern bool IsWindowVisible(IntPtr window);

        [DllImport("user32.dll")]
        private static extern bool IsIconic(IntPtr window);

        [DllImport("user32.dll")]
        private static extern bool GetClientRect(IntPtr window, out Rect rect);

        [DllImport("user32.dll")]
        private static extern int GetWindowThreadProcessId(IntPtr window, out int pid);

        /// <summary>Check whether a game has a window on the screen of at least a size, which leaves out splash screens.</summary>
        public static bool IsShown(int startedPid, string installFolder, int minWidth, int minHeight)
        {
            var shown = false;
            EnumWindows((window, param) =>
            {
                if (IsWindowVisible(window) && !IsIconic(window) && GetClientRect(window, out var rect) &&
                    rect.Right >= minWidth && rect.Bottom >= minHeight)
                {
                    GetWindowThreadProcessId(window, out var pid);
                    shown = (startedPid != 0 && pid == startedPid) || IsInside(PathOf(pid), installFolder);
                }
                return !shown;
            }, IntPtr.Zero);
            return shown;
        }

        /// <summary>Wait until a game's processes are gone and none has come in their place, as after a launcher.</summary>
        /// <returns>False when they can't be followed, such as those of a game that runs as administrator.</returns>
        public static bool WaitForEnd(int startedPid, DateTime startedAt, string installFolder, TimeSpan settle)
        {
            while (true)
            {
                var processes = Find(startedPid, startedAt, installFolder);
                if (processes.Count == 0)
                {
                    return false;
                }
                try
                {
                    processes.ForEach(p => p.WaitForExit());
                }
                catch (Exception e)
                {
                    logger.Warn(e, "Couldn't follow a game's process");
                    return false;
                }

                var until = DateTime.UtcNow + settle;
                var replaced = false;
                while (!replaced && DateTime.UtcNow < until)
                {
                    Thread.Sleep(100);
                    // Unlike Find, this also sees programs that run as administrator
                    replaced = Process.GetProcesses().Any(p => IsInside(PathOf(p.Id), installFolder));
                }
                if (!replaced)
                {
                    return true;
                }
            }
        }

        private static List<Process> Find(int startedPid, DateTime startedAt, string installFolder)
        {
            var own = Process.GetCurrentProcess().Id;
            return Process.GetProcesses().Where(process =>
            {
                try
                {
                    if (process.Id == own || process.HasExited)
                    {
                        return false;
                    }
                    // The ID may have gone to another process since
                    return (startedPid != 0 && process.Id == startedPid && process.StartTime <= startedAt) ||
                        IsInside(PathOf(process.Id), installFolder);
                }
                catch (Exception)
                {
                    // Not ours to look at, such as a system process
                    return false;
                }
            }).ToList();
        }

        private static bool IsRunning(Process process)
        {
            try
            {
                return !process.HasExited;
            }
            catch (Exception)
            {
                return false;
            }
        }

        private static void Try(Action action)
        {
            try
            {
                action();
            }
            catch (Exception e)
            {
                logger.Warn(e, "Couldn't close a process");
            }
        }
    }
}
