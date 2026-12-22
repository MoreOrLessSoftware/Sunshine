BeforeAll {
    $sourcePath = Join-Path `
        $PSScriptRoot `
        "..\..\src_assets\windows\misc\sunshine-setup-process.ps1"

    function Write-LogMessage {
        param(
            [string]$Message,
            [string]$Level,
            [string]$Color
        )

        $null = $Message, $Level, $Color
    }

    . $sourcePath
}

Describe "Write-RedirectedProcessOutput" {
    BeforeEach {
        Mock Write-LogMessage {}
    }

    It "logs each non-empty redirected output line" {
        $outputPath = Join-Path $TestDrive "process-output.txt"
        Set-Content -LiteralPath $outputPath -Value @("first", "", "second")

        Write-RedirectedProcessOutput `
            -FilePath $outputPath `
            -Level "Information" `
            -Color "DarkGray"

        Should -Invoke -CommandName Write-LogMessage -Times 1 -Exactly -Scope It -ParameterFilter {
            $Message -eq "  first" -and
                $Level -eq "Information" -and
                $Color -eq "DarkGray"
        }
        Should -Invoke -CommandName Write-LogMessage -Times 1 -Exactly -Scope It -ParameterFilter {
            $Message -eq "  second" -and
                $Level -eq "Information" -and
                $Color -eq "DarkGray"
        }
    }

    It "ignores a missing redirected output file" {
        Write-RedirectedProcessOutput `
            -FilePath (Join-Path $TestDrive "missing.txt") `
            -Level "Warning"

        Should -Invoke -CommandName Write-LogMessage -Times 0 -Exactly -Scope It
    }

    It "ignores an empty redirected output file" {
        $outputPath = Join-Path $TestDrive "empty.txt"
        New-Item -ItemType File -Path $outputPath | Out-Null

        Write-RedirectedProcessOutput -FilePath $outputPath -Level "Warning"

        Should -Invoke -CommandName Write-LogMessage -Times 0 -Exactly -Scope It
    }

    It "logs redirected output without an optional color" {
        $outputPath = Join-Path $TestDrive "process-error.txt"
        Set-Content -LiteralPath $outputPath -Value "failure"

        Write-RedirectedProcessOutput -FilePath $outputPath -Level "Warning"

        Should -Invoke -CommandName Write-LogMessage -Times 1 -Exactly -Scope It -ParameterFilter {
            $Message -eq "  failure" -and
                $Level -eq "Warning" -and
                -not $Color
        }
    }
}

Describe "Invoke-RedirectedProcess" {
    BeforeEach {
        Mock Start-Process {
            [PSCustomObject]@{ ExitCode = 0 }
        }
    }

    It "passes arguments to Start-Process when supplied" {
        Invoke-RedirectedProcess `
            -ExecutablePath "tool.exe" `
            -Arguments "--flag" `
            -StandardOutputPath "stdout.txt" `
            -StandardErrorPath "stderr.txt"

        Should -Invoke -CommandName Start-Process -Times 1 -Exactly -Scope It -ParameterFilter {
            $FilePath -eq "tool.exe" -and
                $ArgumentList -eq "--flag" -and
                $RedirectStandardOutput -eq "stdout.txt" -and
                $RedirectStandardError -eq "stderr.txt" -and
                $Wait -and
                $PassThru -and
                $NoNewWindow
        }
    }

    It "omits ArgumentList when no arguments are supplied" {
        Invoke-RedirectedProcess `
            -ExecutablePath "tool.exe" `
            -StandardOutputPath "stdout.txt" `
            -StandardErrorPath "stderr.txt"

        Should -Invoke -CommandName Start-Process -Times 1 -Exactly -Scope It -ParameterFilter {
            $FilePath -eq "tool.exe" -and -not $ArgumentList
        }
    }
}

