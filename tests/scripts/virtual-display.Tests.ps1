BeforeAll {
    $env:SUNSHINE_PLUGIN_DATA_DIR = $TestDrive

    $script:pluginDir = Join-Path $PSScriptRoot "..\..\src_assets\windows\assets\plugins\virtual-display"
    . (Join-Path $pluginDir "vdisplay.ps1")
    . (Join-Path $pluginDir "color.ps1")

    function New-Mode([int]$Width, [int]$Height, [int]$Frequency = 60) {
        [pscustomobject]@{ Width = $Width; Height = $Height; Frequency = $Frequency }
    }
}

AfterAll {
    Remove-Item Env:\SUNSHINE_PLUGIN_DATA_DIR -ErrorAction SilentlyContinue
}

Describe "Select-VirtualRefreshRate" {
    It "takes the wanted rate however Windows rounds it" {
        Select-VirtualRefreshRate @(60, 120, 239) 239.44 | Should -Be 239
        Select-VirtualRefreshRate @(479, 958) 478.88 | Should -Be 479
        Select-VirtualRefreshRate @(119, 144) 120 | Should -Be 119
    }

    It "takes the next higher rate when it doesn't have the wanted one" {
        Select-VirtualRefreshRate @(60, 90, 120, 240) 97 | Should -Be 120
    }

    It "takes none when none is high enough" {
        Select-VirtualRefreshRate @(60, 240, 120) 480 | Should -BeNullOrEmpty
        Select-VirtualRefreshRate @() 60 | Should -BeNullOrEmpty
    }
}

Describe "Get-StreamRefreshRate" {
    AfterEach {
        Remove-Item Env:\SUNSHINE_CLIENT_FPS, Env:\SUNSHINE_CLIENT_FPS_X100, Env:\SUNSHINE_PLUGIN_OPT_FPS_MULTIPLIER -ErrorAction SilentlyContinue
    }

    It "multiplies the client's exact rate" {
        $env:SUNSHINE_CLIENT_FPS = "120"
        $env:SUNSHINE_CLIENT_FPS_X100 = "11972"
        $env:SUNSHINE_PLUGIN_OPT_FPS_MULTIPLIER = "2"
        Get-StreamRefreshRate | Should -Be 239.44
    }

    It "uses the whole rate when there is no exact one" {
        $env:SUNSHINE_CLIENT_FPS = "60"
        $env:SUNSHINE_PLUGIN_OPT_FPS_MULTIPLIER = "1"
        Get-StreamRefreshRate | Should -Be 60
    }
}

Describe "New-VirtualDisplay" {
    BeforeAll {
        $displayHelpers = Join-Path $TestDrive "helpers.ps1"
        Set-Content -LiteralPath $displayHelpers -Value ""
        $script:steps = [Collections.Generic.List[string]]::new()
        Mock Start-Vdisplay {
            $steps.Add("start $($Arguments -join ' ')")
            $process = [pscustomobject]@{ ExitCode = $exitCode; Ready = $ready }
            $process | Add-Member ScriptMethod WaitForExit { if ($args.Count -gt 0) { $this.Ready } } -PassThru
        }
        Mock Switch-ToExtendMode { $steps.Add("extend") }
        Mock Get-DisplaysOn { $steps.Add("record"); , @("physical") }
        Mock Restore-DisplaysOn { $steps.Add("restore $Before") }
        Mock Enable-VirtualDisplayWideColor { $steps.Add("color") }
        Mock Start-Sleep { $steps.Add("settle $Seconds") }
    }

    BeforeEach {
        $steps.Clear()
        $script:exitCode = 0
        $script:ready = $true
        $env:SUNSHINE_PLUGIN_OPT_EXCLUSIVE = "false"
        $env:SUNSHINE_PLUGIN_OPT_SHARED = "false"
        $env:SUNSHINE_PLUGIN_OPT_HDR = "client"
        $env:SUNSHINE_PLUGIN_OPT_SDR_10BIT = "false"
        $env:SUNSHINE_PLUGIN_OPT_SETTLE_SECONDS = "0"
    }

    AfterAll {
        Remove-Item Env:\SUNSHINE_PLUGIN_OPT_EXCLUSIVE, Env:\SUNSHINE_PLUGIN_OPT_SHARED, Env:\SUNSHINE_PLUGIN_OPT_HDR, Env:\SUNSHINE_PLUGIN_OPT_SDR_10BIT, Env:\SUNSHINE_PLUGIN_OPT_SETTLE_SECONDS -ErrorAction SilentlyContinue
    }

    It "keeps the displays that were on" {
        New-VirtualDisplay 239.44
        $steps | Should -Be @("record", "start start --fps 239.44 --primary", "restore physical")
    }

    It "passes on the options and a resolution" {
        $env:SUNSHINE_PLUGIN_OPT_EXCLUSIVE = "true"
        $env:SUNSHINE_PLUGIN_OPT_SHARED = "true"
        $env:SUNSHINE_PLUGIN_OPT_HDR = "on"
        $env:SUNSHINE_PLUGIN_OPT_SDR_10BIT = "true"
        $env:SUNSHINE_PLUGIN_OPT_SETTLE_SECONDS = "3"
        New-VirtualDisplay 240 1920 2160
        $steps | Should -Be @("start start --fps 240 --width 1920 --height 2160 --name Sunshine --exclusive --hdr true", "color", "settle 3")
    }

    It "turns HDR off" {
        $env:SUNSHINE_PLUGIN_OPT_HDR = "off"
        New-VirtualDisplay 60
        $steps[1] | Should -Be "start start --fps 60 --primary --no-hdr"
    }

    It "switches to extend mode when the display is slow to appear" {
        $script:ready = $false
        New-VirtualDisplay 60
        $steps | Should -Contain "extend"
    }

    It "still creates the display without the Display Manager helpers" {
        $displayHelpers = Join-Path $TestDrive "missing.ps1"
        New-VirtualDisplay 60
        $steps | Should -Be @("start start --fps 60 --primary")
    }

    It "fails when vdisplay does" {
        $script:exitCode = 1
        { New-VirtualDisplay 60 } | Should -Throw "*exit code 1*"
        $steps | Should -Not -Contain "restore physical"
    }
}

