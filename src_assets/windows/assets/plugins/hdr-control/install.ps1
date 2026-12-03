# The do, undo, connect and choices scripts run as the signed-in user, since Windows keeps color profile settings
# per user, and save what they changed in the data folder. Sunshine lets users write there, from user_writable in
# plugin.json.

$ErrorActionPreference = 'Stop'

# Compile the scripts' Windows code now, rather than when the first stream starts. The scripts compile it themselves
# when this fails.
try {
    . (Join-Path $PSScriptRoot 'hdr.ps1')
    Import-HdrControl
    Write-Output 'Compiled the Windows code the scripts use'
}
catch {
    Write-Output "Warning: could not compile the Windows code the scripts use, so they will compile it on first use: $_"
}
