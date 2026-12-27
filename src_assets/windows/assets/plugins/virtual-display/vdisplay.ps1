# Shared helper for running vdisplay.exe. Dot-source this file.
#
# vdisplay.exe is a GUI-subsystem program, so PowerShell neither waits for it nor sets $LASTEXITCODE
# when it is called with &. Start-Process -Wait cannot be used either: it also waits for child processes,
# and "vdisplay start" leaves its daemon running for the length of the stream.

$vdisplayExe = Join-Path $env:SUNSHINE_PLUGIN_DATA_DIR 'vdisplay\vdisplay.exe'

# Returns every SudoVDA virtual display adapter Windows knows about, including leftovers from earlier installs.
function Get-SudoVdaDevices {
    return @(Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.HardwareID -contains 'Root\SudoMaker\SudoVDA' })
}

$sudoVdaKey = 'HKLM:\SOFTWARE\SudoMaker\SudoVDA'

# Returns the sdrBits value in the SudoVDA driver's registry settings, or $null when it is not set.
function Get-SudoVdaSdrBits {
    return (Get-ItemProperty -Path $sudoVdaKey -Name 'sdrBits' -ErrorAction SilentlyContinue).sdrBits
}

# Sets the SudoVDA driver's sdrBits registry value, or removes it for the 8-bit default when $Bits is $null.
# Requires administrator rights, and the driver only reads the value when it loads.
function Set-SudoVdaSdrBits([Nullable[int]]$Bits) {
    if ($null -ne $Bits) {
        if (-not (Test-Path $sudoVdaKey)) {
            $null = New-Item -Path $sudoVdaKey -Force
        }
        $null = New-ItemProperty -Path $sudoVdaKey -Name 'sdrBits' -PropertyType DWord -Value $Bits -Force
    }
    elseif (Test-Path $sudoVdaKey) {
        Remove-ItemProperty -Path $sudoVdaKey -Name 'sdrBits' -ErrorAction SilentlyContinue
    }
}

# Starts vdisplay with the given arguments and returns the process without waiting for it.
function Start-Vdisplay([string[]]$Arguments) {
    $process = Start-Process -FilePath $vdisplayExe -ArgumentList $Arguments -NoNewWindow -PassThru
    # Reading Handle keeps the process handle open so ExitCode is available after it exits.
    $null = $process.Handle
    return $process
}

# Runs vdisplay with the given arguments, waits for that process only, and returns its exit code.
function Invoke-Vdisplay([string[]]$Arguments) {
    $process = Start-Vdisplay $Arguments
    $process.WaitForExit()
    return $process.ExitCode
}

# The Display Manager plugin, which is bundled too, has the functions that turn displays on and make one primary. It's
# next to the shared helpers: an updated copy of this plugin runs from another folder than the bundled plugins.
$bundledPlugins = if ($env:SUNSHINE_PLUGIN_HELPERS) { Split-Path $env:SUNSHINE_PLUGIN_HELPERS } else { Split-Path $PSScriptRoot }
$displayHelpers = Join-Path $bundledPlugins 'display-manager\display.ps1'

# Returns every connected display, on or off, to compare with after the virtual display arrives. Needs the Display
# Manager helpers in $displayHelpers.
function Get-DisplaysOn {
    . $displayHelpers
    return , @([DisplayManager]::GetTargets())
}

# Describes displays for the log, such as "BenQ EX3501R (on), SONY TV (off)".
function Format-Displays($Displays) {
    return (@($Displays) | ForEach-Object { "$(Get-DisplayLabel $_) ($(if ($_.Active) { 'on' } else { 'off' }))" }) -join ', '
}