Describe "Reset-VirtualDisplay" {
    BeforeAll {
        $script:steps = [Collections.Generic.List[string]]::new()
        Mock Invoke-Vdisplay { $steps.Add("$Arguments"); $stopCode }
        Mock Get-StreamRefreshRate { 240 }
        Mock New-VirtualDisplay {
            $steps.Add("create ${Width}x${Height}@$RefreshRate")
            if ($steps.Count -le 1 + $failures) { throw "no display" }
        }
    }

    BeforeEach {
        $steps.Clear()
        $script:stopCode = 0
        $script:failures = 0
        $retrySeconds = 15
    }

    It "removes the display before creating it for the client" {
        Reset-VirtualDisplay (New-Mode 1920 2160 120)
        $steps | Should -Be @("stop", "create 0x0@240")
    }

    It "goes back to the previous mode when the client's fails" {
        $script:failures = 1
        $output = Reset-VirtualDisplay (New-Mode 1920 2160 120)
        $steps | Should -Be @("stop", "create 0x0@240", "create 1920x2160@120")
        ($output -join "`n") | Should -Match "could not create the virtual display for the client: no display"
    }

    It "fails when the previous mode fails too" {
        $script:failures = 2
        { Reset-VirtualDisplay (New-Mode 1920 2160 120) } | Should -Throw "*no display*"
    }

    It "doesn't try again without enough time left" {
        $script:failures = 1
        $retrySeconds = 0
        { Reset-VirtualDisplay (New-Mode 1920 2160 120) } | Should -Throw "*no time left*"
        $steps | Should -Be @("stop", "create 0x0@240")
    }

    It "creates nothing when the display can't be removed" {
        $script:stopCode = 1
        { Reset-VirtualDisplay (New-Mode 1920 2160 120) } | Should -Throw "*vdisplay stop failed*"
        $steps | Should -Be @("stop")
    }
}

