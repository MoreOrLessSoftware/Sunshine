# Closes the game when the client quit the session while it was still running. Only a game that launch.ps1 started is
# closed, and there's nothing to do when the game ended by itself.

$ErrorActionPreference = 'Stop'
if (-not $env:SUNSHINE_PLUGIN_LAUNCH_ARGS) {
    exit 0
}
. (Join-Path $PSScriptRoot 'common.ps1')

if (-not (Test-Path -LiteralPath $startedFile)) {
    exit 0
}
$id = (Get-Content -LiteralPath $startedFile -Raw).Trim()
Remove-Item -LiteralPath $startedFile -Force
if ($env:SUNSHINE_PLUGIN_OPT_CLOSE_GAME -ne 'true') {
    exit 0
}

$game = Find-SteamGame $id
if (-not [SunshineSteamGame]::Find($game.Folder)) {
    Write-Output "$($game.Name) isn't running"
    exit 0
}
Write-Output "Closing $($game.Name)"
[SunshineSteamGame]::AskToClose($game.Folder)
# Within the 30 seconds Sunshine gives an undo script
$deadline = (Get-Date).AddSeconds(8)
while ([SunshineSteamGame]::Find($game.Folder) -and (Get-Date) -lt $deadline) {
    Start-Sleep -Milliseconds 200
}
$left = [SunshineSteamGame]::Find($game.Folder)
if ($left) {
    Write-Output "It didn't close by itself, so ending it"
    Stop-Process -Id $left -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 500
    if ([SunshineSteamGame]::Find($game.Folder)) {
        Write-Output "It couldn't be ended, such as when it runs as administrator"
    }
}
exit 0
