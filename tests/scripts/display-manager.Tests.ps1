BeforeAll {
    # display.ps1 loads the plugin helpers and compiles its Windows code when dot-sourced; a stub helper file stands in
    # for both, so only its PowerShell functions are loaded.
    $helpers = Join-Path $TestDrive "PluginHelpers.ps1"
    Set-Content -LiteralPath $helpers -Value "function Import-CompiledType([string]`$Name, [string]`$Source) {}"
    $env:SUNSHINE_PLUGIN_HELPERS = $helpers
    $env:SUNSHINE_PLUGIN_DATA_DIR = $TestDrive

    . (Join-Path $PSScriptRoot "..\..\src_assets\windows\assets\plugins\display-manager\display.ps1")
}

AfterAll {
    Remove-Item Env:\SUNSHINE_PLUGIN_HELPERS, Env:\SUNSHINE_PLUGIN_DATA_DIR -ErrorAction SilentlyContinue
}

Describe "Select-RefreshRate" {
    It "uses the client's rate when the display has it" {
        Select-RefreshRate @(60, 97, 100, 119.88) 97 | Should -Be 97
        Select-RefreshRate @(50, 59.9401, 60) 59.94 | Should -Be 59.9401
        Select-RefreshRate @(29.9997, 59.9726, 99.9816) 99.98 | Should -Be 99.9816
    }

    It "takes the next lower rate over a higher one" {
        Select-RefreshRate @(60, 119.88, 144) 97 | Should -Be 60
        Select-RefreshRate @(144, 59.94, 75, 60) 97 | Should -Be 75
        Select-RefreshRate @(30, 60, 100) 99.98 | Should -Be 60
        Select-RefreshRate @(59.9401, 60) 59.99 | Should -Be 59.9401
    }

    It "stays at or below the frame rate limit" {
        Select-RefreshRate @(60, 97, 100, 120) 100 97 | Should -Be 97
        Select-RefreshRate @(29.9997, 59.9726, 99.9816) 100 97 | Should -Be 59.9726
        Select-RefreshRate @(60, 75, 78, 79, 100) 100 78.5 | Should -Be 78
        Select-RefreshRate @(50, 59.9401, 60) 60 59 | Should -Be 50
    }

    It "stays at or below the client's rate when the limit is higher" {
        Select-RefreshRate @(60, 100, 120, 144) 100 144 | Should -Be 100
    }

    It "takes the lowest rate when all are above the client's or the limit" {
        Select-RefreshRate @(165, 119.88, 144) 97 | Should -Be 119.88
        Select-RefreshRate @(144, 60, 100) 60 57 | Should -Be 60
    }

    It "takes the next higher rate when asked to" {
        Select-RefreshRate @(144, 60, 119.88) 97 0 "higher" | Should -Be 119.88
        Select-RefreshRate @(60, 100, 120) 100 97 "higher" | Should -Be 100
        Select-RefreshRate @(59.9401, 119.88) 60 0 "higher" | Should -Be 119.88
    }

    It "still uses the exact rate when asked for the next higher one" {
        Select-RefreshRate @(60, 97, 100) 97 0 "higher" | Should -Be 97
        Select-RefreshRate @(60, 97, 100) 100 97 "higher" | Should -Be 97
        Select-RefreshRate @(50, 59.9401, 60) 59.94 0 "higher" | Should -Be 59.9401
    }

    It "takes the highest rate when asked for a higher one and all are below" {
        Select-RefreshRate @(60, 120, 30) 144 0 "higher" | Should -Be 120
    }

    It "returns nothing when the display lists no rates" {
        Select-RefreshRate @() 60 | Should -BeNullOrEmpty
        Select-RefreshRate @() 60 0 "higher" | Should -BeNullOrEmpty
    }
}

Describe "Get-EdidTimings" {
    BeforeAll {
        # Writes a detailed timing the way an EDID has it
        function Set-Timing([byte[]]$Edid, [int]$At, [int]$Clock, [int]$Width, [int]$TotalWidth, [int]$Height, [int]$TotalHeight, [int]$Flags = 0) {
            $blankWidth = $TotalWidth - $Width
            $blankHeight = $TotalHeight - $Height
            $Edid[$At] = $Clock -band 0xFF
            $Edid[$At + 1] = $Clock -shr 8
            $Edid[$At + 2] = $Width -band 0xFF
            $Edid[$At + 3] = $blankWidth -band 0xFF
            $Edid[$At + 4] = (($Width -shr 8) -shl 4) -bor ($blankWidth -shr 8)
            $Edid[$At + 5] = $Height -band 0xFF
            $Edid[$At + 6] = $blankHeight -band 0xFF
            $Edid[$At + 7] = (($Height -shr 8) -shl 4) -bor ($blankHeight -shr 8)
            $Edid[$At + 17] = $Flags
        }
    }

    It "reads the timings of the base block and a CTA extension" {
        $edid = New-Object byte[] 256
        Set-Timing $edid 54 31975 3440 3600 1440 1481
        $edid[128] = 2
        $edid[130] = 4
        Set-Timing $edid 132 54350 3440 3600 1440 1510
        $timings = @(Get-EdidTimings $edid)
        $timings.Count | Should -Be 2
        $timings[0].Width | Should -Be 3440
        $timings[0].Height | Should -Be 1440
        [Math]::Round($timings[0].Rate, 4) | Should -Be 59.9726
        [Math]::Round($timings[1].Rate, 4) | Should -Be 99.9816
    }

    It "skips interlaced timings and other extensions" {
        $edid = New-Object byte[] 256
        Set-Timing $edid 54 7425 1920 2200 1080 1125 0x80
        $edid[128] = 0x70
        $edid[130] = 4
        Set-Timing $edid 132 54350 3440 3600 1440 1510
        @(Get-EdidTimings $edid).Count | Should -Be 0
    }

    It "returns nothing without an EDID" {
        @(Get-EdidTimings $null).Count | Should -Be 0
        @(Get-EdidTimings (New-Object byte[] 64)).Count | Should -Be 0
    }
}