Describe "Set-VirtualDisplayMode" {
    BeforeAll {
        # Stands in for the Display Manager plugin's Windows code, with one physical and one virtual display
        class DisplayManager {
            static [object[]] $Targets
            static [object[]] $Modes
            static [object] $Current
            static [string] $Set
            static [object[]] GetTargets() { return [DisplayManager]::Targets }
            static [string] GetDeviceName([object] $target) { return $target.Name }
            static [object[]] GetModes([string] $device) { return [DisplayManager]::Modes }
            static [object] GetCurrentMode([string] $device) { return [DisplayManager]::Current }
            static [void] SetMode([string] $device, [uint32] $width, [uint32] $height, [uint32] $rate) {
                [DisplayManager]::Set = "$device ${width}x${height}@$rate"
            }
        }
        # Hides the path vdisplay.ps1 set, so the plugin's own file is never loaded or written
        $stub = Join-Path $TestDrive "display.ps1"
        Set-Content -LiteralPath $stub -Value ""
        $displayHelpers = $stub
        Mock Reset-VirtualDisplay { $script:reset = "$($Previous.Width)x$($Previous.Height)@$($Previous.Frequency)" }
        $script:physical = [pscustomobject]@{ Name = "DISPLAY1"; Active = $true; Primary = $false; DevicePath = "\\?\DISPLAY#BNQ7F5E#1" }
        $script:virtual = [pscustomobject]@{ Name = "DISPLAY6"; Active = $true; Primary = $true; DevicePath = "\\?\DISPLAY#SMKD1CE#1" }
    }

    BeforeEach {
        [DisplayManager]::Targets = @($physical, $virtual)
        [DisplayManager]::Modes = @((New-Mode 1720 1440 120), (New-Mode 1720 1440 240), (New-Mode 2560 1440 60), (New-Mode 2560 1440 120))
        [DisplayManager]::Current = New-Mode 1720 1440 120
        [DisplayManager]::Set = ""
        $script:reset = ""
        $env:SUNSHINE_CLIENT_WIDTH = "2560"
        $env:SUNSHINE_CLIENT_HEIGHT = "1440"
        $env:SUNSHINE_CLIENT_FPS = "120"
        $env:SUNSHINE_PLUGIN_OPT_FPS_MULTIPLIER = "1"
        $env:SUNSHINE_PLUGIN_OPT_REAPPLY_ON_RESUME = "true"
    }

    AfterAll {
        Remove-Item Env:\SUNSHINE_CLIENT_WIDTH, Env:\SUNSHINE_CLIENT_HEIGHT, Env:\SUNSHINE_CLIENT_FPS, Env:\SUNSHINE_PLUGIN_OPT_FPS_MULTIPLIER, Env:\SUNSHINE_PLUGIN_OPT_REAPPLY_ON_RESUME -ErrorAction SilentlyContinue
    }

    It "switches to the client's resolution when the display has it" {
        Set-VirtualDisplayMode
        [DisplayManager]::Set | Should -Be "DISPLAY6 2560x1440@120"
        $reset | Should -BeNullOrEmpty
    }

    It "creates the display again when it doesn't have the resolution" {
        $env:SUNSHINE_CLIENT_WIDTH = "2408"
        Set-VirtualDisplayMode
        $reset | Should -Be "1720x1440@120"
        [DisplayManager]::Set | Should -BeNullOrEmpty
    }

    It "creates the display again when it only has lower refresh rates" {
        $env:SUNSHINE_CLIENT_FPS = "240"
        Set-VirtualDisplayMode
        $reset | Should -Be "1720x1440@120"
        [DisplayManager]::Set | Should -BeNullOrEmpty
    }

    It "keeps a higher refresh rate when the display doesn't have the client's" {
        $env:SUNSHINE_CLIENT_WIDTH = "1720"
        $env:SUNSHINE_CLIENT_FPS = "90"
        Set-VirtualDisplayMode
        $reset | Should -BeNullOrEmpty
        [DisplayManager]::Set | Should -BeNullOrEmpty
    }

    It "does nothing when the display already suits the client" {
        $env:SUNSHINE_CLIENT_WIDTH = "1720"
        [DisplayManager]::Current = New-Mode 1720 1440 119
        Set-VirtualDisplayMode
        [DisplayManager]::Set | Should -BeNullOrEmpty
    }

    It "changes only the refresh rate for a client with another frame rate" {
        $env:SUNSHINE_CLIENT_WIDTH = "1720"
        $env:SUNSHINE_CLIENT_FPS = "240"
        Set-VirtualDisplayMode
        [DisplayManager]::Set | Should -Be "DISPLAY6 1720x1440@240"
    }

    It "never changes a physical display" {
        [DisplayManager]::Targets = @($physical)
        Set-VirtualDisplayMode
        $reset | Should -BeNullOrEmpty
        [DisplayManager]::Set | Should -BeNullOrEmpty
    }

    It "does nothing without a client resolution" {
        $env:SUNSHINE_CLIENT_WIDTH = ""
        Set-VirtualDisplayMode
        [DisplayManager]::Set | Should -BeNullOrEmpty
    }

    It "does nothing without the Display Manager helpers" {
        $displayHelpers = Join-Path $TestDrive "missing.ps1"
        Set-VirtualDisplayMode
        [DisplayManager]::Set | Should -BeNullOrEmpty
    }
}

Describe "resume.ps1" {
    AfterEach {
        Remove-Item Env:\SUNSHINE_PLUGIN_OPT_REAPPLY_ON_RESUME, Env:\SUNSHINE_CLIENT_WIDTH, Env:\SUNSHINE_CLIENT_HEIGHT -ErrorAction SilentlyContinue
    }

    It "does nothing when the option is off" {
        $env:SUNSHINE_PLUGIN_OPT_REAPPLY_ON_RESUME = "false"
        $output = & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $pluginDir "resume.ps1")
        $LASTEXITCODE | Should -Be 0
        $output | Should -Be "Matching the resolution on resume is off"
    }

    It "runs when the option is on" {
        $env:SUNSHINE_PLUGIN_OPT_REAPPLY_ON_RESUME = "true"
        $output = & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $pluginDir "resume.ps1")
        $LASTEXITCODE | Should -Be 0
        $output | Should -Match "did not send a resolution"
    }

    It "lets the client resume when the display can't be changed" {
        # Without the plugin helpers, loading the Display Manager functions fails
        $env:SUNSHINE_PLUGIN_OPT_REAPPLY_ON_RESUME = "true"
        $env:SUNSHINE_CLIENT_WIDTH = "2408"
        $env:SUNSHINE_CLIENT_HEIGHT = "1440"
        $output = & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $pluginDir "resume.ps1")
        $LASTEXITCODE | Should -Be 0
        ($output -join "`n") | Should -Match "Warning: could not match the virtual display"
    }
}
