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
        Select-RefreshRate @(60, 97, 100, 119) 97 | Should -Be 97
    }

    It "takes the next lower rate over a higher one" {
        Select-RefreshRate @(60, 119, 144) 97 | Should -Be 60
        Select-RefreshRate @(60, 100, 119) 97 | Should -Be 60
        Select-RefreshRate @(144, 59, 75, 60) 97 | Should -Be 75
    }

    It "takes the lowest higher rate when the display has none lower" {
        Select-RefreshRate @(165, 119, 144) 97 | Should -Be 119
    }

    It "matches fractional client rates to the whole rate Windows lists" {
        # Windows lists 59.94 Hz as 59, and a 59.94 fps client asks for 59
        Select-RefreshRate @(50, 59, 60) 59.94 | Should -Be 59
        # A client a hair under a whole rate still gets it
        Select-RefreshRate @(50, 60) 59.995 | Should -Be 60
    }

    It "returns nothing when the display lists no rates" {
        Select-RefreshRate @() 60 | Should -BeNullOrEmpty
    }
}
