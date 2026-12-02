# Shared helpers for the Stadia Controller plugin: where Stadiacast lives, and starting and stopping the receiver.
#
# The receiver runs in the background, detached from the script that starts it. It serves its status on
# http://127.0.0.1:8008 (the plugin panel reads it through Sunshine) and stops cleanly, removing its virtual
# controllers and helper processes, when POST /_shutdown arrives from this machine.

$ErrorActionPreference = 'Stop'

$StadiacastPort = 8008
$DataDir = $env:SUNSHINE_PLUGIN_DATA_DIR
$BinDir = Join-Path $DataDir 'bin'
$StadiacastExe = Join-Path $BinDir 'stadiacast.exe'
$LogRoot = Join-Path $DataDir 'logs'
$PidFile = Join-Path $DataDir 'receiver.pid'
$TimeServiceFile = Join-Path $DataDir 'w32time-was-running'
$FirewallRule = 'Sunshine Stadia Controller (Stadiacast)'

# The ffmpeg the "Download ffmpeg for headset audio" option installs: Gyan's essentials build, which has libopus
$FfmpegVersion = '9.1'
$FfmpegUrl = "https://github.com/GyanD/codexffmpeg/releases/download/$FfmpegVersion/ffmpeg-$FfmpegVersion-essentials_build.zip"
$FfmpegSha256 = 'B9BBBB3ACECE000CBEEC994F856649354E52C773807841E78908374B24D658FD'
$FfmpegExe = Join-Path $BinDir 'ffmpeg.exe'
$FfmpegVersionFile = Join-Path $DataDir 'ffmpeg.version'  # the checksum of the zip $FfmpegExe came from
$FfmpegPathFile = Join-Path $DataDir 'ffmpeg.path'  # the ffmpeg.exe the receiver uses, so streams skip the search
$AudioMenuFile = Join-Path $DataDir 'audio-menu.json'  # the headset audio command's state, label and icon
$MuteStreamFile = Join-Path $DataDir 'stream-mute.json'  # the manifest's mute_stream_file: the receiver keeps it while it runs

function Test-ReceiverListening {
    <# Whether anything listens on the receiver's port. Calling a closed local port takes the full request timeout. #>
    $listeners = [Net.NetworkInformation.IPGlobalProperties]::GetIPGlobalProperties().GetActiveTcpListeners()
    return @($listeners | Where-Object { $_.Port -eq $StadiacastPort }).Count -gt 0
}

function Get-ReceiverStatus {
    <# The receiver's /_status document, or $null when nothing answers on its port. #>
    if (-not (Test-ReceiverListening)) {
        return $null
    }
    # Without keep-alive: a connection left open makes a stopping receiver wait 2 seconds for it to close
    try {
        return Invoke-RestMethod -Uri "http://127.0.0.1:$StadiacastPort/_status" -TimeoutSec 2 -UseBasicParsing -DisableKeepAlive
    }
    catch {
        return $null
    }
}

function Get-ReceiverProcess {
    <# The receiver process this plugin started, or $null. #>
    if (-not (Test-Path $PidFile)) {
        return $null
    }
    $id = [int](Get-Content $PidFile -Raw)
    $process = Get-Process -Id $id -ErrorAction SilentlyContinue
    if ($process -and $process.Path -and ($process.Path -ieq $StadiacastExe)) {
        return $process
    }
    return $null
}

