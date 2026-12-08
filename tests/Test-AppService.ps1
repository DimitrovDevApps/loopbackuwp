param(
    [ValidateSet('ARM64','x64')][string]$Platform = $(if ([Runtime.InteropServices.RuntimeInformation]::OSArchitecture -eq 'Arm64') { 'ARM64' } else { 'x64' }),
    [ValidateSet('offline','contract','verify','add')][string]$Mode = 'contract',
    [string]$ProviderPackageFamilyName = 'LoopbackManager.Development_jj71tpba9m2cm',
    [Alias('TargetPackageName')][string]$TargetPackageFamilyName = '',
    [switch]$Uwp
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$msbuild = & $vswhere -latest -products '*' -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
if (!$msbuild) { throw 'Visual Studio build tools are required.' }
if ([Runtime.InteropServices.RuntimeInformation]::OSArchitecture -eq 'Arm64') {
    $nativeBuild = Join-Path (Split-Path $msbuild -Parent) 'arm64\MSBuild.exe'
    if (Test-Path $nativeBuild) { $msbuild = $nativeBuild }
}
$clientName = if ($Uwp) { 'UwpAppServiceClient' } else { 'AppServiceClient' }
$packageName = if ($Uwp) { 'LoopbackManager.UwpApiTestClient' } else { 'LoopbackManager.ApiTestClient' }
foreach ($project in @($clientName,'ActivatePackage')) {
    & $msbuild (Join-Path $PSScriptRoot "$project.vcxproj") /p:Configuration=Release "/p:Platform=$Platform" /v:minimal /nologo
    if ($LASTEXITCODE) { throw "$project build failed." }
}
$layout = Join-Path $root $(if ($Uwp) { 'artifacts\tests\UwpApiClient' } else { 'artifacts\tests\ApiClient' })
New-Item -ItemType Directory -Force (Join-Path $layout 'Assets') | Out-Null
Copy-Item -LiteralPath (Join-Path $root "artifacts\tests\$Platform\$clientName.exe") -Destination (Join-Path $layout "$clientName.exe")
[xml]$manifest = Get-Content -LiteralPath (Join-Path $PSScriptRoot "$clientName.appxmanifest") -Raw
$manifest.Package.Identity.ProcessorArchitecture = $Platform.ToLowerInvariant()
$manifest.Save((Join-Path $layout 'AppxManifest.xml'))
foreach ($asset in @('StoreLogo.png','Square150x150Logo.png','Square44x44Logo.png')) {
    Copy-Item -LiteralPath (Join-Path $root "Store\Assets\$asset") -Destination (Join-Path $layout "Assets\$asset")
}
$existingClient = Get-AppxPackage -Name $packageName
if (!$existingClient -or $existingClient.InstallLocation -ine $layout) {
    Add-AppxPackage -Register (Join-Path $layout 'AppxManifest.xml') -ForceApplicationShutdown -ForceUpdateFromAnyVersion
}
$client = Get-AppxPackage -Name $packageName
if (!$client) { throw 'Test client registration failed.' }
$arguments = "$ProviderPackageFamilyName $Mode"
if ($TargetPackageFamilyName) { $arguments += " $TargetPackageFamilyName" }
if ($Mode -eq 'add') { Write-Host 'The manager must already be open. Approve the named target in its dialog; this adds BOTH directions.' }
$started = Get-Date
$activation = & (Join-Path $root "artifacts\tests\$Platform\ActivatePackage.exe") "$($client.PackageFamilyName)!App" $arguments
Write-Host $activation
if ($LASTEXITCODE -or $activation -notmatch 'PID=(\d+)') { throw 'Client activation failed.' }
$clientProcess = Get-Process -Id ([int]$Matches[1]) -ErrorAction SilentlyContinue
if ($clientProcess) { $clientProcess | Wait-Process -Timeout $(if ($Mode -eq 'add') { 310 } else { 60 }) }
$report = Join-Path $env:LOCALAPPDATA "Packages\$($client.PackageFamilyName)\LocalState\appservice-client.txt"
if (!(Test-Path -LiteralPath $report) -or (Get-Item -LiteralPath $report).LastWriteTime -lt $started) { throw 'No fresh client report.' }
$text = Get-Content -LiteralPath $report -Raw
Write-Host $text
Copy-Item -LiteralPath $report -Destination (Join-Path $root "artifacts\appservice-$(if ($Uwp) { 'uwp-' })$Mode-test.txt")
if ($text -match 'FAIL:' -or $text -notmatch 'PASS: completed') { throw 'App Service integration test failed.' }
