using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;
using Playnite.SDK.Data;
using Playnite.SDK.Models;

namespace SunshineLaunch
{
    /// <summary>A game as Sunshine lists it.</summary>
    public class ListedGame
    {
        [SerializationPropertyName("id")]
        public string Id { get; set; }

        [SerializationPropertyName("name")]
        public string Name { get; set; }

        [SerializationPropertyName("categories")]
        public List<string> Categories { get; set; }

        [SerializationPropertyName("favorite")]
        public bool Favorite { get; set; }

        /// <summary>In seconds since 1970, or 0 for never.</summary>
        [SerializationPropertyName("lastPlayed")]
        public long LastPlayed { get; set; }
    }

    /// <summary>Makes the list of games Sunshine's clients choose from.</summary>
    public static class GameList
    {
        // Sunshine takes no more than these
        private const int MaxGames = 10000;
        private const int MaxTextBytes = 512;

        /// <summary>List the installed games that aren't hidden.</summary>
        /// <param name="games">The library.</param>
        /// <param name="categoryNames">The names of the library's categories and platforms. A game's platforms are listed as categories too.</param>
        public static List<ListedGame> Build(IEnumerable<Game> games, IDictionary<Guid, string> categoryNames)
        {
            return games
                .Where(g => g.IsInstalled && !g.Hidden)
                .Select(g => new ListedGame
                {
                    Id = g.Id.ToString(),
                    Name = Clean(g.Name),
                    Categories = (g.CategoryIds ?? new List<Guid>())
                        .Concat(g.PlatformIds ?? new List<Guid>())
                        .Select(id => categoryNames.TryGetValue(id, out var name) ? Clean(name) : "")
                        .Where(name => name != "")
                        .Distinct()
                        .OrderBy(name => name, StringComparer.CurrentCultureIgnoreCase)
                        .ToList(),
                    Favorite = g.Favorite,
                    LastPlayed = ToUnixTime(g.LastActivity)
                })
                .Where(g => g.Name != "")
                .OrderByDescending(g => g.LastPlayed)
                .ThenBy(g => g.Id, StringComparer.Ordinal)
                .Take(MaxGames)
                .ToList();
        }

        /// <summary>Make a text one Sunshine takes: without control characters, and not too long.</summary>
        public static string Clean(string text)
        {
            text = new string((text ?? "").Select(c => char.IsControl(c) ? ' ' : c).ToArray()).Trim();
            while (Encoding.UTF8.GetByteCount(text) > MaxTextBytes)
            {
                // Both halves of a character that takes two
                var cut = text.Length > 1 && char.IsLowSurrogate(text[text.Length - 1]) ? 2 : 1;
                text = text.Substring(0, text.Length - cut);
            }
            return text.TrimEnd();
        }

        private static long ToUnixTime(DateTime? time)
        {
            // Playnite keeps local times
            return time == null || time.Value.Year < 1971 ? 0 : new DateTimeOffset(time.Value.ToUniversalTime()).ToUnixTimeSeconds();
        }

        /// <summary>Write a file whole, so a reader never sees half of it, unless it already has the text.</summary>
        /// <returns>Whether it was written.</returns>
        public static bool Save(string file, string text)
        {
            if (File.Exists(file) && File.ReadAllText(file) == text)
            {
                return false;
            }
            Directory.CreateDirectory(Path.GetDirectoryName(file));
            var temporary = file + ".tmp";
            File.WriteAllText(temporary, text, new UTF8Encoding(false));
            for (var attempt = 1; ; attempt++)
            {
                try
                {
                    if (File.Exists(file))
                    {
                        File.Replace(temporary, file, null);
                    }
                    else
                    {
                        File.Move(temporary, file);
                    }
                    return true;
                }
                catch (IOException) when (attempt < 5)
                {
                    // Someone is reading it
                    Thread.Sleep(200);
                }
            }
        }
    }
}