Describe "Get-DisplayEdid" {
    It "finds the display's registry key from its device path" {
        Mock Get-ItemProperty { [pscustomobject]@{ EDID = [byte[]](1, 2, 3) } }
        Get-DisplayEdid '\\?\DISPLAY#BNQ7F5E#5&eb70393&e&UID265#{e6f07b5f-ee97-4a90-b076-33f57bf4eaa7}' | Should -Be 1, 2, 3
        Should -Invoke Get-ItemProperty -ParameterFilter {
            $LiteralPath -eq 'HKLM:\SYSTEM\CurrentControlSet\Enum\DISPLAY\BNQ7F5E\5&eb70393&e&UID265\Device Parameters'
        }
    }

    It "returns nothing for another kind of path" {
        Get-DisplayEdid "path" | Should -BeNullOrEmpty
    }
}

Describe "Get-ExactRates" {
    BeforeAll {
        $timings = @(
            [pscustomobject]@{ Width = 3440; Height = 1440; Rate = 59.9726 }
            [pscustomobject]@{ Width = 3440; Height = 1440; Rate = 29.9997 }
            [pscustomobject]@{ Width = 3440; Height = 1440; Rate = 99.9816 }
        )
    }

    It "takes the exact rates from the display's timings" {
        $rates = Get-ExactRates @(30, 60, 100) @(30.0, 60.0, 100.0) $timings 3440 1440
        $rates.Listed | Should -Be 30, 60, 100
        $rates.Rate | Should -Be 29.9997, 59.9726, 99.9816
    }

    It "uses the native resolution's timings for one without its own, for the closest rate" {
        $rates = Get-ExactRates @(59, 60, 100) @(59.9401, 60.0, 100.0) $timings 1920 1080
        $rates.Rate | Should -Be 59.9401, 59.9726, 99.9816
    }

    It "keeps the rates no timing is close to" {
        (Get-ExactRates @(75, 119) @(75.0, 119.8801) $timings 3440 1440).Rate | Should -Be 75, 119.8801
    }

    It "uses the whole rates when nothing else is known" {
        (Get-ExactRates @(60, 100) @() @() 3440 1440).Rate | Should -Be 60, 100
    }
}

