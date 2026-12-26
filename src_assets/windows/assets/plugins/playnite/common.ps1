# Shared helpers for the Playnite plugin.
#
# The extension install.ps1 adds to Playnite serves a named pipe, with one JSON object per line. See
# tools/playnite-extension/README.md in Sunshine's repository for the messages.

$extensionDataId = '6f0c1d1e-4a57-4c39-9a57-0f3f5b0f5a21'
$extensionId = "SunshineLaunch_$extensionDataId"
# Tests use a pipe of their own
$pipeName = if ($env:SUNSHINE_PLAYNITE_PIPE) { $env:SUNSHINE_PLAYNITE_PIPE } else { 'Sunshine.Playnite' }

function Get-PlayniteProcess {
    Get-Process -Name 'Playnite.DesktopApp', 'Playnite.FullscreenApp' -ErrorAction SilentlyContinue
}

# Closes Playnite in either mode, since it holds the extension's files while it's open. It's asked to exit first, so it
# can save, and is only ended when it doesn't within the time.
function Stop-Playnite([int]$timeoutSeconds = 15) {
    $running = @(Get-PlayniteProcess)
    if (-not $running) {
        return
    }
    Write-Output 'Closing Playnite'
    $exe = $running | ForEach-Object { $_.Path } | Where-Object { $_ } | Select-Object -First 1
    if ($exe) {
        try {
            Start-Process -FilePath $exe -ArgumentList '--shutdown'
        } catch {
            Write-Output "Playnite couldn't be asked to exit: $_"
        }
        $deadline = (Get-Date).AddSeconds($timeoutSeconds)
        while ((Get-PlayniteProcess) -and (Get-Date) -lt $deadline) {
            Start-Sleep -Milliseconds 250
        }
    }
    $left = @(Get-PlayniteProcess)
    if ($left) {
        Write-Output "Playnite didn't exit by itself, so ending it"
        $left | Stop-Process -Force -ErrorAction SilentlyContinue
        $left | Wait-Process -Timeout 10 -ErrorAction SilentlyContinue
        if (Get-PlayniteProcess) {
            throw "Playnite couldn't be closed. Close it, including its icon in the notification area, and try again."
        }
    }
}

# Returns the folder Playnite is in: the one in the options, the running one's, the one that opens playnite:// links, or
# the default one.
function Get-PlayniteFolder {
    $configured = "$env:SUNSHINE_PLUGIN_OPT_PLAYNITE_FOLDER".Trim().Trim('"')
    if ($configured) {
        if (-not (Test-Path -LiteralPath (Join-Path $configured 'Playnite.DesktopApp.exe'))) {
            throw "Playnite isn't in $configured. Check the plugin's Playnite folder option."
        }
        return $configured
    }

    $candidates = @(Get-PlayniteProcess | ForEach-Object { if ($_.Path) { Split-Path $_.Path } })
    $command = (Get-ItemProperty -LiteralPath 'Registry::HKEY_CURRENT_USER\Software\Classes\Playnite\shell\open\command' -ErrorAction SilentlyContinue).'(default)'
    if ($command -match '^\s*"([^"]+)"' -or $command -match '^\s*(\S+)') {
        $candidates += Split-Path $Matches[1]
    }
    $candidates += Join-Path $env:LOCALAPPDATA 'Playnite'

    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path -LiteralPath (Join-Path $candidate 'Playnite.DesktopApp.exe'))) {
            return $candidate
        }
    }
    throw "Playnite wasn't found. Set the plugin's Playnite folder option to the folder it's in."
}

# Returns the folder of Playnite's settings, library and extensions. A portable copy keeps them next to itself.
function Get-PlayniteDataFolder([string]$folder) {
    if (Test-Path -LiteralPath (Join-Path $folder 'unins000.exe')) {
        return Join-Path $env:APPDATA 'Playnite'
    }
    return $folder
}

# Returns the game the client asked for, or an empty string.
function Get-RequestedGame {
    if (-not $env:SUNSHINE_PLUGIN_LAUNCH_ARGS) {
        return ''
    }
    return "$(($env:SUNSHINE_PLUGIN_LAUNCH_ARGS | ConvertFrom-Json).game)".Trim()
}

# Connects to the extension, or returns $null when it isn't there within the time.
function Connect-Playnite([int]$timeoutMs) {
    $pipe = New-Object System.IO.Pipes.NamedPipeClientStream('.', $pipeName, [System.IO.Pipes.PipeDirection]::InOut, [System.IO.Pipes.PipeOptions]::Asynchronous)
    try {
        $pipe.Connect($timeoutMs)
    } catch {
        $pipe.Dispose()
        return $null
    }
    $encoding = New-Object System.Text.UTF8Encoding($false)
    return [pscustomobject]@{
        Pipe = $pipe
        Reader = New-Object System.IO.StreamReader($pipe, $encoding)
        Encoding = $encoding
        Pending = $null
    }
}

function Send-Request($connection, [string]$type, [string]$game) {
    $bytes = $connection.Encoding.GetBytes((@{ type = $type; game = $game } | ConvertTo-Json -Compress) + "`n")
    $connection.Pipe.Write($bytes, 0, $bytes.Length)
    $connection.Pipe.Flush()
}

# Returns the next message, or one of type "closed" when Playnite is gone or "timeout" when none comes in time (0 waits
# for as long as it takes).
function Read-Message($connection, [int]$timeoutMs = 0) {
    try {
        # A read that ran out of time is still waiting for its line
        if (-not $connection.Pending) {
            $connection.Pending = $connection.Reader.ReadLineAsync()
        }
        $read = $connection.Pending
        if ($timeoutMs -gt 0) {
            if (-not $read.Wait($timeoutMs)) {
                return [pscustomobject]@{ type = 'timeout' }
            }
        } else {
            $read.Wait()
        }
        $connection.Pending = $null
        $line = $read.Result
    } catch {
        $line = $null
    }
    if ($null -eq $line) {
        return [pscustomobject]@{ type = 'closed' }
    }
    return $line | ConvertFrom-Json
}
