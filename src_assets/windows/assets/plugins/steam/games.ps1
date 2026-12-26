# Lists the installed games for clients to choose from, with the user's Steam collections as their categories.

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')

$categories = @{}
$favorites = @{}
# Steam keeps its redistributables like a game
$left_out = @{ '228980' = $true }
foreach ($collection in Get-SteamCollection) {
    foreach ($app in $collection.Apps) {
        if ($collection.Id -eq 'favorite') {
            $favorites[$app] = $true
        } elseif ($collection.Id -eq 'hidden') {
            $left_out[$app] = $true
        } elseif ($collection.Name) {
            $categories[$app] = @($categories[$app] | Where-Object { $_ }) + $collection.Name
        }
    }
}

$games = @(foreach ($game in Get-SteamGame) {
    if (-not $game.Installed -or -not $game.Name -or $left_out[$game.Id]) {
        continue
    }
    $entry = [ordered]@{
        id = $game.Id
        name = $game.Name
        categories = [string[]]@($categories[$game.Id] | Where-Object { $_ })
        favorite = [bool]$favorites[$game.Id]
    }
    if ($game.LastPlayed) {
        $entry.lastPlayed = $game.LastPlayed
    }
    $entry
})
[IO.File]::WriteAllText($env:SUNSHINE_PLUGIN_GAMES_FILE, (ConvertTo-Json -InputObject @{ games = $games } -Depth 4 -Compress))
Write-Output "Listed $($games.Count) games"
