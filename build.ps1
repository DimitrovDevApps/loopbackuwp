param(
    [ValidateSet('Debug','Release')][string]$Configuration = 'Release',
    [ValidateSet('x64','ARM64')][string]$Platform = 'x64'
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = $PSScriptRoot
$packages = Join-Path $root 'packages'
New-Item -ItemType Directory -Force $packages | Out-Null
$nuget = Join-Path $packages 'nuget.exe'
if (!(Test-Path $nuget)) {
    Invoke-WebRequest 'https://dist.nuget.org/win-x86-commandline/v6.14.0/nuget.exe' -OutFile $nuget
}
& $nuget restore (Join-Path $root 'LoopbackManager\packages.config') -PackagesDirectory $packages -Source 'https://api.nuget.org/v3/index.json' -NonInteractive
if ($LASTEXITCODE) { throw "NuGet restore failed ($LASTEXITCODE)." }
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$msbuild = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
if (!$msbuild) { throw 'Install Visual Studio C++ desktop tools and a Windows 10/11 SDK.' }
& $msbuild (Join-Path $root 'LoopbackManager\LoopbackManager.vcxproj') /m /v:minimal /p:Configuration=$Configuration /p:Platform=$Platform
if ($LASTEXITCODE) { throw "Build failed ($LASTEXITCODE)." }
Write-Host "Application: $root\artifacts\$Platform\$Configuration\LoopbackManager.exe"