function Find-Ffmpeg {
    <#
    The ffmpeg.exe headset audio can use, or $null. Scripts start with Sunshine's environment, which can miss where
    the user installed ffmpeg, so the machine and user PATH and winget's links folder are searched as well. Only a
    build with the libopus encoder will do.
    #>
    $folders = @($env:Path -split ';')
    $folders += [Environment]::GetEnvironmentVariable('Path', 'Machine') -split ';'
    $folders += [Environment]::GetEnvironmentVariable('Path', 'User') -split ';'
    $folders += Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'Microsoft\WinGet\Links'
    foreach ($folder in $folders) {
        if (-not $folder) {
            continue
        }
        $candidate = Join-Path ([Environment]::ExpandEnvironmentVariables($folder.Trim('"'))) 'ffmpeg.exe'
        if (-not (Test-Path -LiteralPath $candidate -PathType Leaf)) {
            continue
        }
        $encoders = & $candidate -hide_banner -encoders 2>$null
        if ($encoders -match 'libopus') {
            return $candidate
        }
        Write-Warning "$candidate can't encode Opus (it has no libopus), so it's skipped"
    }
    return $null
}

$FfmpegMissing = 'Headset audio needs ffmpeg with libopus, which was not found. Turn on "Download ffmpeg for headset audio", or install it with "winget install Gyan.FFmpeg".'

function Install-Ffmpeg {
    <# Download the pinned ffmpeg build to the bin folder, unless it's there already. Only ffmpeg.exe is kept. #>
    if ((Test-Path $FfmpegExe) -and (Test-Path $FfmpegVersionFile) -and
        ((Get-Content $FfmpegVersionFile -Raw).Trim() -eq $FfmpegSha256)) {
        Write-Output "ffmpeg $FfmpegVersion is already in $FfmpegExe"
        return
    }
    $zip = Join-Path $DataDir 'ffmpeg.zip'
    $temp = "$FfmpegExe.new"
    try {
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        Write-Output "Downloading $FfmpegUrl"
        $ProgressPreference = 'SilentlyContinue'  # the progress bar slows the download down a lot
        Invoke-WebRequest -Uri $FfmpegUrl -OutFile $zip -UseBasicParsing
        $actual = (Get-FileHash -Path $zip -Algorithm SHA256).Hash
        if ($actual -ne $FfmpegSha256) {
            throw "Checksum mismatch for the ffmpeg download: expected $FfmpegSha256, got $actual"
        }
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $archive = [IO.Compression.ZipFile]::OpenRead($zip)
        try {
            $entry = $archive.Entries | Where-Object { $_.FullName -like '*/bin/ffmpeg.exe' } | Select-Object -First 1
            if (-not $entry) {
                throw 'The ffmpeg archive does not contain bin/ffmpeg.exe'
            }
            New-Item -ItemType Directory -Force -Path $BinDir | Out-Null
            [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $temp, $true)
        }
        finally {
            $archive.Dispose()
        }
        Move-Item $temp $FfmpegExe -Force
        Set-Content -Path $FfmpegVersionFile -Value $FfmpegSha256
        Write-Output "Installed ffmpeg $FfmpegVersion to $FfmpegExe"
    }
    finally {
        Remove-Item $zip, $temp -Force -ErrorAction SilentlyContinue
    }
}

function Remove-Ffmpeg {
    <# Delete the ffmpeg Install-Ffmpeg downloaded. One installed some other way stays. #>
    if (Test-Path $FfmpegExe) {
        try {
            Remove-Item $FfmpegExe -Force
        }
        catch {
            throw "Couldn't delete $FfmpegExe, which is probably playing headset audio. Try again once the stream has ended."
        }
        Write-Output "Deleted the downloaded ffmpeg ($FfmpegExe)"
    }
    Remove-Item $FfmpegVersionFile -Force -ErrorAction SilentlyContinue
}

function Update-FfmpegPath {
    <# Choose the ffmpeg the receiver uses, the downloaded one first, and remember it. Returns it, or $null. #>
    $ffmpeg = if (Test-Path $FfmpegExe) { $FfmpegExe } else { Find-Ffmpeg }
    if ($ffmpeg) {
        Set-Content -Path $FfmpegPathFile -Value $ffmpeg
    }
    else {
        Remove-Item $FfmpegPathFile -Force -ErrorAction SilentlyContinue
    }
    return $ffmpeg
}

