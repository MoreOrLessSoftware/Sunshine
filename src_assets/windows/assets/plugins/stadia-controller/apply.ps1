# Applies "Download ffmpeg for headset audio" when it's saved: downloads the pinned ffmpeg build, or deletes the
# downloaded copy. If this fails, the option keeps its old value.

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')

if ($env:SUNSHINE_PLUGIN_OPT_INSTALL_FFMPEG -eq 'true') {
    Install-Ffmpeg
}
else {
    Remove-Ffmpeg
}
$ffmpeg = Update-FfmpegPath
if ($ffmpeg) {
    Write-Output "Headset audio uses $ffmpeg"
}
else {
    Write-Output $FfmpegMissing
}