Describe "Set-StreamDisplay" {
    BeforeAll {
        # Stands in for the Windows code, as a display with the modes of a 99.98 Hz monitor
        Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
public class DisplayManager {
    public class Mode { public uint Width; public uint Height; public uint Frequency; }
    public static uint SetFrequency;
    public static uint CurrentFrequency;
    public static double SignalRate;
    public static bool DxgiFails;
    public static bool MakePrimary(object target) { return false; }
    public static string GetDeviceName(object target) { return "TEST"; }
    public static Mode GetCurrentMode(string device) { return new Mode { Width = 3440, Height = 1440, Frequency = CurrentFrequency }; }
    public static List<Mode> GetModes(string device) {
        List<Mode> modes = new List<Mode>();
        foreach (uint rate in new uint[] {30, 60, 100}) {
            modes.Add(new Mode { Width = 3440, Height = 1440, Frequency = rate });
        }
        return modes;
    }
    public static List<double> GetDxgiRates(string device, uint width, uint height) {
        if (DxgiFails) { throw new Exception("no DXGI"); }
        return new List<double> {30, 60, 100};
    }
    public static double GetSignalRate(object target) { return SignalRate; }
    public static void SetMode(string device, uint width, uint height, uint frequency) { SetFrequency = frequency; }
}
'@
        Mock Get-PhysicalDisplays { [pscustomobject]@{ Active = $true; Primary = $true; FriendlyName = "Monitor"; DevicePath = "path" } }
        Mock Get-EdidTimings { [pscustomobject]@{ Width = 3440; Height = 1440; Rate = 99.9816 } }
        Mock Save-DisplayLayout {}
        $names = "WIDTH", "HEIGHT", "FPS", "FPS_X100", "FPS_X1000", "FPS_LIMIT_X1000" | ForEach-Object { "Env:\SUNSHINE_CLIENT_$_" }
        $names += "Env:\SUNSHINE_PLUGIN_OPT_REFRESH_FALLBACK"
    }

    BeforeEach {
        Remove-Item $names -ErrorAction SilentlyContinue
        $env:SUNSHINE_CLIENT_WIDTH = "3440"
        $env:SUNSHINE_CLIENT_HEIGHT = "1440"
        $env:SUNSHINE_CLIENT_FPS = "100"
        [DisplayManager]::SetFrequency = 0
        [DisplayManager]::CurrentFrequency = 50
        [DisplayManager]::SignalRate = 0
        [DisplayManager]::DxgiFails = $false
    }

    AfterAll {
        Remove-Item $names -ErrorAction SilentlyContinue
    }

    It "uses the display's 99.98 Hz for a 99.98 fps client, which Windows calls 100" {
        $env:SUNSHINE_CLIENT_FPS_X100 = "9998"
        $env:SUNSHINE_CLIENT_FPS_X1000 = "99982"
        Set-StreamDisplay | Should -Match "99.982 Hz for a 99.982 fps client \(available: 30, 60, 99.982 Hz; fallback: next lower\)"
        [DisplayManager]::SetFrequency | Should -Be 100
    }

    It "uses the hundredths or whole frame rate when there is nothing finer" {
        Set-StreamDisplay | Should -Match "for a 100 fps client \("
        $env:SUNSHINE_CLIENT_FPS_X100 = "9998"
        Set-StreamDisplay | Should -Match "99.982 Hz for a 99.98 fps client \("
    }

    It "uses the frame rate limit the client asked for, and logs it" {
        $env:SUNSHINE_CLIENT_FPS_LIMIT_X1000 = "97000"
        Set-StreamDisplay | Should -Match "60 Hz for a 100 fps client with a 97 fps limit \("
        [DisplayManager]::SetFrequency | Should -Be 60
    }

    It "uses the next higher rate when set to, and logs it" {
        $env:SUNSHINE_PLUGIN_OPT_REFRESH_FALLBACK = "higher"
        $env:SUNSHINE_CLIENT_FPS_LIMIT_X1000 = "97000"
        Set-StreamDisplay | Should -Match "99.982 Hz for a 100 fps client with a 97 fps limit \(.*; fallback: next higher\)"
        [DisplayManager]::SetFrequency | Should -Be 100
    }

    It "doesn't pass over 99.98 Hz for a 100 fps client when set to the next higher rate" {
        $env:SUNSHINE_PLUGIN_OPT_REFRESH_FALLBACK = "higher"
        Mock Get-DisplayRates {
            [pscustomobject]@{ Listed = 100; Nominal = 100.0; Rate = 99.9816 }
            [pscustomobject]@{ Listed = 120; Nominal = 120.0; Rate = 120.0 }
        }
        Set-StreamDisplay | Should -Match "99.982 Hz for a 100 fps client \("
        [DisplayManager]::SetFrequency | Should -Be 100
    }

    It "uses the next lower rate for an unknown setting" {
        $env:SUNSHINE_PLUGIN_OPT_REFRESH_FALLBACK = "other"
        $env:SUNSHINE_CLIENT_FPS = "97"
        Set-StreamDisplay | Should -Match " 60 Hz for a 97 fps client \(.*; fallback: next lower\)"
        [DisplayManager]::SetFrequency | Should -Be 60
    }

    It "keeps a rate slightly above the whole one it goes by for a client at that whole rate only" {
        Mock Get-EdidTimings { [pscustomobject]@{ Width = 3440; Height = 1440; Rate = 60.02 } }
        $env:SUNSHINE_CLIENT_FPS = "60"
        Set-StreamDisplay | Should -Match "60.02 Hz for a 60 fps client \("
        [DisplayManager]::SetFrequency | Should -Be 60
        $env:SUNSHINE_CLIENT_FPS_X1000 = "59980"
        Set-StreamDisplay | Should -Match " 30 Hz for a 59.98 fps client \("
    }

    It "leaves a display that is already in the mode" {
        [DisplayManager]::CurrentFrequency = 100
        Set-StreamDisplay | Should -Match "already at 3440x1440 99.982 Hz"
        [DisplayManager]::SetFrequency | Should -Be 0
    }

    It "warns when the display runs at another rate than the one picked" {
        [DisplayManager]::SignalRate = 99.9816
        @(Set-StreamDisplay) -match "Warning" | Should -BeNullOrEmpty
        [DisplayManager]::SignalRate = 100
        @(Set-StreamDisplay) -match "Warning" | Should -Be "Warning: Monitor runs at 100 Hz, not 99.982 Hz"
    }

    It "uses the whole rates when the exact ones can't be read" {
        [DisplayManager]::DxgiFails = $true
        Set-StreamDisplay 3>$null | Should -Match "100 Hz for a 100 fps client \(available: 30, 60, 100 Hz; fallback: next lower\)"
        [DisplayManager]::SetFrequency | Should -Be 100
    }
}