Describe "Invoke-ExecutableIfExist" {
    BeforeEach {
        Mock Write-LogMessage {}
        Mock Write-RedirectedProcessOutput {}
        Mock Invoke-RedirectedProcess {
            [PSCustomObject]@{ ExitCode = 0 }
        }
    }

    It "skips a missing executable" {
        $result = Invoke-ExecutableIfExist `
            -ExecutablePath (Join-Path $TestDrive "missing.exe") `
            -ExecutableName "Tool" `
            -MissingTarget "executable"

        $result | Should -Be 0
        Should -Invoke -CommandName Invoke-RedirectedProcess -Times 0 -Exactly -Scope It
        Should -Invoke -CommandName Write-LogMessage -Times 1 -Exactly -Scope It -ParameterFilter {
            $Message -like "*Skipped (executable not found)" -and
                $Level -eq "Information" -and
                $Color -eq "DarkGray"
        }
    }

    It "returns success and removes its temporary files" {
        $executablePath = Join-Path $TestDrive "tool.exe"
        New-Item -ItemType File -Path $executablePath | Out-Null
        $script:standardOutputPath = $null
        $script:standardErrorPath = $null
        Mock Invoke-RedirectedProcess {
            $script:standardOutputPath = $StandardOutputPath
            $script:standardErrorPath = $StandardErrorPath
            [PSCustomObject]@{ ExitCode = 0 }
        }

        $result = Invoke-ExecutableIfExist `
            -ExecutablePath $executablePath `
            -Arguments "--flag" `
            -Description "Running tool" `
            -Emoji "*" `
            -ExecutableName "Tool" `
            -MissingTarget "executable"

        $result | Should -Be 0
        Test-Path $script:standardOutputPath | Should -BeFalse
        Test-Path $script:standardErrorPath | Should -BeFalse
        Should -Invoke -CommandName Write-RedirectedProcessOutput -Times 2 -Exactly -Scope It
        Should -Invoke -CommandName Write-LogMessage -Times 1 -Exactly -Scope It -ParameterFilter {
            $Message -like "*Done" -and $Level -eq "Success"
        }
    }

    It "returns a non-zero exit code with the requested failure target" {
        $executablePath = Join-Path $TestDrive "tool.exe"
        New-Item -ItemType File -Path $executablePath -Force | Out-Null
        Mock Invoke-RedirectedProcess {
            [PSCustomObject]@{ ExitCode = 42 }
        }

        $result = Invoke-ExecutableIfExist `
            -ExecutablePath $executablePath `
            -ExecutableName "Script" `
            -MissingTarget "script" `
            -FailureTarget $executablePath

        $result | Should -Be 42
        Should -Invoke -CommandName Write-LogMessage -Times 1 -Exactly -Scope It -ParameterFilter {
            $Message -like "*Script exited with code 42: $executablePath" -and
                $Level -eq "Warning"
        }
    }

    It "returns a non-zero exit code without a failure target" {
        $executablePath = Join-Path $TestDrive "tool.exe"
        New-Item -ItemType File -Path $executablePath -Force | Out-Null
        Mock Invoke-RedirectedProcess {
            [PSCustomObject]@{ ExitCode = 7 }
        }

        $result = Invoke-ExecutableIfExist `
            -ExecutablePath $executablePath `
            -ExecutableName "Tool" `
            -MissingTarget "executable"

        $result | Should -Be 7
        Should -Invoke -CommandName Write-LogMessage -Times 1 -Exactly -Scope It -ParameterFilter {
            $Message -like "*Tool exited with code 7" -and
                $Level -eq "Warning"
        }
    }
}

Describe "Test-PluginInstalled" {
    BeforeEach {
        $root = Join-Path $TestDrive ([guid]::NewGuid())
        New-Item -ItemType Directory -Path (Join-Path $root "config") -Force | Out-Null
        $statePath = Join-Path $root "config\plugins.json"
    }

    It "is true for a plugin recorded as installed" {
        Set-Content -LiteralPath $statePath -Value '{"plugins": {"xgpad": {"active": true, "installed": true}}}'

        Test-PluginInstalled -Root $root -Id "xgpad" | Should -BeTrue
    }

    It "is false for a plugin recorded as not installed" {
        Set-Content -LiteralPath $statePath -Value '{"plugins": {"xgpad": {"installed": false}}}'

        Test-PluginInstalled -Root $root -Id "xgpad" | Should -BeFalse
    }

    It "is false for a plugin missing from the state" {
        Set-Content -LiteralPath $statePath -Value '{"plugins": {"nyrna": {"installed": true}}}'

        Test-PluginInstalled -Root $root -Id "xgpad" | Should -BeFalse
    }

    It "is false when there is no plugin state" {
        Test-PluginInstalled -Root $root -Id "xgpad" | Should -BeFalse
    }

    It "is false when the plugin state can't be read" {
        Set-Content -LiteralPath $statePath -Value '{ not json'

        Test-PluginInstalled -Root $root -Id "xgpad" | Should -BeFalse
    }
}