# Puts the displays back the way they were before the virtual display arrived, keeping the virtual display primary:
# Windows applies the layout it saved for this set of displays, which can turn displays off or on. vdisplay puts back
# the layout from before the stream when the display is removed.
#
# Windows has no saved position for a display it has never shown together with this virtual display, so it can't be
# turned on by itself. Extend mode lets Windows place every connected display; the ones that were off before the stream
# are then turned off again, and Windows saves the result, so later streams from this client start that way.
function Restore-DisplaysOn($Before) {
    . $displayHelpers
    $wasOn = @($Before | Where-Object { $_.Active })
    $isOff = {
        param($now)
        @($wasOn | Where-Object { $was = $_; -not ($now | Where-Object { $_.Is($was) -and $_.Active }) })
    }
    $now = [DisplayManager]::GetTargets()

    # The virtual display is new: vdisplay adds it as a display that wasn't connected before the stream. Its connection
    # type can't be relied on, since the driver can report any.
    $virtual = @($now | Where-Object { $is = $_; $_.Active -and -not ($Before | Where-Object { $_.Is($is) }) }) | Select-Object -First 1
    $keep = New-Object 'System.Collections.Generic.List[DisplayManager+Target]'
    foreach ($target in $wasOn + @($virtual | Where-Object { $_ })) {
        $keep.Add($target)
    }
    $isExtra = {
        param($now)
        @($now | Where-Object { $is = $_; $_.Active -and -not ($keep | Where-Object { $_.Is($is) }) })
    }

    $turnedOff = & $isOff $now
    $extra = & $isExtra $now
    if ($turnedOff.Count -eq 0 -and $extra.Count -eq 0) {
        return
    }

    Write-Output "Displays before the stream: $(Format-Displays $Before)"
    Write-Output "Displays with the virtual display: $(Format-Displays $now)"
    if (-not $virtual) {
        # Never turn off a display without knowing which one Sunshine streams
        Write-Output "Couldn't tell which display is the virtual one, so the displays are left as Windows set them"
        return
    }
    Write-Output "Virtual display: $(Get-DisplayLabel $virtual)"

    try {
        if ($turnedOff.Count -gt 0) {
            Write-Output "Windows turned off $(($turnedOff | ForEach-Object { Get-DisplayLabel $_ }) -join ', ') with its saved layout for these displays; switching to extend mode to turn them back on"
            Switch-ToExtendMode

            # DisplaySwitch returns before Windows has changed the layout
            $deadline = (Get-Date).AddSeconds(5)
            do {
                Start-Sleep -Milliseconds 250
                $now = [DisplayManager]::GetTargets()
                $stillOff = & $isOff $now
            } while ($stillOff.Count -gt 0 -and (Get-Date) -lt $deadline)
            if ($stillOff.Count -gt 0) {
                Write-Output "Windows kept $(($stillOff | ForEach-Object { Get-DisplayLabel $_ }) -join ', ') off"
            }

            # Extend mode can move the primary display, and Sunshine streams the primary one
            if ([DisplayManager]::MakePrimary($virtual)) {
                Write-Output 'Made the virtual display primary again'
            }
        }

        # Extend mode, or the saved layout, turned on displays that were off before the stream
        $extra = & $isExtra $now
        if ($extra.Count -gt 0 -and [DisplayManager]::KeepOnly($keep)) {
            Write-Output "Turned $(($extra | ForEach-Object { Get-DisplayLabel $_ }) -join ', ') off again, as before the stream"
            if ([DisplayManager]::MakePrimary($virtual)) {
                Write-Output 'Made the virtual display primary again'
            }
        }
        Write-Output "Displays now: $(Format-Displays ([DisplayManager]::GetTargets()))"
    }
    catch {
        # The stream still works on the virtual display, so don't fail it
        Write-Output "Couldn't put the other displays back: $($_.Exception.Message)"
    }
}

# Returns the client's frame rate times the refresh rate multiplier, the rate the virtual display should run at.
function Get-StreamRefreshRate {
    if ($env:SUNSHINE_CLIENT_FPS_X100) {
        $fps = [decimal]$env:SUNSHINE_CLIENT_FPS_X100 / 100
    }
    else {
        $fps = [decimal]$env:SUNSHINE_CLIENT_FPS
    }
    return $fps * [decimal]$env:SUNSHINE_PLUGIN_OPT_FPS_MULTIPLIER
}

