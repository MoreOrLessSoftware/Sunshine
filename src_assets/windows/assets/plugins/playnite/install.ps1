# Adds the Sunshine Launch extension, which comes with this plugin, to Playnite. Its source is in
# tools/playnite-extension in Sunshine's repository.

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
. (Join-Path $PSScriptRoot 'common.ps1')

$folder = Get-PlayniteFolder
$target = Join-Path (Get-PlayniteDataFolder $folder) "Extensions\$extensionId"
Write-Output "Found Playnite in $folder"

# It only loads extensions when it starts, and holds the files of one it has loaded
Stop-Playnite
New-Item -ItemType Directory -Force -Path $target | Out-Null
# Expand-Archive only takes names ending .zip
$package = Join-Path $env:SUNSHINE_PLUGIN_DATA_DIR 'SunshineLaunch.zip'
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'SunshineLaunch.pext') -Destination $package -Force
try {
    Expand-Archive -LiteralPath $package -DestinationPath $target -Force
} finally {
    Remove-Item -LiteralPath $package -Force -ErrorAction SilentlyContinue
}
Set-Content -LiteralPath (Join-Path $env:SUNSHINE_PLUGIN_DATA_DIR 'extension-folder.txt') -Value $target -Encoding UTF8
Write-Output "Installed the extension in $target"
