# Client command: switches headset audio on or off for the rest of the stream, for every controller, without
# restarting the receiver. A controller that reconnects keeps the switch. The next stream starts from the Headset
# audio option again. Its output goes to the plugin's log.

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')

if (-not (Test-ReceiverListening)) {
    Write-Output 'Headset audio: the receiver is not running, so there is nothing to switch'
    exit 1
}

$on = -not (Test-AudioMenuOn)
$source = ''
if ($on) {
    $source = Get-AudioSource
    if (-not $source) {
        $source = 'system'  # the option is off: switching on plays this PC's sound, its only other choice
    }
}
$body = @{ do = 'source'; source = $source } | ConvertTo-Json -Compress
try {
    # Without keep-alive: a connection left open makes a stopping receiver wait 2 seconds for it to close
    $answer = Invoke-RestMethod -Method Post -Uri "http://127.0.0.1:$StadiacastPort/_audio" -Body $body `
        -ContentType 'application/json' -TimeoutSec 15 -UseBasicParsing -DisableKeepAlive
}
catch {
    $reason = $_.Exception.Message
    if ($_.ErrorDetails -and $_.ErrorDetails.Message) {
        try {
            $reason = ($_.ErrorDetails.Message | ConvertFrom-Json).error
        }
        catch {
            $reason = $_.ErrorDetails.Message
        }
    }
    if ($reason -like 'ffmpeg not found*') {
        $reason = $FfmpegMissing
    }
    Write-Output "Headset audio: couldn't switch it $(if ($on) { 'on' } else { 'off' }): $reason"
    exit 1
}

Set-AudioMenu $on
Write-Output "Headset audio: switched $(if ($on) { "on ($source)" } else { 'off' })"
foreach ($controller in $answer.controllers.PSObject.Properties) {
    $state = $controller.Value
    if ($state.error) {
        Write-Output "  $($controller.Name): couldn't start: $($state.error)"
    }
    elseif ($state.waiting_for) {
        Write-Output "  $($controller.Name): starts once the controller is ready"
    }
    else {
        Write-Output "  $($controller.Name): $(if ($state.playing) { 'playing' } else { 'stopped' })"
    }
}
