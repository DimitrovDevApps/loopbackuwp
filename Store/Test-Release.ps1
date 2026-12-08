param([string]$PackageDirectory = (Join-Path $PSScriptRoot '..\artifacts\Store\Development\1.0.0.0'))
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
Add-Type -AssemblyName System.IO.Compression.FileSystem
Add-Type -AssemblyName System.Drawing
function Assert-Release([bool]$Condition, [string]$Message) { if (!$Condition) { throw $Message } }
$receipt = Get-Content -Raw (Join-Path $PackageDirectory 'release-receipt.json') | ConvertFrom-Json
$expectedLanguages = @('en-US','it-IT','zh-CN','hi-IN','pt-BR','el-GR','bg-BG','ko-KR','nl-NL','ar-SA','tr-TR','es-ES','ru-RU','de-DE','fr-FR','ja-JP','pt-PT')
foreach ($architecture in $receipt.Architectures) {
    $packagePath = Join-Path $PackageDirectory "$($receipt.Identity.Name)_$($receipt.Identity.Version)_$($architecture.ToLowerInvariant()).msix"
    $package = [IO.Compression.ZipFile]::OpenRead($packagePath)
    try {
        $entry = $package.GetEntry('AppxManifest.xml')
        Assert-Release ($null -ne $entry) 'Missing AppxManifest.xml in MSIX.'
        $reader = [IO.StreamReader]::new($entry.Open())
        try { [xml]$manifest = $reader.ReadToEnd() } finally { $reader.Dispose() }
        Assert-Release ($manifest.Package.Identity.Name -eq $receipt.Identity.Name) 'Package identity mismatch.'
        Assert-Release ($manifest.Package.Identity.Publisher -eq $receipt.Identity.Publisher) 'Package publisher mismatch.'
        Assert-Release ($manifest.Package.Identity.Version -eq $receipt.Identity.Version) 'Package version mismatch.'
        Assert-Release ($manifest.Package.Identity.ProcessorArchitecture -eq $architecture.ToLowerInvariant()) 'Package architecture mismatch.'
        $languages = @($manifest.Package.Resources.Resource.Language)
        Assert-Release (@(Compare-Object $expectedLanguages $languages).Count -eq 0) 'Package does not declare exactly the 17 supported languages.'
        $capabilities = @($manifest.Package.Capabilities.Capability.Name)
        Assert-Release ($capabilities -contains 'runFullTrust' -and $capabilities -contains 'allowElevation') 'Protected loopback writes require declared full trust and elevation.'
        Assert-Release ($null -ne $package.GetEntry('App/LoopbackManager.exe')) 'Missing application executable.'
        Assert-Release ($null -ne $package.GetEntry('App/Assets/App.ico')) 'Missing native application icon.'
        Assert-Release ($null -ne $package.GetEntry('App/Notices/WindowsAppSDK-LICENSE.txt')) 'Missing runtime license.'
        Assert-Release ($null -ne $package.GetEntry('resources.pri')) 'Missing indexed Store resources.'
        Assert-Release ($null -ne $package.GetEntry('AppService/LoopbackAppService.dll')) 'Missing native App Service provider.'
        Assert-Release ($manifest.SelectNodes("//*[local-name()='AppService' and @Name='LoopbackManager.Exemptions']").Count -eq 1) 'Missing App Service endpoint.'
        Assert-Release ($manifest.SelectNodes("//*[local-name()='ActivatableClass' and @ActivatableClassId='LoopbackManager.AppService.Provider']").Count -eq 1) 'Missing App Service activation class.'
        foreach ($server in $manifest.Package.Extensions.Extension.InProcessServer) {
            $path = ([string]$server.Path).Replace('\','/')
            Assert-Release (@($package.Entries | Where-Object { $_.FullName -ieq $path }).Count -eq 1) "Activation factory DLL missing: $path"
            Assert-Release (@($server.ActivatableClass).Count -gt 0) "Empty activation registration: $path"
        }
        foreach ($asset in @(@('Assets/StoreLogo.png',50,50),@('Assets/Square44x44Logo.png',44,44),@('Assets/Square150x150Logo.png',150,150),@('Assets/Wide310x150Logo.png',310,150),@('Assets/Square310x310Logo.png',310,310))) {
            $stream = $package.GetEntry($asset[0]).Open()
            try {
                $image = [Drawing.Image]::FromStream($stream)
                try { Assert-Release ($image.Width -eq $asset[1] -and $image.Height -eq $asset[2]) "Incorrect Store asset dimensions: $($asset[0])" }
                finally { $image.Dispose() }
            } finally { $stream.Dispose() }
        }
        Assert-Release (@($package.Entries | Where-Object { $_.FullName -match '(^|/)(locale-.*\.png|.*-smoke\.txt)$' -or $_.FullName -match '\.(pdb|ilk|lib|exp)$' }).Count -eq 0) 'Package contains debug/test output.'
    } finally { $package.Dispose() }
    $exe = Join-Path $receipt.LayoutRoot "$architecture\Binaries\LoopbackManager.exe"
    Assert-Release ((Get-Item $exe).VersionInfo.FileVersion -eq $receipt.Identity.Version) 'PE version does not match package version.'
    Write-Host "PASS: $architecture MSIX identity, version, languages, capabilities, activation DLLs, logos, notices and runtime payload"
}
$bundle = [IO.Compression.ZipFile]::OpenRead($receipt.Bundle)
try {
    $entry = $bundle.GetEntry('AppxMetadata/AppxBundleManifest.xml')
    Assert-Release ($null -ne $entry) 'Missing bundle manifest.'
    $reader = [IO.StreamReader]::new($entry.Open())
    try { [xml]$manifest = $reader.ReadToEnd() } finally { $reader.Dispose() }
    Assert-Release ($manifest.Bundle.Identity.Name -eq $receipt.Identity.Name) 'Bundle identity mismatch.'
    $applicationPackages = @($manifest.Bundle.Packages.Package | Where-Object Type -eq 'application')
    Assert-Release ($applicationPackages.Count -eq $receipt.Architectures.Count) 'Bundle architecture count mismatch.'
} finally { $bundle.Dispose() }
Write-Host 'PASS: multi-architecture MSIX bundle. These checks do not replace Windows App Certification Kit or Microsoft capability approval.'
