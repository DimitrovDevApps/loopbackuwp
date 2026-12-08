param([string]$PackageDirectory = (Join-Path $PSScriptRoot '..\artifacts\Packages'))
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$languages = @('en-US','it-IT','zh-CN','hi-IN','pt-BR','el-GR','bg-BG','ko-KR','nl-NL','ar-SA','tr-TR','es-ES','ru-RU','de-DE','fr-FR','ja-JP','pt-PT')
foreach ($architecture in @('x64','ARM64')) {
    $files = @(Get-ChildItem -LiteralPath $PackageDirectory -Recurse -Filter "*_$architecture.msix")
    if ($files.Count -ne 1) { throw "Expected one $architecture MSIX; found $($files.Count)." }
    $zip = [IO.Compression.ZipFile]::OpenRead($files[0].FullName)
    try {
        $reader = [IO.StreamReader]::new($zip.GetEntry('AppxManifest.xml').Open())
        try { [xml]$manifest = $reader.ReadToEnd() } finally { $reader.Dispose() }
        if ($manifest.Package.Identity.ProcessorArchitecture -ine $architecture) { throw 'Incorrect architecture.' }
        if (@(Compare-Object $languages @($manifest.Package.Resources.Resource.Language)).Count) { throw 'Incorrect languages.' }
        foreach ($capability in @('runFullTrust','allowElevation')) {
            if ($capability -notin @($manifest.Package.Capabilities.Capability.Name)) { throw "Missing $capability." }
        }
        $executable = ([string]$manifest.Package.Applications.Application.Executable).Replace('\','/')
        foreach ($path in @($executable,'Microsoft.UI.Xaml.dll','resources.pri','Assets/App.ico','Notices/WindowsAppSDK-LICENSE.txt','AppService/LoopbackAppService.dll')) {
            if (!$zip.GetEntry($path)) { throw "Missing packaged payload: $path" }
        }
        if ($manifest.SelectNodes("//*[local-name()='AppService' and @Name='LoopbackManager.Exemptions']").Count -ne 1) { throw 'Missing App Service endpoint.' }
        if ($manifest.SelectNodes("//*[local-name()='ActivatableClass' and @ActivatableClassId='LoopbackManager.AppService.Provider']").Count -ne 1) { throw 'Missing native App Service activation class.' }
        if (@($zip.Entries | Where-Object { $_.FullName -match '(^|/)(.*-smoke\.txt|locale-.*\.png)$|\.(pdb|ilk|exp|lib)$' }).Count) {
            throw 'Debug/test payload found in release MSIX.'
        }
        Write-Host "PASS: $architecture MSIX manifest, 17 languages, capabilities, executable, runtime, icon, notices and release payload"
    } finally { $zip.Dispose() }
}
Write-Host 'Package checks do not replace installed runtime tests, WACK or Partner Center capability approval.'
