# Gives the virtual display the resuming client's mode when "Match the resolution when a client resumes" is on, creating
# the display again if it doesn't have that mode. The stream's temporary desktop is kept, and undo.ps1 needs nothing extra.

$ErrorActionPreference = 'Stop'

if ($env:SUNSHINE_PLUGIN_OPT_REAPPLY_ON_RESUME -ne 'true') {
    Write-Output 'Matching the resolution on resume is off'
    exit 0
}

. (Join-Path $PSScriptRoot 'vdisplay.ps1')
. (Join-Path $PSScriptRoot 'color.ps1')

# The stream may still work on the display there is, so a problem here only warns.
try {
    Set-VirtualDisplayMode
}
catch {
    Write-Output "Warning: could not match the virtual display to the client: $_"
}
