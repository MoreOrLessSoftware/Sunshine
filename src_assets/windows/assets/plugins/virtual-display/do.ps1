# Creates a virtual display matching the client's resolution and frame rate.

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'vdisplay.ps1')
. (Join-Path $PSScriptRoot 'desktop.ps1')
. (Join-Path $PSScriptRoot 'color.ps1')

if ($env:SUNSHINE_PLUGIN_OPT_NEW_DESKTOP -eq 'true') {
    Enter-StreamDesktop
}

# Sunshine does not run the undo script of a do script that failed, so clean up the desktop here.
try {
    New-VirtualDisplay (Get-StreamRefreshRate)
}
catch {
    Exit-StreamDesktop
    throw
}
