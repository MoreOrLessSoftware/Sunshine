using System;
using System.Diagnostics;
using System.Collections.Generic;
using System.IO;
using System.Linq;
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

public class GameListTests
{
    private static readonly Guid Racing = Guid.NewGuid();
    private static readonly Guid Cozy = Guid.NewGuid();
    private static readonly Guid Switch = Guid.NewGuid();
    private static readonly Dictionary<Guid, string> Names = new Dictionary<Guid, string> { { Racing, "Racing" }, { Cozy, "cozy\n" }, { Guid.Empty, " " }, { Switch, "Nintendo Switch" } };

    [Fact]
    public void ListsInstalledGamesThatAreNotHidden()
    {
        var played = new DateTime(2026, 12, 25, 12, 0, 0, DateTimeKind.Utc);
        var tinykin = new Game("Tinykin")
        {
            IsInstalled = true,
            Favorite = true,
            LastActivity = played.ToLocalTime(),
            // The last one was deleted
            CategoryIds = new List<Guid> { Racing, Cozy, Guid.Empty, Guid.NewGuid() },
            PlatformIds = new List<Guid> { Switch }
        };
        var plain = new Game("Plain") { IsInstalled = true };
        var games = GameList.Build(new[]
        {
            plain, new Game("Hidden") { IsInstalled = true, Hidden = true }, new Game("Owned"), new Game(" ") { IsInstalled = true }, tinykin
        }, Names);

        Assert.Equal(new[] { tinykin.Id.ToString(), plain.Id.ToString() }, games.Select(g => g.Id));
        Assert.Equal("Tinykin", games[0].Name);
        Assert.Equal(new[] { "cozy", "Nintendo Switch", "Racing" }, games[0].Categories);
        Assert.True(games[0].Favorite);
        Assert.Equal(new DateTimeOffset(played).ToUnixTimeSeconds(), games[0].LastPlayed);
        Assert.Empty(games[1].Categories);
        Assert.False(games[1].Favorite);
        Assert.Equal(0, games[1].LastPlayed);
    }

    [Fact]
    public void ListsNoMoreThanSunshineTakes()
    {
        Assert.Equal(10000, GameList.Build(Enumerable.Range(0, 10001).Select(i => new Game("Game " + i) { IsInstalled = true }), Names).Count);
        Assert.Equal("", GameList.Clean(null));
        Assert.Equal("a b", GameList.Clean("\ta\0b\r\n"));
        Assert.Equal(new string('x', 512), GameList.Clean(new string('x', 600)));
        // 4 bytes each, so the last one doesn't fit
        Assert.Equal("x" + string.Concat(Enumerable.Repeat("\U0001F3AE", 127)), GameList.Clean("x" + string.Concat(Enumerable.Repeat("\U0001F3AE", 128))));
    }

    [Fact]
    public void SavesOnlyChangesEvenWhileTheFileIsRead()
    {
        var folder = Path.Combine(Path.GetTempPath(), "SunshineLaunchTest-" + Guid.NewGuid());
        var file = Path.Combine(folder, "data", "games.json");
        try
        {
            Assert.True(GameList.Save(file, "Pok\u00e9mon"));
            Assert.False(GameList.Save(file, "Pok\u00e9mon"));
            var reader = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.Read);
            var release = System.Threading.Tasks.Task.Delay(300).ContinueWith(_ => reader.Dispose());
            Assert.True(GameList.Save(file, "new"));
            release.Wait();
            Assert.Equal("new", File.ReadAllText(file));
            Assert.Single(Directory.GetFiles(Path.GetDirectoryName(file)));
        }
        finally
        {
            Directory.Delete(folder, true);
        }
    }
}
