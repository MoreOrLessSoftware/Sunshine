# Runs in place of the application when the client asked for a game: starts it through Playnite and exits when it ends,
# which ends the stream.

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')

$game = Get-RequestedGame
if (-not $game) {
    throw 'The client sent no game: expected {"game": "<name or ID>"}'
}

# Lets the stream start, which Sunshine holds back until then
$script:ready = $false
function Set-Ready([string]$why) {
    if (-not $script:ready) {
        $script:ready = $true
        Write-Output $why
        if ($env:SUNSHINE_PLUGIN_READY_FILE) {
            Set-Content -LiteralPath $env:SUNSHINE_PLUGIN_READY_FILE -Value ''
        }
    }
}
$showDeadline = (Get-Date).AddSeconds([int]$env:SUNSHINE_PLUGIN_OPT_SHOW_WAIT)
if ([int]$env:SUNSHINE_PLUGIN_OPT_SHOW_WAIT -le 0) {
    Set-Ready 'Not waiting for the game to show'
}

$connection = Connect-Playnite 500
if (-not $connection) {
    if (-not (Get-PlayniteProcess)) {
        $name = if ($env:SUNSHINE_PLUGIN_OPT_MODE -eq 'fullscreen') { 'Playnite.FullscreenApp.exe' } else { 'Playnite.DesktopApp.exe' }
        $exe = Join-Path (Get-PlayniteFolder) $name
        Write-Output "Starting $exe"
        # Sunshine ends this script's child processes when the client quits, so Explorer starts Playnite instead
        Start-Process -FilePath "$env:SystemRoot\explorer.exe" -ArgumentList "`"$exe`""
    }
    $connection = Connect-Playnite 90000
    if (-not $connection) {
        throw "Playnite's Sunshine Launch extension didn't answer. Check that it's on in Playnite's add-ons, or reinstall this plugin."
    }
}

$deadline = (Get-Date).AddSeconds([int]$env:SUNSHINE_PLUGIN_OPT_START_TIMEOUT)
Send-Request $connection 'start' $game

$gameProcess = $null
$started = $false
while ($true) {
    # Until the game has started and shows, wake up when either takes too long
    $until = @(if (-not $started) { $deadline }) + @(if (-not $ready) { $showDeadline }) | Sort-Object | Select-Object -First 1
    $wait = if ($until) { [int][Math]::Max(1, ($until - (Get-Date)).TotalMilliseconds) } else { 0 }
    $message = Read-Message $connection $wait
    switch ($message.type) {
        'found' { Write-Output "Starting $($message.name) ($($message.id))" }
        'started' {
            Write-Output 'The game started'
            $started = $true
            if ($message.pid) {
                $gameProcess = Get-Process -Id $message.pid -ErrorAction SilentlyContinue
            }
        }
        'shown' { Set-Ready 'The game is on the screen' }
        'stopped' {
            Write-Output 'The game ended'
            if ($message.restoring) {
                Write-Output 'Giving Playnite time to turn HDR off'
                Start-Sleep -Seconds 2
            }
            exit 0
        }
        'cancelled' { throw "Playnite didn't start the game" }
        'error' { throw $message.message }
        'timeout' {
            if (-not $started -and (Get-Date) -ge $deadline) {
                throw "The game didn't start within $env:SUNSHINE_PLUGIN_OPT_START_TIMEOUT seconds"
            }
            if ((Get-Date) -ge $showDeadline) {
                Set-Ready "The game isn't on the screen after $env:SUNSHINE_PLUGIN_OPT_SHOW_WAIT seconds, so the stream starts without it"
            }
        }
        'closed' {
            if ($gameProcess -and -not $gameProcess.HasExited) {
                Write-Output 'Playnite closed, so waiting for the game itself'
                $gameProcess.WaitForExit()
                exit 0
            }
            if ($started) {
                Write-Output 'Playnite closed'
                exit 0
            }
            throw 'Playnite closed before the game started'
        }
    }
}
