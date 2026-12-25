# Tests the extension and packs it as dist\SunshineLaunch.pext, a zip Playnite can install.
$ErrorActionPreference = 'Stop'
dotnet test "$PSScriptRoot\tests\Tests.csproj" -c Release --nologo -- RunConfiguration.TargetPlatform=x86
if ($LASTEXITCODE) { throw 'The tests failed' }
$dist = New-Item -ItemType Directory -Force "$PSScriptRoot\dist"
$out = "$PSScriptRoot\src\bin\Release\net462"
$zip = "$dist\SunshineLaunch.zip"
Compress-Archive -LiteralPath "$out\SunshineLaunch.dll", "$out\extension.yaml" -DestinationPath $zip -Force
Move-Item $zip "$dist\SunshineLaunch.pext" -Force
Get-FileHash "$dist\SunshineLaunch.pext" -Algorithm SHA256 | Format-List Hash, Path
