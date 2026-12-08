param(
    [string]$IdentityPath = (Join-Path $PSScriptRoot 'Store\StoreIdentity.json'),
    [ValidateSet('x64','ARM64')][string[]]$Architectures = @('x64','ARM64'),
    [switch]$Development
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = $PSScriptRoot
if ($Development) {
    $identity = [pscustomobject]@{ Name='LoopbackManager.Development'; Publisher='CN=LoopbackManager.Development'; PublisherDisplayName='AppContainer Loopback Tool Development'; DisplayName='AppContainer Loopback Tool'; Version='1.0.0.0' }
} else {
    if (!(Test-Path -LiteralPath $IdentityPath)) { throw 'Copy Store\StoreIdentity.example.json to Store\StoreIdentity.json and enter the identity from Partner Center. Use -Development only for local packaging tests.' }
    $identity = Get-Content -Raw -LiteralPath $IdentityPath | ConvertFrom-Json
    foreach ($field in @('Name','Publisher','PublisherDisplayName','DisplayName','Version')) {
        if (!$identity.$field -or $identity.$field -match 'REPLACE_') { throw "Store identity field $field is missing or still a placeholder." }
    }
    if ($identity.Name -eq 'LoopbackManager.Development' -or $identity.Publisher -eq 'CN=LoopbackManager.Development') { throw 'The development identity cannot be used for Store submission.' }
}
if ($identity.Name -notmatch '^[A-Za-z0-9.-]{3,50}$' -or $identity.Publisher -notmatch '^CN=') { throw 'Invalid package identity. Copy Name and Publisher exactly from Partner Center.' }
$version = [version]$identity.Version
if ($version.Revision -ne 0 -or $version.Major -lt 1 -or @(@($version.Major,$version.Minor,$version.Build) | Where-Object { $_ -gt 65535 -or $_ -lt 0 }).Count -ne 0) {
    throw 'Store package version must be four components, start at 1 or higher, each at most 65535, and end in .0.'
}
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$msbuild = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
if (!$msbuild) { throw 'Visual Studio C++ build tools are required.' }
if ([Runtime.InteropServices.RuntimeInformation]::OSArchitecture -eq 'Arm64') {
    $nativeBuild = Join-Path (Split-Path $msbuild -Parent) 'arm64\MSBuild.exe'
    if (Test-Path $nativeBuild) { $msbuild = $nativeBuild }
}
$sdkBin = Get-ChildItem (Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\bin') -Directory |
    Where-Object { $_.Name -match '^10\.0\.\d+\.0$' } | Sort-Object { [version]$_.Name } -Descending |
    Where-Object { Test-Path (Join-Path $_.FullName 'x64\makeappx.exe') } | Select-Object -First 1 -ExpandProperty FullName
if (!$sdkBin) { throw 'A Windows SDK with MakeAppx and MakePri is required.' }
$toolArch = if ([Runtime.InteropServices.RuntimeInformation]::OSArchitecture -eq 'Arm64') { 'arm64' } else { 'x64' }
$makeappx = Join-Path $sdkBin "$toolArch\makeappx.exe"
$makepri = Join-Path $sdkBin "$toolArch\makepri.exe"
if (!(Test-Path $makepri)) { $makepri = Join-Path $sdkBin 'x64\makepri.exe' }
& (Join-Path $root 'Store\Generate-Assets.ps1')
$packages = Join-Path $root 'packages'
$nuget = Join-Path $packages 'nuget.exe'
if (!(Test-Path $nuget)) { New-Item -ItemType Directory -Force $packages | Out-Null; Invoke-WebRequest 'https://dist.nuget.org/win-x86-commandline/v6.14.0/nuget.exe' -OutFile $nuget }
& $nuget restore (Join-Path $root 'LoopbackManager\packages.config') -PackagesDirectory $packages -Source 'https://api.nuget.org/v3/index.json' -NonInteractive
if ($LASTEXITCODE) { throw 'NuGet restore failed.' }
$flavor = if ($Development) { 'Development' } else { 'Submission' }
$output = Join-Path $root "artifacts\Store\$flavor\$version"
$work = Join-Path $root ('artifacts\Store\work\' + [guid]::NewGuid().ToString('N'))
$bundleInput = Join-Path $work 'Bundle'
New-Item -ItemType Directory -Force $output,$work,$bundleInput | Out-Null
$packagePaths = @()
foreach ($architecture in $Architectures) {
    $appOutput = Join-Path $work "$architecture\Binaries"
    & $msbuild (Join-Path $root 'LoopbackManager\LoopbackManager.vcxproj') /m /v:minimal /p:Configuration=Release "/p:Platform=$architecture" "/p:ApplicationVersion=$version" "/p:OutDir=$appOutput\"
    if ($LASTEXITCODE) { throw "Release build failed: $architecture" }
    & $msbuild (Join-Path $root 'AppService\LoopbackAppService.vcxproj') /m /v:minimal /p:Configuration=Release "/p:Platform=$architecture"
    if ($LASTEXITCODE) { throw "App Service build failed: $architecture" }
    $stage = Join-Path $work "$architecture\Layout"
    $appStage = Join-Path $stage 'App'
    New-Item -ItemType Directory -Force $appStage | Out-Null
    New-Item -ItemType Directory -Force (Join-Path $stage 'AppService') | Out-Null
    Copy-Item -LiteralPath (Join-Path $root "artifacts\AppService\$architecture\Release\LoopbackAppService.dll") -Destination (Join-Path $stage 'AppService\LoopbackAppService.dll')
    Copy-Item -Path (Join-Path $appOutput '*') -Destination $appStage -Recurse -Force
    # Only runtime payload belongs in MSIX; smoke reports and debug artifacts do not.
    Get-ChildItem -LiteralPath $appStage -Recurse -File | Where-Object { $_.Name -match '^(locale-.*\.png|.*-smoke\.txt)$' -or $_.Extension -in @('.pdb','.ilk','.exp','.lib') } | ForEach-Object { Remove-Item -LiteralPath $_.FullName }
    New-Item -ItemType Directory -Force (Join-Path $appStage 'Assets') | Out-Null
    Copy-Item -LiteralPath (Join-Path $root 'Store\Assets\App.ico') -Destination (Join-Path $appStage 'Assets\App.ico') -Force
    $notices = Join-Path $appStage 'Notices'
    New-Item -ItemType Directory -Force $notices | Out-Null
    foreach ($notice in @(
        @('Microsoft.WindowsAppSDK.1.7.260224002\license.txt','WindowsAppSDK-LICENSE.txt'),
        @('Microsoft.WindowsAppSDK.1.7.260224002\NOTICE.txt','WindowsAppSDK-NOTICE.txt'),
        @('Microsoft.Windows.CppWinRT.2.0.250303.1\LICENSE','CppWinRT-LICENSE.txt'),
        @('Microsoft.Web.WebView2.1.0.2903.40\LICENSE.txt','WebView2-LICENSE.txt'),
        @('Microsoft.Web.WebView2.1.0.2903.40\NOTICE.txt','WebView2-NOTICE.txt')
    )) { Copy-Item -LiteralPath (Join-Path $packages $notice[0]) -Destination (Join-Path $notices $notice[1]) -Force }
    $resourceInput = Join-Path $work "$architecture\Resources"
    New-Item -ItemType Directory -Force (Join-Path $resourceInput 'Assets') | Out-Null
    Copy-Item -Path (Join-Path $root 'Store\Assets\*.png') -Destination (Join-Path $resourceInput 'Assets') -Force
    Copy-Item -LiteralPath (Join-Path $resourceInput 'Assets') -Destination $stage -Recurse -Force
    [xml]$manifest = Get-Content -Raw (Join-Path $root 'Store\Package.appxmanifest')
    $manifest.Package.Identity.Name = $identity.Name
    $manifest.Package.Identity.Publisher = $identity.Publisher
    $manifest.Package.Identity.Version = $version.ToString()
    $manifest.Package.Identity.ProcessorArchitecture = $architecture.ToLowerInvariant()
    $manifest.Package.Properties.DisplayName = $identity.DisplayName
    $manifest.Package.Properties.PublisherDisplayName = $identity.PublisherDisplayName
    $visuals = $manifest.Package.Applications.Application.ChildNodes | Where-Object LocalName -eq 'VisualElements'
    $visuals.SetAttribute('DisplayName',$identity.DisplayName)
    # Register the same self-contained WinRT factories already embedded in the EXE's
    # activation context. Packaged activation must also see them in AppxManifest.
    $namespace = $manifest.DocumentElement.NamespaceURI
    $extensions = $manifest.Package.Extensions
    if (!$extensions) { $extensions = $manifest.CreateElement('Extensions',$namespace) }
    $sdkManifests = @(
        'Microsoft.WindowsAppSdk.Foundation.manifest',
        'Microsoft.InteractiveExperiences.manifest',
        'manifests\Microsoft.WindowsAppSdk.WinUI.manifest'
    )
    $classes = @{}
    foreach ($sdkManifest in $sdkManifests) {
        [xml]$registration = Get-Content -Raw (Join-Path $root "packages\Microsoft.WindowsAppSDK.1.7.260224002\manifests\$sdkManifest")
        foreach ($file in $registration.assembly.file) {
            $fileName = $file.GetAttribute('name')
            if ([string]::IsNullOrWhiteSpace($fileName) -or !(Test-Path (Join-Path $appStage $fileName) -PathType Leaf)) { continue }
            if (!$classes.ContainsKey($fileName)) { $classes[$fileName] = @{} }
            foreach ($class in $file.ChildNodes | Where-Object LocalName -eq 'activatableClass') { $classes[$fileName][$class.GetAttribute('name')] = $class.GetAttribute('threadingModel') }
        }
    }
    foreach ($dll in $classes.Keys | Sort-Object) {
        if (!$classes[$dll].Count) { continue }
        $extension = $manifest.CreateElement('Extension',$namespace)
        $extension.SetAttribute('Category','windows.activatableClass.inProcessServer')
        $server = $manifest.CreateElement('InProcessServer',$namespace)
        $dllPath = $manifest.CreateElement('Path',$namespace); $dllPath.InnerText = "App\$dll"; $null = $server.AppendChild($dllPath)
        foreach ($name in $classes[$dll].Keys | Sort-Object) {
            $class = $manifest.CreateElement('ActivatableClass',$namespace)
            $class.SetAttribute('ActivatableClassId',$name); $class.SetAttribute('ThreadingModel',$classes[$dll][$name]); $null = $server.AppendChild($class)
        }
        $null = $extension.AppendChild($server); $null = $extensions.AppendChild($extension)
    }
    if (!$extensions.ParentNode) { $null = $manifest.Package.InsertBefore($extensions,$manifest.Package.Capabilities) }
    $manifest.Save((Join-Path $stage 'AppxManifest.xml'))
    $priConfig = Join-Path $work "$architecture\priconfig.xml"
    & $makepri createconfig /cf $priConfig /dq en-US /o | Out-Null
    if ($LASTEXITCODE) { throw 'MakePri configuration failed.' }
    & $makepri new /pr $resourceInput /cf $priConfig /of (Join-Path $stage 'resources.pri') /in $identity.Name /o | Out-Null
    if ($LASTEXITCODE) { throw 'Store resource indexing failed.' }
    $package = Join-Path $bundleInput "$($identity.Name)_$($version)_$($architecture.ToLowerInvariant()).msix"
    $packLog = Join-Path $output "MakeAppx.$architecture.log"
    & $makeappx pack /d $stage /p $package /h SHA256 /o *> $packLog
    if ($LASTEXITCODE) { Get-Content -LiteralPath $packLog -Tail 25; throw "MSIX packing or schema validation failed: $architecture" }
    $packagePaths += $package
    Copy-Item -LiteralPath $package -Destination $output -Force
    Copy-Item -LiteralPath (Join-Path $stage 'AppxManifest.xml') -Destination (Join-Path $output "AppxManifest.$architecture.xml") -Force
    if ($Development -and $architecture -eq 'ARM64') { Set-Content -LiteralPath (Join-Path $output 'DevelopmentLayout.txt') -Value $stage }
}
$bundle = Join-Path $output "$($identity.Name)_$($version)_$flavor.msixbundle"
& $makeappx bundle /d $bundleInput /p $bundle /bv $version /o | Out-Null
if ($LASTEXITCODE) { throw 'MSIX bundle creation failed.' }
if (!$Development) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $upload = [IO.Path]::ChangeExtension($bundle,'.msixupload')
    if (Test-Path -LiteralPath $upload) { Remove-Item -LiteralPath $upload }
    $zip = [IO.Compression.ZipFile]::Open($upload,[IO.Compression.ZipArchiveMode]::Create)
    try { $null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip,$bundle,[IO.Path]::GetFileName($bundle)) } finally { $zip.Dispose() }
}
$receipt = [ordered]@{ Identity=$identity; Architectures=$Architectures; Flavor=$flavor; Bundle=$bundle; LayoutRoot=$work; Signed=$false; ElevationReview='Required: allowElevation restricted capability'; BuiltAtUtc=[DateTime]::UtcNow.ToString('o') }
$receipt | ConvertTo-Json -Depth 5 | Set-Content -Encoding utf8 (Join-Path $output 'release-receipt.json')
Write-Host "Prepared $flavor package: $bundle"
Write-Host 'Packages are unsigned. Store submission needs the real Partner Center identity and restricted-capability review; development packages are not submission artifacts.'