function Get-Ffmpeg {
    <# The ffmpeg the receiver uses, or $null: the one remembered while it's still there, else a new search. #>
    if (Test-Path $FfmpegPathFile) {
        $remembered = (Get-Content $FfmpegPathFile -Raw).Trim()
        if ($remembered -and (Test-Path -LiteralPath $remembered -PathType Leaf)) {
            return $remembered
        }
    }
    return Update-FfmpegPath
}

function Get-AudioSource {
    <# The receiver's --audio-source for the headset audio option, or '' for off. #>
    $source = "$env:SUNSHINE_PLUGIN_OPT_AUDIO"
    if ($source -eq 'off') {
        return ''
    }
    return $source
}

function Get-HeadsetVolume {
    <# The headset volume option as the receiver's gain: 100% is 1.0. Out-of-range values are brought within 10-200%. #>
    $percent = 100.0
    if (-not [double]::TryParse("$env:SUNSHINE_PLUGIN_OPT_HEADSET_VOLUME", [Globalization.NumberStyles]::Float,
            [Globalization.CultureInfo]::InvariantCulture, [ref]$percent)) {
        $percent = 100.0
    }
    return [Math]::Round([Math]::Min(200.0, [Math]::Max(10.0, $percent)) / 100.0, 2)
}

function Set-AudioMenu([bool]$On) {
    <# Show the headset audio command in clients' menus as on or off. #>
    $menu = if ($On) {
        [ordered]@{ on = $true; label = 'Headset audio: on'; icon = 'material:headset' }
    }
    else {
        [ordered]@{ on = $false; label = 'Headset audio: off'; icon = 'material:headset_off' }
    }
    [IO.File]::WriteAllText($AudioMenuFile, ($menu | ConvertTo-Json -Compress), (New-Object Text.UTF8Encoding $false))
}

function Test-AudioMenuOn {
    <# Whether the headset audio command shows the audio as on. #>
    if (-not (Test-Path $AudioMenuFile)) {
        return $false
    }
    try {
        return [bool](Get-Content $AudioMenuFile -Raw | ConvertFrom-Json).on
    }
    catch {
        return $false
    }
}

function Get-AudioArguments {
    <#
    The receiver arguments for the headset audio option. ffmpeg goes on the receiver's PATH whenever there is one,
    even with the option off, since the headset audio command can switch the audio on during a stream.
    #>
    $ffmpeg = Get-Ffmpeg
    if ($ffmpeg) {
        $env:Path = (Split-Path $ffmpeg) + ';' + $env:Path  # the receiver inherits it
    }
    $source = Get-AudioSource
    if (-not $source) {
        return @()
    }
    if (-not $ffmpeg) {
        Write-Warning "$FfmpegMissing The receiver starts without it."
        return @()
    }
    return @('--audio-source', $source)
}

function Get-DnsUpstream {
    <#
    The DNS option, or the first DNS server of the interface that holds this PC's default route. When a single
    interface has a default gateway, .NET answers in milliseconds; the network cmdlets that compare route metrics
    take seconds to load, so they are only used to choose between several.
    #>
    $configured = "$env:SUNSHINE_PLUGIN_OPT_DNS_UPSTREAM".Trim()
    if ($configured) {
        return $configured
    }
    $routed = @([Net.NetworkInformation.NetworkInterface]::GetAllNetworkInterfaces() | Where-Object {
            $_.OperationalStatus -eq 'Up' -and @($_.GetIPProperties().GatewayAddresses | Where-Object {
                    $_.Address.AddressFamily -eq 'InterNetwork' -and -not $_.Address.Equals([Net.IPAddress]::Any)
                }).Count -gt 0
        })
    if ($routed.Count -eq 1) {
        $properties = $routed[0].GetIPProperties()
        $own = @($properties.UnicastAddresses | ForEach-Object { $_.Address.ToString() })
        foreach ($address in $properties.DnsAddresses) {
            $server = $address.ToString()
            if ($address.AddressFamily -eq 'InterNetwork' -and -not $server.StartsWith('127.') -and ($own -notcontains $server)) {
                return $server
            }
        }
    }
    $own = @(Get-NetIPAddress -AddressFamily IPv4 -ErrorAction SilentlyContinue | ForEach-Object IPAddress)
    $routes = Get-NetRoute -DestinationPrefix '0.0.0.0/0' -ErrorAction SilentlyContinue | Sort-Object RouteMetric, InterfaceMetric
    foreach ($route in $routes) {
        $servers = (Get-DnsClientServerAddress -InterfaceIndex $route.InterfaceIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue).ServerAddresses
        foreach ($server in $servers) {
            if ($server -and -not $server.StartsWith('127.') -and ($own -notcontains $server)) {
                return $server
            }
        }
    }
    throw 'Could not find a DNS server to forward to; set the DNS upstream option to your router address.'
}

