param(
    [ValidateSet('x64','ARM64')][string]$Platform = 'x64',
    [switch]$Integration,
    [switch]$ValidationOnly,
    [switch]$Inventory,
    [switch]$EnableEnergy,
    [switch]$LocalizationOnly,
    [string]$UiPath = ''
)
$ErrorActionPreference = 'Stop'
if (($EnableEnergy -or $UiPath) -and !$Integration) { throw '-EnableEnergy and -UiPath require -Integration in an administrator PowerShell.' }
if ((@($Integration, $ValidationOnly, $Inventory) | Where-Object { $_ }).Count -gt 1) { throw 'Choose only one of -Integration, -Inventory, or -ValidationOnly.' }
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$msbuild = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
if (!$msbuild) { throw 'Visual Studio C++ build tools are required.' }
& $msbuild (Join-Path $PSScriptRoot 'tests\LocalizationTests.vcxproj') /m /v:minimal /p:Configuration=Release /p:Platform=$Platform
if ($LASTEXITCODE) { throw 'Localization test build failed.' }
& (Join-Path $PSScriptRoot "artifacts\tests\$Platform\LocalizationTests.exe")
if ($LASTEXITCODE) { throw 'Localization tests failed.' }
if ($LocalizationOnly) { return }
& $msbuild (Join-Path $PSScriptRoot 'tests\ServiceTests.vcxproj') /m /v:minimal /p:Configuration=Release /p:Platform=$Platform
if ($LASTEXITCODE) { throw 'Test build failed.' }
$testExe = Join-Path $PSScriptRoot "artifacts\tests\$Platform\ServiceTests.exe"
$testArguments = @()
if ($Integration) { $testArguments += '--integration' }
elseif ($ValidationOnly) { $testArguments += '--validation-only' }
elseif ($Inventory) { $testArguments += '--inventory' }
if ($EnableEnergy) { $testArguments += '--energy' }
if ($UiPath) { $testArguments += @('--ui', (Resolve-Path -LiteralPath $UiPath).Path) }
& $testExe @testArguments
if ($LASTEXITCODE) { throw 'Tests failed.' }