Describe "Executable wrappers" {
    BeforeEach {
        Mock Invoke-ExecutableIfExist { 0 }
    }

    It "passes batch script details to the common runner" {
        $result = Invoke-ScriptIfExist `
            -ScriptPath "setup.bat" `
            -Arguments "install" `
            -Description "Installing" `
            -Emoji "*"

        $result | Should -Be 0
        Should -Invoke -CommandName Invoke-ExecutableIfExist -Times 1 -Exactly -Scope It -ParameterFilter {
            $ExecutablePath -eq "setup.bat" -and
                $Arguments -eq "install" -and
                $Description -eq "Installing" -and
                $Emoji -eq "*" -and
                $ExecutableName -eq "Script" -and
                $MissingTarget -eq "script" -and
                $FailureTarget -eq "setup.bat"
        }
    }

    It "passes the packaged Sunshine path to the common runner" {
        $script:RootDir = $TestDrive

        $result = Invoke-SunshineIfExist `
            -Arguments "--restore-nvprefs-undo" `
            -Description "Restoring" `
            -Emoji "*"

        $result | Should -Be 0
        Should -Invoke -CommandName Invoke-ExecutableIfExist -Times 1 -Exactly -Scope It -ParameterFilter {
            $ExecutablePath -eq (Join-Path $TestDrive "sunshine.exe") -and
                $Arguments -eq "--restore-nvprefs-undo" -and
                $Description -eq "Restoring" -and
                $Emoji -eq "*" -and
                $ExecutableName -eq "Sunshine" -and
                $MissingTarget -eq "executable" -and
                -not $FailureTarget
        }
    }
}

Describe "Invoke-PluginUninstall" {
    BeforeEach {
        Mock Invoke-SunshineIfExist { 3 }
    }

    It "has Sunshine uninstall the plugins removed with it" {
        $result = Invoke-PluginUninstall

        $result | Should -Be 3
        Should -Invoke -CommandName Invoke-SunshineIfExist -Times 1 -Exactly -Scope It -ParameterFilter {
            $Arguments -eq "--uninstall-plugins"
        }
    }

    It "leaves the plugins installed when upgrading" {
        $result = Invoke-PluginUninstall -Upgrade

        $result | Should -Be 0
        Should -Invoke -CommandName Invoke-SunshineIfExist -Times 0 -Exactly -Scope It
    }
}

Describe "Set-SunshineConfigOption" {
    It "creates the configuration file with the option" {
        Set-SunshineConfigOption -Root $TestDrive -Name "webui_trust_ca" -Value "disabled"

        Get-Content -LiteralPath (Join-Path $TestDrive "config\sunshine.conf") | Should -Be "webui_trust_ca = disabled"
    }

    It "replaces the option, keeps other lines and removes later copies" {
        $configPath = Join-Path $TestDrive "config\sunshine.conf"
        New-Item -ItemType Directory -Path (Split-Path $configPath) -Force | Out-Null
        Set-Content -LiteralPath $configPath -Value @(
            "# comment",
            "  webui_trust_ca = enabled",
            "webui_trust_ca_extra = 1",
            "webui_trust_ca=enabled"
        )

        Set-SunshineConfigOption -Root $TestDrive -Name "webui_trust_ca" -Value "disabled"

        Get-Content -LiteralPath $configPath | Should -Be @(
            "# comment",
            "webui_trust_ca = disabled",
            "webui_trust_ca_extra = 1"
        )
    }

    It "writes UTF-8 without a byte order mark" {
        $configPath = Join-Path $TestDrive "config\sunshine.conf"
        New-Item -ItemType Directory -Path (Split-Path $configPath) -Force | Out-Null
        [System.IO.File]::WriteAllText($configPath, "name = Caf$([char]0xE9)`r`n", [System.Text.UTF8Encoding]::new($false))

        Set-SunshineConfigOption -Root $TestDrive -Name "webui_trust_ca" -Value "disabled"

        $bytes = [System.IO.File]::ReadAllBytes($configPath)
        $bytes[0] | Should -Be ([byte][char]"n")
        [System.IO.File]::ReadAllLines($configPath) | Should -Be @("name = Caf$([char]0xE9)", "webui_trust_ca = disabled")
    }
}

Describe "Remove-WebUiTrust" {
    BeforeAll {
        $storeName = "SunshineSetupTest"

        function New-TestCertificate {
            param(
                [string]$FriendlyName
            )

            $key = [System.Security.Cryptography.ECDsa]::Create()
            $request = [System.Security.Cryptography.X509Certificates.CertificateRequest]::new(
                "CN=Sunshine Setup Test",
                $key,
                [System.Security.Cryptography.HashAlgorithmName]::SHA256)
            $selfSigned = $request.CreateSelfSigned([DateTimeOffset]::Now, [DateTimeOffset]::Now.AddDays(1))
            $certificate = [System.Security.Cryptography.X509Certificates.X509Certificate2]::new(
                $selfSigned.Export([System.Security.Cryptography.X509Certificates.X509ContentType]::Cert))
            $certificate.FriendlyName = $FriendlyName
            return $certificate
        }

        function Get-TestStoreFriendlyName {
            $store = [System.Security.Cryptography.X509Certificates.X509Store]::new($storeName, "CurrentUser")
            try {
                $store.Open([System.Security.Cryptography.X509Certificates.OpenFlags]::ReadOnly)
                return @($store.Certificates | ForEach-Object { $_.FriendlyName })
            } finally {
                $store.Close()
            }
        }
    }

    AfterEach {
        Remove-Item -LiteralPath "HKCU:\Software\Microsoft\SystemCertificates\$storeName" -Recurse -Force -ErrorAction SilentlyContinue
    }

    It "removes only the certificates Sunshine added" {
        $store = [System.Security.Cryptography.X509Certificates.X509Store]::new($storeName, "CurrentUser")
        $store.Open([System.Security.Cryptography.X509Certificates.OpenFlags]::ReadWrite)
        $store.Add((New-TestCertificate -FriendlyName $WebUiTrustMarker))
        $store.Add((New-TestCertificate -FriendlyName "Added by the user"))
        $store.Close()

        Remove-WebUiTrust -StoreName $storeName -StoreLocation "CurrentUser" | Should -Be 1

        Get-TestStoreFriendlyName | Should -Be @("Added by the user")
    }

    It "removes nothing from a store without Sunshine's certificate" {
        Remove-WebUiTrust -StoreName $storeName -StoreLocation "CurrentUser" | Should -Be 0
    }
}
