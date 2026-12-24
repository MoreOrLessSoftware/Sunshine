# Switches the virtual display to the mode closest to the resuming client's when "Match the resolution when a client
# resumes" is on. The display is never removed, so the application stays on it, and undo.ps1 needs nothing extra.

$ErrorActionPreference = 'Stop'

if ($env:SUNSHINE_PLUGIN_OPT_REAPPLY_ON_RESUME -ne 'true') {
    Write-Output 'Matching the resolution on resume is off'
    exit 0
}

. (Join-Path $PSScriptRoot 'vdisplay.ps1')

# The stream still works at the display's current resolution, so a problem here only warns.
try {
    Set-VirtualDisplayMode
}
catch {
    Write-Output "Warning: could not match the virtual display to the client: $_"
}