# Switches Windows to extend mode, which turns on every connected display. Returns before the layout has changed.
function Switch-ToExtendMode {
    & (Join-Path $env:windir 'System32\DisplaySwitch.exe') /extend
}

# Creates the virtual display with the plugin's options, and waits until it is ready. vdisplay reads the resolution,
# client name and (by default) HDR from the SUNSHINE_CLIENT_* variables; $Width and $Height replace the resolution.
# The monitor identity comes from its name, so a fixed name gives every client the same monitor.
# The virtual display always becomes the primary display, since that is the display Sunshine streams.
# Needs color.ps1. An earlier virtual display must be removed first, or it would count as one of the other displays.
function New-VirtualDisplay([decimal]$RefreshRate, [int]$Width = 0, [int]$Height = 0) {
    $rate = $RefreshRate.ToString([Globalization.CultureInfo]::InvariantCulture)
    $vdisplayArgs = @('start', '--fps', $rate)
    if ($Width -gt 0 -and $Height -gt 0) {
        $vdisplayArgs += @('--width', "$Width", '--height', "$Height")
    }
    if ($env:SUNSHINE_PLUGIN_OPT_SHARED -eq 'true') {
        $vdisplayArgs += @('--name', 'Sunshine')
    }
    $exclusive = $env:SUNSHINE_PLUGIN_OPT_EXCLUSIVE -eq 'true'
    if ($exclusive) {
        $vdisplayArgs += '--exclusive'
    }
    else {
        $vdisplayArgs += '--primary'
    }
    switch ($env:SUNSHINE_PLUGIN_OPT_HDR) {
        'on' { $vdisplayArgs += @('--hdr', 'true') }
        'off' { $vdisplayArgs += '--no-hdr' }
    }

    # Windows remembers a display layout for each set of connected monitors and applies it when that set appears again,
    # so a client that once streamed with the other displays off gets them turned off again. Note which displays are on.
    $displaysOn = $null
    if (-not $exclusive) {
        if (Test-Path $displayHelpers) {
            $displaysOn = Get-DisplaysOn
        }
        else {
            Write-Output "Can't keep the other displays on: $displayHelpers is missing"
        }
    }

    Write-Output "Starting virtual display at $rate Hz for client $env:SUNSHINE_CLIENT_NAME"
    $process = Start-Vdisplay $vdisplayArgs

    # vdisplay waits for Windows to add the new monitor to the desktop, but depending on the saved display layout
    # Windows may never do that on its own. If the display is not ready shortly after starting, switch to extend
    # mode so Windows activates it. vdisplay restores the previous layout when the display is removed.
    if (-not $process.WaitForExit(2000)) {
        Write-Output 'Virtual display not active yet; switching Windows to extend mode'
        Switch-ToExtendMode
    }
    $process.WaitForExit()

    $code = $process.ExitCode
    if ($code -ne 0) {
        throw "vdisplay start failed with exit code $code; see $(Split-Path $vdisplayExe)\vdisplay.log"
    }

    if ($null -ne $displaysOn) {
        Restore-DisplaysOn $displaysOn
    }

    if ($env:SUNSHINE_PLUGIN_OPT_SDR_10BIT -eq 'true') {
        Enable-VirtualDisplayWideColor
    }

    $settle = [int]$env:SUNSHINE_PLUGIN_OPT_SETTLE_SECONDS
    if ($settle -gt 0) {
        Write-Output "Waiting $settle seconds for the display layout to settle"
        Start-Sleep -Seconds $settle
    }
}

# Sunshine ends a script after 30 seconds, and Moonlight gives up on resuming after as long. A second attempt at creating
# the display is only made when the first one failed within this many seconds.
$retrySeconds = 15

