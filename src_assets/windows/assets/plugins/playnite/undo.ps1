# Closes the game when the client quit the session while it was still running. The extension only closes a game that
# launch.ps1 started, and there's nothing to do when the game ended by itself.

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')

$game = Get-RequestedGame
if (-not $game -or $env:SUNSHINE_PLUGIN_OPT_CLOSE_GAME -ne 'true') {
    exit 0
}

$connection = Connect-Playnite 1000
if (-not $connection) {
    Write-Output "Playnite isn't running, so there's no game to close"
    exit 0
}
Send-Request $connection 'stop' $game
do {
    # Within the 30 seconds Sunshine gives an undo script
    $message = Read-Message $connection 20000
} while ($message.type -in 'found', 'started')
Write-Output "Closing the game: $($message.type) $($message.message)"
exit 0
