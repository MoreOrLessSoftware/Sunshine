BeforeAll {
    . (Join-Path $PSScriptRoot "..\..\src_assets\windows\assets\plugins\rtss-limit\rtss.ps1")
}

Describe "Get-RtssClientLimit" {
    BeforeEach {
        $env:SUNSHINE_CLIENT_FPS = "100"
        $env:SUNSHINE_CLIENT_FPS_X100 = "9998"
        $env:SUNSHINE_CLIENT_FPS_X1000 = "99980"
        Remove-Item Env:\SUNSHINE_CLIENT_FPS_LIMIT_X1000 -ErrorAction SilentlyContinue
    }

    AfterAll {
        Remove-Item Env:\SUNSHINE_CLIENT_FPS, Env:\SUNSHINE_CLIENT_FPS_X100, Env:\SUNSHINE_CLIENT_FPS_X1000,
            Env:\SUNSHINE_CLIENT_FPS_LIMIT_X1000 -ErrorAction SilentlyContinue
    }

    It "uses the limit the client asked for over its frame rate" {
        $env:SUNSHINE_CLIENT_FPS_LIMIT_X1000 = "97000"
        $limit = Get-RtssClientLimit
        $limit.limit | Should -Be 97
        $limit.denominator | Should -Be 1
    }

    It "keeps a fractional limit to RTSS's nearest microsecond" {
        $env:SUNSHINE_CLIENT_FPS_LIMIT_X1000 = "78500"
        $limit = Get-RtssClientLimit
        $limit.limit / $limit.denominator | Should -BeGreaterThan 78.49
        $limit.limit / $limit.denominator | Should -BeLessOrEqual 78.5
    }

    It "uses the client's frame rate when it asked for no limit" {
        $limit = Get-RtssClientLimit
        $limit.limit | Should -Be 9998
        $limit.denominator | Should -Be 100
    }

    It "falls back to hundredths, then whole frames" {
        Remove-Item Env:\SUNSHINE_CLIENT_FPS_X1000
        (Get-RtssClientLimit).limit | Should -Be 9998
        Remove-Item Env:\SUNSHINE_CLIENT_FPS_X100
        (Get-RtssClientLimit).limit | Should -Be 100
    }
}