# Removes the virtual display and creates it again in the client's exact mode. If that fails, it is created in the mode
# it had, $Previous, so the application isn't left without its display.
function Reset-VirtualDisplay($Previous) {
    $watch = [Diagnostics.Stopwatch]::StartNew()

    # Stopping puts back the layout from before the stream, which New-VirtualDisplay then starts from
    $code = Invoke-Vdisplay @('stop')
    if ($code -ne 0) {
        throw "vdisplay stop failed with exit code $code; see $(Split-Path $vdisplayExe)\vdisplay.log"
    }

    try {
        New-VirtualDisplay (Get-StreamRefreshRate)
    }
    catch {
        $reason = $_
        if ($watch.Elapsed.TotalSeconds -ge $retrySeconds) {
            throw "$reason. There is no time left to create the display as it was"
        }
        Write-Output "Warning: could not create the virtual display for the client: $reason"
        Write-Output "Creating it as it was, at $($Previous.Width)x$($Previous.Height) $($Previous.Frequency) Hz"
        New-VirtualDisplay $Previous.Frequency $Previous.Width $Previous.Height
    }
    Write-Output "Created the virtual display again in $([Math]::Round($watch.Elapsed.TotalSeconds, 1)) seconds"
}

# Picks the refresh rate for the virtual display from those it has: the wanted one, otherwise the next higher one,
# otherwise $null. Windows lists whole numbers, rounding rates such as 239.44 either way, so one within 1 Hz is the
# wanted one.
function Select-VirtualRefreshRate([int[]]$Available, [decimal]$Wanted) {
    $same = @($Available | Where-Object { [Math]::Abs($_ - $Wanted) -le 1 } | Sort-Object { [Math]::Abs($_ - $Wanted) })
    if ($same.Count -gt 0) {
        return $same[0]
    }
    return $Available | Where-Object { $_ -gt $Wanted } | Sort-Object | Select-Object -First 1
}

# Gives the running virtual display the client's resolution, at its refresh rate or a higher one. The driver only offers
# the mode the display was created with, scaled versions of it and common ones. When the client's isn't among them, the
# display is created again.
function Set-VirtualDisplayMode {
    $width = [int]$env:SUNSHINE_CLIENT_WIDTH
    $height = [int]$env:SUNSHINE_CLIENT_HEIGHT
    if ($width -le 0 -or $height -le 0) {
        Write-Output 'The client did not send a resolution; leaving the virtual display as it is'
        return
    }
    if (-not (Test-Path $displayHelpers)) {
        Write-Output "Can't change the virtual display's resolution: $displayHelpers is missing"
        return
    }
    . $displayHelpers

    # Sunshine streams the primary display, so prefer that one if another program, such as Apollo, has one too
    $virtual = [DisplayManager]::GetTargets() | Where-Object { $_.Active -and $_.DevicePath -like '*#SMKD1CE#*' } |
        Sort-Object -Property Primary -Descending | Select-Object -First 1
    if (-not $virtual) {
        Write-Output 'There is no virtual display to change'
        return
    }

    $device = [DisplayManager]::GetDeviceName($virtual)
    $current = [DisplayManager]::GetCurrentMode($device)
    $wanted = Get-StreamRefreshRate
    $was = "$($current.Width)x$($current.Height) $($current.Frequency) Hz"
    $sameSize = $current.Width -eq $width -and $current.Height -eq $height
    if ($sameSize -and [Math]::Abs($current.Frequency - $wanted) -le 1) {
        Write-Output "Keeping the virtual display at $was for a ${width}x${height} client"
        return
    }

    $rates = @([DisplayManager]::GetModes($device) | Where-Object { $_.Width -eq $width -and $_.Height -eq $height } |
        ForEach-Object { [int]$_.Frequency } | Sort-Object -Unique)
    $rate = Select-VirtualRefreshRate $rates $wanted
    if ($null -eq $rate) {
        Write-Output "The virtual display is at $was and doesn't have ${width}x${height} at $wanted Hz or more; creating it again"
        Reset-VirtualDisplay $current
        return
    }
    if ($sameSize -and [Math]::Abs($rate - $current.Frequency) -le 1) {
        Write-Output "Keeping the virtual display at $was for a ${width}x${height} client"
        return
    }
    Write-Output "Switching the virtual display from $was to ${width}x${height} $rate Hz"
    [DisplayManager]::SetMode($device, [uint32]$width, [uint32]$height, [uint32]$rate)
}
