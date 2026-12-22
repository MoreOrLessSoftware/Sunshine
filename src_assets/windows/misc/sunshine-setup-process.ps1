# Write redirected process output through the setup script's logger.
function Write-RedirectedProcessOutput {
    <#
    .SYNOPSIS
    Writes non-empty lines from a redirected process stream to the setup log.

    .PARAMETER FilePath
    The file containing redirected process output.

    .PARAMETER Level
    The log level used for each output line.

    .PARAMETER Color
    An optional console color used for each output line.
    #>
    param(
        [string]$FilePath,
        [ValidateSet(
                "Information",
                "Warning"
        )]
        [string]$Level,
        [string]$Color = $null
    )

    if (-not (Test-Path $FilePath)) {
        return
    }

    $content = Get-Content $FilePath -Raw -ErrorAction SilentlyContinue
    if (-not $content) {
        return
    }

    $logParameters = @{
        Level = $Level
    }
    if ($Color) {
        $logParameters.Color = $Color
    }

    $content -split "`r?`n" | ForEach-Object {
        if ($_.Trim()) {
            Write-LogMessage -Message "  $_" @logParameters
        }
    }
}

# Start a process with standard output and standard error redirected to files.
function Invoke-RedirectedProcess {
    <#
    .SYNOPSIS
    Starts a process and waits for it while redirecting both output streams.

    .PARAMETER ExecutablePath
    The executable or script to run.

    .PARAMETER Arguments
    Optional arguments passed to the executable.

    .PARAMETER StandardOutputPath
    The file that receives standard output.

    .PARAMETER StandardErrorPath
    The file that receives standard error.
    #>
    param(
        [string]$ExecutablePath,
        [string]$Arguments = "",
        [string]$StandardOutputPath,
        [string]$StandardErrorPath
    )

    $startProcessParameters = @{
        FilePath = $ExecutablePath
        Wait = $true
        PassThru = $true
        NoNewWindow = $true
        RedirectStandardOutput = $StandardOutputPath
        RedirectStandardError = $StandardErrorPath
    }
    if ($Arguments) {
        $startProcessParameters.ArgumentList = $Arguments
    }

    return Start-Process @startProcessParameters
}

