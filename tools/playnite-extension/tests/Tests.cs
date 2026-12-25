using System;
using System.Diagnostics;
using System.IO;
using Playnite.SDK.Models;
using SunshineLaunch;
using Xunit;

public class GameMatcherTests
{
    private static readonly Game Tinykin = new Game("Tinykin") { GameId = "1599020", IsInstalled = true };
    private static readonly Game Owned = new Game("Portal") { GameId = "a", IsInstalled = false, LastActivity = new DateTime(2026, 1, 1) };
    private static readonly Game Old = new Game("Portal") { GameId = "b", IsInstalled = true, LastActivity = new DateTime(2020, 1, 1) };
    private static readonly Game Recent = new Game("Portal") { GameId = "c", IsInstalled = true, LastActivity = new DateTime(2025, 1, 1) };
    private static readonly Game Numbered = new Game("1599020") { GameId = "d", IsInstalled = true };
    private static readonly Game[] Games = { Numbered, Owned, Old, Recent, Tinykin };

    [Fact]
    public void FindsByEachKindOfId()
    {
        Assert.Same(Tinykin, GameMatcher.Find(Games, Tinykin.Id.ToString()));
        Assert.Same(Tinykin, GameMatcher.Find(Games, "1599020"));
        Assert.Same(Tinykin, GameMatcher.Find(Games, " tinyKIN "));
    }

    [Fact]
    public void PrefersInstalledThenRecentlyPlayed()
    {
        Assert.Same(Recent, GameMatcher.Find(Games, "Portal"));
        Assert.Same(Owned, GameMatcher.Find(Games, "a"));
    }

    [Theory]
    [InlineData(null)]
    [InlineData(" ")]
    [InlineData("Tiny")]
    [InlineData("00000000-0000-0000-0000-000000000001")]
    public void FindsNothing(string text)
    {
        Assert.Null(GameMatcher.Find(Games, text));
    }
}

public class GameCloserTests
{
    [Theory]
    [InlineData(@"D:\Games\Tinykin\bin\game.exe", @"d:\games\tinykin\", true)]
    [InlineData(@"D:\Games\Tinykin 2\game.exe", @"D:\Games\Tinykin", false)]
    [InlineData(@"D:\Games\game.exe", @"D:\", false)]
    [InlineData(@"D:\Games\game.exe", "", false)]
    [InlineData(null, @"D:\Games", false)]
    public void OnlyClosesProgramsInTheGamesFolder(string file, string folder, bool inside)
    {
        Assert.Equal(inside, GameCloser.IsInside(file, folder));
    }

    [Fact]
    public void ClosesA64BitGameByItsFolder()
    {
        Assert.False(Environment.Is64BitProcess);
        var folder = Path.Combine(Path.GetTempPath(), "SunshineLaunchTest-" + Guid.NewGuid());
        Directory.CreateDirectory(folder);
        var game = Path.Combine(folder, "game.exe");
        // Sysnative is the 64-bit System32 as a 32-bit process sees it
        File.Copy(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "Sysnative", "ping.exe"), game);
        using (var process = Process.Start(new ProcessStartInfo(game, "-n 30 127.0.0.1") { UseShellExecute = false, CreateNoWindow = true }))
        {
            try
            {
                GameCloser.Close(0, DateTime.MinValue, folder, TimeSpan.FromMilliseconds(300));
                Assert.True(process.WaitForExit(3000));
            }
            finally
            {
                if (!process.HasExited)
                {
                    process.Kill();
                    process.WaitForExit();
                }
                Directory.Delete(folder, true);
            }
        }
    }

    [Fact]
    public void SeesA64BitGamesWindow()
    {
        var folder = Path.Combine(Path.GetTempPath(), "SunshineLaunchTest-" + Guid.NewGuid());
        Directory.CreateDirectory(folder);
        var game = Path.Combine(folder, "game.exe");
        File.Copy(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "Sysnative", "charmap.exe"), game);
        // Without its texts it exits before it shows a window
        foreach (var texts in Directory.GetFiles(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "Sysnative", "en-US"), "charmap.exe.mui"))
        {
            Directory.CreateDirectory(Path.Combine(folder, "en-US"));
            File.Copy(texts, Path.Combine(folder, "en-US", "game.exe.mui"));
        }
        Assert.False(GameCloser.IsShown(0, folder, 100, 100));
        using (var process = Process.Start(new ProcessStartInfo(game) { UseShellExecute = false }))
        {
            try
            {
                var shown = false;
                for (var i = 0; i < 100 && !shown; i++)
                {
                    System.Threading.Thread.Sleep(50);
                    shown = GameCloser.IsShown(0, folder, 100, 100);
                }
                Assert.True(shown);
                Assert.False(GameCloser.IsShown(0, folder, 20000, 100));
                Assert.True(GameCloser.IsShown(process.Id, "", 100, 100));
            }
            finally
            {
                if (!process.HasExited)
                {
                    process.Kill();
                    process.WaitForExit();
                }
                Directory.Delete(folder, true);
            }
        }
    }

    [Fact]
    public void SeesAGameEndAfterItsLauncher()
    {
        var folder = Path.Combine(Path.GetTempPath(), "SunshineLaunchTest-" + Guid.NewGuid());
        Directory.CreateDirectory(folder);
        var ping = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "Sysnative", "ping.exe");
        var launcher = Path.Combine(folder, "launcher.exe");
        var game = Path.Combine(folder, "game.exe");
        File.Copy(ping, launcher);
        File.Copy(ping, game);
        Process Run(string file, int seconds) =>
            Process.Start(new ProcessStartInfo(file, $"-n {seconds + 1} 127.0.0.1") { UseShellExecute = false, CreateNoWindow = true });
        try
        {
            var settle = TimeSpan.FromSeconds(1);
            Assert.False(GameCloser.WaitForEnd(0, DateTime.Now, folder, settle));

            using (var first = Run(launcher, 1))
            {
                var end = System.Threading.Tasks.Task.Run(() => GameCloser.WaitForEnd(0, DateTime.Now, folder, settle));
                first.WaitForExit();
                System.Threading.Thread.Sleep(300);
                using (var second = Run(game, 2))
                {
                    second.WaitForExit();
                    Assert.False(end.IsCompleted);
                    var watch = Stopwatch.StartNew();
                    Assert.True(end.Result);
                    Assert.InRange(watch.ElapsedMilliseconds, 500, 2500);
                }
            }
        }
        finally
        {
            Directory.Delete(folder, true);
        }
    }
}
