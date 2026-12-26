# Starts the game the client asked for, and runs for as long as the game does: the stream ends with this script.

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')

Remove-Item -LiteralPath $startedFile -Force -ErrorAction SilentlyContinue
$wanted = Get-RequestedGame
if (-not $wanted) {
    throw 'The client sent no game: expected {"game": "<name or app ID>"}'
}
$game = Find-SteamGame $wanted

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
$showWait = [int]$env:SUNSHINE_PLUGIN_OPT_SHOW_WAIT
$showDeadline = (Get-Date).AddSeconds($showWait)
if ($showWait -le 0) {
    Set-Ready 'Not waiting for the game to show'
}
function Test-ShowDeadline {
    if (-not $script:ready -and (Get-Date) -ge $showDeadline) {
        Set-Ready "The game isn't on the screen after $showWait seconds, so the stream starts without it"
    }
}

$deadline = (Get-Date).AddSeconds([int]$env:SUNSHINE_PLUGIN_OPT_START_TIMEOUT)
function Test-StartDeadline([string]$what) {
    if ((Get-Date) -ge $deadline) {
        throw "$what within $env:SUNSHINE_PLUGIN_OPT_START_TIMEOUT seconds"
    }
}

if (Test-SteamRunning $game.Id) {
    # It isn't the stream's to close later
    Write-Output "$($game.Name) ($($game.Id)) is already running"
} else {
    $steam = (Get-ItemProperty -LiteralPath $steamKey).SteamExe
    if (-not (Test-SteamReady)) {
        Write-Output 'Starting Steam'
        # Sunshine ends this script's child processes when the client quits, so Explorer starts Steam instead
        Start-Process -FilePath "$env:SystemRoot\explorer.exe" -ArgumentList "`"$($steam.Replace('/', '\'))`""
        while (-not (Test-SteamReady)) {
            Test-StartDeadline "Steam wasn't ready with a user signed in"
            Test-ShowDeadline
            Start-Sleep -Milliseconds 250
        }
    }
    $offline = -not (Get-ItemProperty -LiteralPath "$steamKey\ActiveProcess").ActiveUser
    Write-Output "Starting $($game.Name) ($($game.Id))$(if ($offline) { ' with Steam in Offline Mode' })"
    $logged = [long](Get-Item -LiteralPath (Get-SteamLog) -ErrorAction SilentlyContinue).Length
    Set-Content -LiteralPath $startedFile -Value $game.Id
    # Hands the request to the Steam that's open, which starts the game itself
    Start-Process -FilePath $steam -ArgumentList "steam://rungameid/$($game.Id)" -WindowStyle Hidden
    while (-not (Test-SteamRunning $game.Id) -and -not [SunshineSteamGame]::Find($game.Folder)) {
        $refused = Get-SteamError $game.Id $logged
        if ($refused) {
            Remove-Item -LiteralPath $startedFile -Force -ErrorAction SilentlyContinue
            throw "Steam couldn't start $($game.Name): $refused. Start it in Steam on this PC to see why. $(if (Test-SteamOffline) { 'Steam is in Offline Mode, which not every game starts in.' })"
        }
        Test-StartDeadline "The game didn't start"
        Test-ShowDeadline
        Start-Sleep -Milliseconds 250
    }
    Write-Output 'The game started'
}

# Steam says when the game ends. Its programs are also looked at, for one it doesn't follow, and since a launcher can
# close shortly before its game opens.
$followed = $false
$goneSince = $null
$notRunningSince = $null
while ($true) {
    if (-not $ready) {
        if ([SunshineSteamGame]::IsShown($game.Folder, 640, 360)) {
            # Its first frames are often blank
            Start-Sleep -Milliseconds 500
            Set-Ready 'The game is on the screen'
        }
        Test-ShowDeadline
    }

    if (Test-SteamRunning $game.Id) {
        $followed = $true
        $goneSince = $null
        $notRunningSince = $null
    } else {
        $now = Get-Date
        if (-not $notRunningSince) {
            $notRunningSince = $now
        }
        if (-not [SunshineSteamGame]::Find($game.Folder)) {
            if (-not $goneSince) {
                $goneSince = $now
            }
        } else {
            $goneSince = $null
        }
        $settle = if ($followed) { 1 } else { 3 }
        # A program that stays behind doesn't keep the stream going once Steam says the game ended
        if (($goneSince -and ($now - $goneSince).TotalSeconds -ge $settle) -or
            ($followed -and ($now - $notRunningSince).TotalSeconds -ge 5)) {
            break
        }
    }
    Start-Sleep -Milliseconds 200
}
Write-Output 'The game ended'
Remove-Item -LiteralPath $startedFile -Force -ErrorAction SilentlyContinue
exit 0
