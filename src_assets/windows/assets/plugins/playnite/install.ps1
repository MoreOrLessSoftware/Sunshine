# Adds the Sunshine Launch extension to Playnite. A copy already in the plugin's data folder is used if it's the right one.

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
. (Join-Path $PSScriptRoot 'common.ps1')

$version = '0.1'
$sha256 = 'C7BE5553FF699434768E2D562EA7F5612AD718D20024B57B34C6EC98B20653B9'
$url = "https://github.com/MoreOrLessSoftware/sunshine-playnite/releases/download/v$version/SunshineLaunch.pext"
# Expand-Archive only takes names ending .zip
$package = Join-Path $env:SUNSHINE_PLUGIN_DATA_DIR "SunshineLaunch-$version.zip"

$folder = Get-PlayniteFolder
$target = Join-Path (Get-PlayniteDataFolder $folder) "Extensions\$extensionId"
Write-Output "Found Playnite in $folder"

if (-not (Test-Path -LiteralPath $package) -or (Get-FileHash -LiteralPath $package -Algorithm SHA256).Hash -ne $sha256) {
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    $attempts = 3
    for ($attempt = 1; $attempt -le $attempts; $attempt++) {
        try {
            Write-Output "Downloading $url"
            Invoke-WebRequest -Uri $url -OutFile $package -UseBasicParsing
            break
        } catch {
            if ($attempt -eq $attempts) {
                throw
            }
            Write-Output "Download failed, trying again: $_"
            Start-Sleep -Seconds 3
        }
    }
    $actual = (Get-FileHash -LiteralPath $package -Algorithm SHA256).Hash
    if ($actual -ne $sha256) {
        Remove-Item -LiteralPath $package -Force
        throw "Checksum mismatch for the extension: expected $sha256, got $actual"
    }
}

# It only loads extensions when it starts, and holds the files of one it has loaded
Stop-Playnite
New-Item -ItemType Directory -Force -Path $target | Out-Null
Expand-Archive -LiteralPath $package -DestinationPath $target -Force
Set-Content -LiteralPath (Join-Path $env:SUNSHINE_PLUGIN_DATA_DIR 'extension-folder.txt') -Value $target -Encoding UTF8
Write-Output "Installed the extension in $target"
