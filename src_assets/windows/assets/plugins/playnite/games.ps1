# Lists the installed games for clients to choose from. The extension keeps the list in a file while Playnite is open,
# so this doesn't open Playnite.

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')

$list = Join-Path (Get-PlayniteDataFolder (Get-PlayniteFolder)) "ExtensionsData\$extensionDataId\games.json"
if (-not (Test-Path -LiteralPath $list)) {
    throw "Playnite hasn't listed its games yet. Open it once, and check that Sunshine Launch is on in its add-ons."
}
# The extension replaces the file at times
for ($attempt = 1; ; $attempt++) {
    try {
        $text = [IO.File]::ReadAllText($list)
        break
    } catch {
        if ($attempt -eq 5) {
            throw
        }
        Start-Sleep -Milliseconds 200
    }
}
[IO.File]::WriteAllText($env:SUNSHINE_PLUGIN_GAMES_FILE, $text)
Write-Output "Listed the games from $list, last changed $((Get-Item -LiteralPath $list).LastWriteTime.ToString('s'))"
