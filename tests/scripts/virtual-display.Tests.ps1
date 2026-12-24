BeforeAll {
    $env:SUNSHINE_PLUGIN_DATA_DIR = $TestDrive

    $script:pluginDir = Join-Path $PSScriptRoot "..\..\src_assets\windows\assets\plugins\virtual-display"
    . (Join-Path $pluginDir "vdisplay.ps1")

    function New-Mode([int]$Width, [int]$Height, [int]$Frequency = 60) {
        [pscustomobject]@{ Width = $Width; Height = $Height; Frequency = $Frequency }
    }

    # The resolutions SudoVDA offers for a display created at a resolution
    function Get-DriverModes([int]$Width, [int]$Height) {
        New-Mode 800 600
        New-Mode 1280 720
        New-Mode 1366 768
        New-Mode 1920 1080
        New-Mode 2560 1440
        New-Mode 3840 2160
        foreach ($percent in 100, 50, 75, 125, 150) {
            New-Mode ([Math]::Floor($Width * $percent / 100)) ([Math]::Floor($Height * $percent / 100))
        }
    }

    function Select-Size([int]$Width, [int]$Height, $Current) {
        $size = Select-StreamResolution (Get-DriverModes 1720 1440) $Width $Height $Current
        "$($size.Width)x$($size.Height)"
    }
}

AfterAll {
    Remove-Item Env:\SUNSHINE_PLUGIN_DATA_DIR -ErrorAction SilentlyContinue
}

Describe "Select-StreamResolution" {
    It "picks <Expected> for <Share>% of a 3440x1440 display" -TestCases @(
        @{ Share = 30; Width = 1032; Expected = "1720x1440" }
        @{ Share = 40; Width = 1376; Expected = "1720x1440" }
        @{ Share = 50; Width = 1720; Expected = "1720x1440" }
        @{ Share = 60; Width = 2064; Expected = "1720x1440" }
        @{ Share = 70; Width = 2408; Expected = "2560x1440" }
    ) {
        Select-Size $Width 1440 (New-Mode 1720 1440) | Should -Be $Expected
    }

    It "goes back to the stream's own resolution" {
        Select-Size 1720 1440 (New-Mode 2560 1440) | Should -Be "1720x1440"
    }

    It "leaves a resolution that no longer suits the stream" {
        Select-Size 1032 1440 (New-Mode 2560 1440) | Should -Be "1290x1080"
    }

    It "replaces a resolution that would be enlarged" {
        Select-Size 2400 1350 (New-Mode 1920 1080) | Should -Be "2560x1440"
    }

    It "uses the largest resolution when the stream is larger than all of them" {
        Select-Size 7680 4320 (New-Mode 1920 1080) | Should -Be "3840x2160"
    }

    It "keeps the current resolution when the display lists none" {
        $size = Select-StreamResolution @() 1920 1080 (New-Mode 1720 1440)
        "$($size.Width)x$($size.Height)" | Should -Be "1720x1440"
    }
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

    It "takes the highest rate when none is high enough" {
        Select-VirtualRefreshRate @(60, 240, 120) 480 | Should -Be 240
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
        $script:physical = [pscustomobject]@{ Name = "DISPLAY1"; Active = $true; Primary = $false; DevicePath = "\\?\DISPLAY#BNQ7F5E#1" }
        $script:virtual = [pscustomobject]@{ Name = "DISPLAY6"; Active = $true; Primary = $true; DevicePath = "\\?\DISPLAY#SMKD1CE#1" }
    }

    BeforeEach {
        [DisplayManager]::Targets = @($physical, $virtual)
        [DisplayManager]::Modes = @((New-Mode 1720 1440 120), (New-Mode 1720 1440 240), (New-Mode 2560 1440 60), (New-Mode 2560 1440 120))
        [DisplayManager]::Current = New-Mode 1720 1440 120
        [DisplayManager]::Set = ""
        $env:SUNSHINE_CLIENT_WIDTH = "2408"
        $env:SUNSHINE_CLIENT_HEIGHT = "1440"
        $env:SUNSHINE_CLIENT_FPS = "120"
        $env:SUNSHINE_PLUGIN_OPT_FPS_MULTIPLIER = "1"
        $env:SUNSHINE_PLUGIN_OPT_REAPPLY_ON_RESUME = "true"
    }

    AfterAll {
        Remove-Item Env:\SUNSHINE_CLIENT_WIDTH, Env:\SUNSHINE_CLIENT_HEIGHT, Env:\SUNSHINE_CLIENT_FPS, Env:\SUNSHINE_PLUGIN_OPT_FPS_MULTIPLIER, Env:\SUNSHINE_PLUGIN_OPT_REAPPLY_ON_RESUME -ErrorAction SilentlyContinue
    }

    It "switches the virtual display" {
        Set-VirtualDisplayMode
        [DisplayManager]::Set | Should -Be "DISPLAY6 2560x1440@120"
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
