using System;
using System.Collections.Generic;
using System.Linq;
using Playnite.SDK.Models;

namespace SunshineLaunch
{
    /// <summary>Finds the game a client asked for.</summary>
    public static class GameMatcher
    {
        /// <summary>Find a game by its Playnite ID, its ID in its store or its name, in that order.</summary>
        /// <returns>The game, or null when none matches.</returns>
        public static Game Find(IEnumerable<Game> games, string text)
        {
            text = text?.Trim();
            if (string.IsNullOrEmpty(text))
            {
                return null;
            }

            var all = games.ToList();
            if (Guid.TryParse(text, out var id))
            {
                var game = all.FirstOrDefault(g => g.Id == id);
                if (game != null)
                {
                    return game;
                }
            }

            return Best(all.Where(g => string.Equals(g.GameId, text, StringComparison.OrdinalIgnoreCase)))
                ?? Best(all.Where(g => string.Equals(g.Name?.Trim(), text, StringComparison.CurrentCultureIgnoreCase)));
        }

        private static Game Best(IEnumerable<Game> matches)
        {
            return matches
                .OrderByDescending(g => g.IsInstalled)
                .ThenByDescending(g => g.LastActivity ?? DateTime.MinValue)
                .FirstOrDefault();
        }
    }
}