# Execute an executable if it exists and route its output through the setup logger.
function Invoke-ExecutableIfExist {
    <#
    .SYNOPSIS
    Runs an executable when present and reports its output and exit status.

    .PARAMETER ExecutablePath
    The executable or script to run.

    .PARAMETER Arguments
    Optional arguments passed to the executable.

    .PARAMETER Description
    An optional description logged before execution.

    .PARAMETER Emoji
    The icon prefixed to the execution description.

    .PARAMETER ExecutableName
    The friendly executable type used in failure messages.

    .PARAMETER MissingTarget
    The target name used when the executable does not exist.

    .PARAMETER FailureTarget
    An optional path appended to a non-zero exit message.
    #>
    param(
        [string]$ExecutablePath,
        [string]$Arguments = "",
        [string]$Description = "",
        [string]$Emoji = "🔧",
        [string]$ExecutableName,
        [string]$MissingTarget,
        [string]$FailureTarget = ""
    )

    if ($Description) {
        Write-LogMessage -Message "$Emoji $Description" -Level "Step"
    }

    if (-not (Test-Path $ExecutablePath)) {
        Write-LogMessage `
            -Message "  ⓘ Skipped ($MissingTarget not found)" `
            -Level "Information" `
            -Color "DarkGray"
        return 0
    }

    Write-LogMessage -Message "Executing: $ExecutablePath $Arguments" -Level "Information"

    $stdoutFile = [System.IO.Path]::GetTempFileName()
    $stderrFile = [System.IO.Path]::GetTempFileName()

    try {
        $process = Invoke-RedirectedProcess `
            -ExecutablePath $ExecutablePath `
            -Arguments $Arguments `
            -StandardOutputPath $stdoutFile `
            -StandardErrorPath $stderrFile

        Write-RedirectedProcessOutput `
            -FilePath $stdoutFile `
            -Level "Information" `
            -Color "DarkGray"
        Write-RedirectedProcessOutput -FilePath $stderrFile -Level "Warning"

        if ($process.ExitCode -ne 0) {
            $failureMessage = "  ⚠ $ExecutableName exited with code $($process.ExitCode)"
            if ($FailureTarget) {
                $failureMessage += ": $FailureTarget"
            }
            Write-LogMessage -Message $failureMessage -Level "Warning"
            return $process.ExitCode
        }

        Write-LogMessage -Message "  ✓ Done" -Level "Success"
        return 0
    } finally {
        Remove-Item `
            -LiteralPath $stdoutFile, $stderrFile `
            -Force `
            -ErrorAction SilentlyContinue
    }
}

# Execute a batch script if it exists.
function Invoke-ScriptIfExist {
    <#
    .SYNOPSIS
    Runs an installer batch script when it exists.

    .PARAMETER ScriptPath
    The batch script to run.

    .PARAMETER Arguments
    Optional arguments passed to the script.

    .PARAMETER Description
    An optional description logged before execution.

    .PARAMETER Emoji
    The icon prefixed to the execution description.
    #>
    param(
        [string]$ScriptPath,
        [string]$Arguments = "",
        [string]$Description = "",
        [string]$Emoji = "🔧"
    )

    return Invoke-ExecutableIfExist `
        -ExecutablePath $ScriptPath `
        -Arguments $Arguments `
        -Description $Description `
        -Emoji $Emoji `
        -ExecutableName "Script" `
        -MissingTarget "script" `
        -FailureTarget $ScriptPath
}

# Check whether a plugin is installed, from the plugin state Sunshine keeps.
function Test-PluginInstalled {
    <#
    .SYNOPSIS
    Returns whether Sunshine's plugin state records a plugin as installed.

    .DESCRIPTION
    Reads config\plugins.json under the install folder. Upgrading Sunshine runs the old version's uninstall, which
    removes drivers that plugins installed, while the plugin state stays; this tells the install which to put back.

    .PARAMETER Root
    The Sunshine install folder.

    .PARAMETER Id
    The plugin id, such as xgpad.

    .OUTPUTS
    $true when the plugin is recorded as installed; $false when it isn't, or the state is missing or unreadable.
    #>
    param(
        [string]$Root,
        [string]$Id
    )

    $statePath = Join-Path $Root "config\plugins.json"
    if (-not (Test-Path -LiteralPath $statePath)) {
        return $false
    }
    try {
        $state = Get-Content -LiteralPath $statePath -Raw | ConvertFrom-Json
    } catch {
        return $false
    }
    $plugin = $state.plugins.$Id
    return [bool]($plugin -and $plugin.installed -eq $true)
}

# Uninstall the plugins that are removed with Sunshine, unless upgrading.
function Invoke-PluginUninstall {
    <#
    .SYNOPSIS
    Uninstalls the plugins that ask to be uninstalled with Sunshine, such as those that installed a driver.

    .DESCRIPTION
    Runs sunshine.exe --uninstall-plugins, which runs those plugins' uninstall scripts with their saved options and
    records them as uninstalled. Skipped when upgrading, since the new version keeps using the plugins.

    .PARAMETER Upgrade
    Set when the installer is removing this version to install another.

    .OUTPUTS
    The exit code of sunshine.exe, or 0 when skipped.
    #>
    param(
        [switch]$Upgrade
    )

    if ($Upgrade) {
        Write-LogMessage -Message "🧩 Upgrading, so plugins stay installed" -Level "Information"
        return 0
    }
    return Invoke-SunshineIfExist `
        -Arguments "--uninstall-plugins" `
        -Description "Uninstalling plugins that are removed with Sunshine, such as drivers" `
        -Emoji "🧩"
}

# Friendly name of the web UI's certificate authority that Sunshine adds to the computer's trusted roots.
$WebUiTrustMarker = "Sunshine Web UI CA (added by Sunshine)"

# Set an option in Sunshine's configuration file.
function Set-SunshineConfigOption {
    <#
    .SYNOPSIS
    Sets one option in config\sunshine.conf under the install folder, leaving the other lines as they are.

    .DESCRIPTION
    Replaces the first line that sets the option and removes any later ones, or adds the option at the end. Creates
    the file when it doesn't exist.

    .PARAMETER Root
    The Sunshine install folder.

    .PARAMETER Name
    The option name, such as webui_trust_ca.

    .PARAMETER Value
    The new value.
    #>
    param(
        [string]$Root,
        [string]$Name,
        [string]$Value
    )

    $configDir = Join-Path $Root "config"
    $configPath = Join-Path $configDir "sunshine.conf"
    if (-not (Test-Path -LiteralPath $configDir)) {
        New-Item -ItemType Directory -Path $configDir -Force | Out-Null
    }
    $lines = @()
    if (Test-Path -LiteralPath $configPath) {
        $lines = [System.IO.File]::ReadAllLines($configPath)
    }

    $pattern = "^\s*" + [regex]::Escape($Name) + "\s*="
    $result = [System.Collections.Generic.List[string]]::new()
    $set = $false
    foreach ($line in $lines) {
        if ($line -notmatch $pattern) {
            $result.Add($line)
        } elseif (-not $set) {
            $result.Add("$Name = $Value")
            $set = $true
        }
    }
    if (-not $set) {
        $result.Add("$Name = $Value")
    }
    # UTF-8 without a byte order mark, which Sunshine would read as part of the first option
    [System.IO.File]::WriteAllLines($configPath, $result, [System.Text.UTF8Encoding]::new($false))
}

# Remove the web UI's certificate authority that Sunshine added to the computer's trusted roots.
function Remove-WebUiTrust {
    <#
    .SYNOPSIS
    Removes the certificate authorities Sunshine added to a certificate store for its web UI.

    .DESCRIPTION
    Removes only certificates marked with Sunshine's friendly name, so an authority the user installed themselves
    stays.

    .PARAMETER StoreName
    The store, Root by default.

    .PARAMETER StoreLocation
    LocalMachine by default.

    .OUTPUTS
    The number of certificates removed.
    #>
    param(
        [string]$StoreName = "Root",
        [string]$StoreLocation = "LocalMachine"
    )

    $store = [System.Security.Cryptography.X509Certificates.X509Store]::new($StoreName, $StoreLocation)
    try {
        $store.Open([System.Security.Cryptography.X509Certificates.OpenFlags]::ReadWrite)
        $marked = @($store.Certificates | Where-Object { $_.FriendlyName -eq $WebUiTrustMarker })
        foreach ($certificate in $marked) {
            $store.Remove($certificate)
        }
        return $marked.Count
    } finally {
        $store.Close()
    }
}

# Execute sunshine.exe with arguments if it exists.
function Invoke-SunshineIfExist {
    <#
    .SYNOPSIS
    Runs the packaged Sunshine executable when it exists.

    .PARAMETER Arguments
    Arguments passed to Sunshine.

    .PARAMETER Description
    An optional description logged before execution.

    .PARAMETER Emoji
    The icon prefixed to the execution description.
    #>
    param(
        [string]$Arguments,
        [string]$Description = "",
        [string]$Emoji = "🔧"
    )

    $SunshinePath = Join-Path $RootDir "sunshine.exe"
    return Invoke-ExecutableIfExist `
        -ExecutablePath $SunshinePath `
        -Arguments $Arguments `
        -Description $Description `
        -Emoji $Emoji `
        -ExecutableName "Sunshine" `
        -MissingTarget "executable"
}