function Remove-OldLogs {
    param([int]$Keep)
    if (-not (Test-Path $LogRoot)) {
        return
    }
    Get-ChildItem $LogRoot -Directory | Sort-Object Name -Descending | Select-Object -Skip $Keep |
        ForEach-Object { Remove-Item $_.FullName -Recurse -Force -ErrorAction SilentlyContinue }
}

function Suspend-WindowsTime {
    <# Stop the Windows Time service, which holds UDP 123, and remember to start it again. #>
    if ($env:SUNSHINE_PLUGIN_OPT_STOP_WINDOWS_TIME -ne 'true') {
        return
    }
    $service = Get-Service w32time -ErrorAction SilentlyContinue
    if ($service -and $service.Status -eq 'Running') {
        Write-Output 'Stopping the Windows Time service while the receiver runs (it holds UDP 123)'
        Stop-Service w32time -Force
        Set-Content -Path $TimeServiceFile -Value 'running'
    }
}

function Resume-WindowsTime {
    if (Test-Path $TimeServiceFile) {
        Write-Output 'Starting the Windows Time service again'
        Remove-Item $TimeServiceFile -Force
        # Without waiting for it to run, which can take 10 seconds, so the stream doesn't wait to end
        try {
            (Get-Service w32time).Start()
        }
        catch {
            Write-Output "Couldn't start the Windows Time service: $($_.Exception.Message)"
        }
    }
}

