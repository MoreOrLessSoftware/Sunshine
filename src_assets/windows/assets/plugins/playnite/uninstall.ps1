# Removes the extension from the Playnite install.ps1 added it to.

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')

$record = Join-Path $env:SUNSHINE_PLUGIN_DATA_DIR 'extension-folder.txt'
if (-not (Test-Path -LiteralPath $record)) {
    exit 0
}
$target = (Get-Content -LiteralPath $record -Raw).Trim()
# Only ever the extension's own folder
if ((Split-Path $target -Leaf) -eq $extensionId -and (Test-Path -LiteralPath $target)) {
    Stop-Playnite
    Remove-Item -LiteralPath $target -Recurse -Force
    Write-Output "Removed $target"
    # Its list of games
    $data = Join-Path (Split-Path (Split-Path $target)) "ExtensionsData\$extensionDataId"
    if (Test-Path -LiteralPath $data) {
        Remove-Item -LiteralPath $data -Recurse -Force
    }
}
