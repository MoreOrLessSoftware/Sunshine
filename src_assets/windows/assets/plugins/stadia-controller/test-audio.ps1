# "Test headset audio": plays a 3-second 440 Hz tone on the headset of every connected controller, then puts the
# headset audio back as it was. Needs the receiver running (Start test, or a stream) and ffmpeg.

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')

$ToneSeconds = 3

function Send-Audio([hashtable]$Request) {
    <# POST one request to the receiver's /_audio. Returns its answer, or throws with the receiver's own reason. #>
    $body = $Request | ConvertTo-Json -Compress
    try {
        # Without keep-alive: a connection left open makes a stopping receiver wait 2 seconds for it to close
        return Invoke-RestMethod -Method Post -Uri "http://127.0.0.1:$StadiacastPort/_audio" -Body $body `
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
        throw $reason
    }
}

$status = Get-ReceiverStatus
if (-not $status) {
    throw 'The receiver is not running. Use Start test, or start a stream, then wake the controller.'
}
$ready = @($status.controllers.PSObject.Properties | Where-Object { $_.Value.session.display.state -in 'ready', 'input' })
if (-not $ready.Count) {
    throw 'No controller is connected. Wake the controller with a short press of its Stadia button, then try again.'
}

$playing = @()
foreach ($controller in $ready) {
    $label = $controller.Name
    $note = if ($controller.Value.headset) { '' } else { ' (no headset is plugged in, so you won''t hear it)' }
    try {
        Send-Audio @{ do = 'start'; source = 'tone'; controller = $label } | Out-Null
        Write-Output "Controller ${label}: playing a $ToneSeconds-second tone$note"
        $playing += $label
    }
    catch {
        Write-Output "Controller ${label}: couldn't play the tone: $($_.Exception.Message)"
    }
}
if (-not $playing.Count) {
    exit 1
}
Start-Sleep -Seconds $ToneSeconds

# Back as it was: the receiver's source when headset audio is on, silence otherwise
$source = "$($status.audio_source)"
if ($source) {
    try {
        Send-Audio @{ do = 'source'; source = $source } | Out-Null
        Write-Output "Headset audio is back on ($source)"
    }
    catch {
        Write-Output "Couldn't switch headset audio back on: $($_.Exception.Message)"
    }
}
else {
    foreach ($label in $playing) {
        try {
            Send-Audio @{ do = 'stop'; controller = $label } | Out-Null
        }
        catch {
            Write-Output "Controller ${label}: couldn't stop the tone: $($_.Exception.Message)"
        }
    }
}
Write-Output 'Done'
