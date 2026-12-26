# Tests the extension and packs it as SunshineLaunch.pext, a zip Playnite can install, in the Playnite plugin's folder.
# Raise the version in src\extension.yaml and src\SunshineLaunch.csproj, and the plugin's, whenever it changes.
$ErrorActionPreference = 'Stop'
dotnet test "$PSScriptRoot\tests\Tests.csproj" -c Release --nologo -- RunConfiguration.TargetPlatform=x86
if ($LASTEXITCODE) { throw 'The tests failed' }
$plugin = Resolve-Path "$PSScriptRoot\..\..\src_assets\windows\assets\plugins\playnite"
$out = "$PSScriptRoot\src\bin\Release\net462"
$zip = "$out\SunshineLaunch.zip"
Compress-Archive -LiteralPath "$out\SunshineLaunch.dll", "$out\extension.yaml" -DestinationPath $zip -Force
Move-Item $zip "$plugin\SunshineLaunch.pext" -Force
Write-Output "Packed $plugin\SunshineLaunch.pext"