function Start-Receiver {
    <#
    Start the receiver in the background unless one is already running, then wait until it answers.
    Returns once the receiver is ready; throws with the receiver's own error when it exits early.
    With -NoWait it returns as soon as the receiver process starts, so a stream doesn't wait the seconds the
    receiver takes to load; Start test on the Plugins page still waits and shows why a receiver can't start.
    #>
    param([switch]$NoWait)
    if (-not (Test-Path $StadiacastExe)) {
        throw "Stadiacast is not installed ($StadiacastExe is missing); reinstall the plugin."
    }
    $status = Get-ReceiverStatus
    if ($status) {
        Write-Output "The receiver is already running (Stadiacast $($status.version))"
        return
    }

    $keep = [int]$env:SUNSHINE_PLUGIN_OPT_KEEP_LOGS
    if ($keep -lt 1) {
        $keep = 10
    }
    Remove-OldLogs -Keep ($keep - 1)
    $runDir = Join-Path $LogRoot (Get-Date -Format 'yyyyMMdd-HHmmss')
    New-Item -ItemType Directory -Force -Path $runDir | Out-Null

    $upstream = Get-DnsUpstream
    $gamepad = "$env:SUNSHINE_PLUGIN_OPT_GAMEPAD"
    if (-not $gamepad) {
        $gamepad = 'xgpad'
    }
    $deadzone = 'on'
    if ($env:SUNSHINE_PLUGIN_OPT_DEADZONE -eq 'false') {
        $deadzone = 'off'
    }
    $hostMenu = 'on'
    if ($env:SUNSHINE_PLUGIN_OPT_HOST_MENU -eq 'false' -or $gamepad -eq 'off') {
        $hostMenu = 'off'
    }
    $arguments = @(
        '--preset', 'live',
        '--dns-upstream', $upstream,
        '--http-ports', "$StadiacastPort",
        '--gamepad', $gamepad,
        '--gamepad-deadzone', $deadzone,
        '--host-menu', $hostMenu,
        '--log-dir', "`"$runDir`""
    )
    $audio = @(Get-AudioArguments)
    $arguments += $audio
    $arguments += @('--audio-volume', (Get-HeadsetVolume).ToString([Globalization.CultureInfo]::InvariantCulture))
    # With "Mute the stream while headset audio is on", the receiver keeps the mute file: muted only while a
    # controller's headset is actually getting audio, and it tells Sunshine on its pipe each time that changes
    Remove-Item $MuteStreamFile -Force -ErrorAction SilentlyContinue
    if ($env:SUNSHINE_PLUGIN_OPT_MUTE_STREAM -eq 'true') {
        $arguments += @('--stream-mute-file', "`"$MuteStreamFile`"")
    }
    Set-AudioMenu ($audio.Count -gt 0)
    $audioText = if ($audio.Count) { "headset audio $($audio[1])" } else { 'no headset audio' }

    Suspend-WindowsTime
    Write-Output "Starting the receiver: virtual controller $gamepad, DNS upstream $upstream, $audioText, logs in $runDir"
    $out = Join-Path $runDir 'console.out'
    $err = Join-Path $runDir 'console.err'
    $process = Start-Process -FilePath $StadiacastExe -ArgumentList $arguments -WorkingDirectory $runDir `
        -WindowStyle Hidden -RedirectStandardOutput $out -RedirectStandardError $err -PassThru
    Set-Content -Path $PidFile -Value $process.Id
    if ($NoWait) {
        Write-Output "The receiver is starting (process $($process.Id)); wake the controller with a short press of its Stadia button once the stream is up"
        return
    }

    $deadline = (Get-Date).AddSeconds(20)
    while ((Get-Date) -lt $deadline) {
        if ($process.HasExited) {
            Remove-Item $PidFile, $AudioMenuFile, $MuteStreamFile -Force -ErrorAction SilentlyContinue
            Resume-WindowsTime
            $reason = (Get-Content $err -ErrorAction SilentlyContinue | Where-Object { $_ }) -join ' '
            if (-not $reason) {
                $reason = "exit code $($process.ExitCode)"
            }
            throw "The receiver stopped right away: $reason"
        }
        if (Get-ReceiverStatus) {
            Write-Output "The receiver is running (process $($process.Id)); wake the controller with a short press of its Stadia button"
            return
        }
        Start-Sleep -Milliseconds 250
    }
    throw "The receiver did not answer on port $StadiacastPort within 20 seconds; see $runDir"
}

function Stop-Receiver {
    <# Ask the receiver to stop, then make sure it and its helper processes are gone. #>
    $process = Get-ReceiverProcess
    if (Get-ReceiverStatus) {
        Write-Output 'Stopping the receiver'
        try {
            Invoke-RestMethod -Method Post -Uri "http://127.0.0.1:$StadiacastPort/_shutdown" -TimeoutSec 5 -UseBasicParsing -DisableKeepAlive | Out-Null
        }
        catch {
            Write-Output "The receiver did not take the stop request: $($_.Exception.Message)"
        }
    }
    if ($process) {
        if (-not $process.WaitForExit(10000)) {
            Write-Output "The receiver did not stop on its own; ending process $($process.Id) and its helpers"
            & taskkill.exe /PID $process.Id /T /F | Out-Null
        }
    }
    elseif (-not (Get-ReceiverStatus)) {
        Write-Output 'The receiver is not running'
    }
    Remove-Item $PidFile, $AudioMenuFile, $MuteStreamFile -Force -ErrorAction SilentlyContinue
    Resume-WindowsTime
}
