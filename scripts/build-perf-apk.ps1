# SPDX-License-Identifier: GPL-3.0-or-later
# Source Java/resources + separately built Linux natives + version-matched APK assets.
# Never calls adb, creates a key, deletes an output, or touches build/apk.
[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$Source,
    [Parameter(Mandatory=$true)][string]$NativeOutput,
    [Parameter(Mandatory=$true)][string]$Output,
    [Parameter(Mandatory=$true)][string]$VersionName,
    [Parameter(Mandatory=$true)][int]$VersionCode,
    [Parameter(Mandatory=$true)][string]$Sdk,
    [Parameter(Mandatory=$true)][string]$Jdk,
    [Parameter(Mandatory=$true)][string]$KeyStore,
    [string]$ExpectedCertificateSha256 = 'e54c1869ab959b82acdb6ed76bc34beac980b9adc38d6d78379a51ff6ba4158f',
    [switch]$AllowLegacyDonorBuild
)
$ErrorActionPreference = 'Stop'
# Historical mixed-source donor packager; not the official current-main APK build.
if (-not $AllowLegacyDonorBuild) { throw 'Historical donor packager disabled: use the official current-main build scripts, or explicitly pass -AllowLegacyDonorBuild only for a reviewed version-matched experiment.' }
$Source = (Resolve-Path -LiteralPath $Source).ProviderPath
$NativeOutput = (Resolve-Path -LiteralPath $NativeOutput).ProviderPath
$Sdk = (Resolve-Path -LiteralPath $Sdk).ProviderPath
$Jdk = (Resolve-Path -LiteralPath $Jdk).ProviderPath
$KeyStore = (Resolve-Path -LiteralPath $KeyStore).ProviderPath
$Output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
if ($Output -notmatch '[\\/]build[\\/]perf[\\/]' -or (Test-Path -LiteralPath $Output)) { throw 'Output must be a NEW directory below build/perf' }
if ($VersionCode -lt 1 -or [string]::IsNullOrWhiteSpace($VersionName)) { throw 'Explicit positive version code and nonempty version name are required' }
if ($Source.StartsWith('\\') -or $Sdk.StartsWith('\\') -or $Output.StartsWith('\\')) { throw 'aapt2 on this host spins on WSL UNC input/output: use a new native Windows staging directory for Source, Sdk and Output, then verify/copy final artifacts to build/perf' }
$Bt = Join-Path $Sdk 'build-tools\36.0.0'
$AndroidJar = Join-Path $Sdk 'platforms\android-36\android.jar'
$Java = Join-Path $Jdk 'bin\java.exe'
$Javac = Join-Path $Jdk 'bin\javac.exe'
$Keytool = Join-Path $Jdk 'bin\keytool.exe'
foreach ($p in @($AndroidJar,$Java,$Javac,$Keytool,(Join-Path $Bt 'aapt2.exe'),(Join-Path $Bt 'zipalign.exe'),(Join-Path $Bt 'lib\d8.jar'),(Join-Path $Bt 'lib\apksigner.jar'),(Join-Path $NativeOutput 'native-build.json'))) {
    if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { throw "Missing build input: $p" }
}
$KeyHashBefore = (Get-FileHash -LiteralPath $KeyStore -Algorithm SHA256).Hash
$NativeReport = Get-Content -LiteralPath (Join-Path $NativeOutput 'native-build.json') -Raw | ConvertFrom-Json
$Payload = Join-Path $NativeOutput 'payload'
foreach ($name in @('libikernel.so','libidroidpanel.so','libidroidrelay.so','libgpuhost.so','libreims_vgpu.so','libreims_vgpu_compile.so','libfwprep.so')) {
    if (-not (Test-Path -LiteralPath (Join-Path $Payload "lib\arm64-v8a\$name"))) { throw "Missing mandatory native: $name" }
}
if (-not (Test-Path -LiteralPath (Join-Path $Payload 'assets\gpu\reims-graphics.bundle\reims-graphics'))) { throw 'No guest Metal bundle; refusing CPU-only package' }
foreach ($Component in $NativeReport.components) {
    $InputFile = Join-Path $Payload $Component.path.Replace('/','\')
    if (-not (Test-Path -LiteralPath $InputFile -PathType Leaf)) { throw "Missing declared payload: $($Component.path)" }
    if ((Get-FileHash -LiteralPath $InputFile -Algorithm SHA256).Hash.ToLowerInvariant() -ne $Component.sha256) { throw "Native payload hash mismatch: $($Component.path)" }
}
New-Item -ItemType Directory -Path $Output | Out-Null
foreach ($d in @('classes','dex','gen','logs')) { New-Item -ItemType Directory -Path (Join-Path $Output $d) | Out-Null }
function Run([string]$Name, [string]$Exe, [string[]]$Arguments) {
    & $Exe @Arguments 2>&1 | Out-File -LiteralPath (Join-Path $Output "logs\$Name.log") -Encoding utf8
    if ($LASTEXITCODE -ne 0) { throw "$Name failed with exit $LASTEXITCODE; inspect output logs" }
}
Run 'certificate-before' $Keytool @('-J-Duser.language=en','-list','-v','-keystore',$KeyStore,'-storepass','android','-alias','debug')
$CertificateBefore = Get-Content -LiteralPath (Join-Path $Output 'logs\certificate-before.log') -Raw
$ExpectedColon = ($ExpectedCertificateSha256 -replace '(..)(?=.)','$1:').ToUpperInvariant()
if ($CertificateBefore -notmatch [regex]::Escape($ExpectedColon)) { throw 'Existing keystore public certificate does not match expected installation certificate' }
Run 'aapt-compile' (Join-Path $Bt 'aapt2.exe') @('compile','--dir',(Join-Path $Source 'app\res'),'-o',(Join-Path $Output 'res.zip'))
Run 'aapt-link' (Join-Path $Bt 'aapt2.exe') @('link','--debug-mode','-o',(Join-Path $Output 'base.apk'),'-I',$AndroidJar,'--manifest',(Join-Path $Source 'app\AndroidManifest.xml'),'--java',(Join-Path $Output 'gen'),'--version-code',"$VersionCode",'--version-name',$VersionName,(Join-Path $Output 'res.zip'))
$JavaSources = @((Get-ChildItem -LiteralPath (Join-Path $Source 'app\src') -Recurse -Filter '*.java' -File).FullName) + @((Get-ChildItem -LiteralPath (Join-Path $Output 'gen') -Recurse -Filter '*.java' -File).FullName)
# Java argfiles keep the Windows 32K command line limit independent of class count.
function QuoteJava([string]$Text) { return '"' + $Text.Replace('\','/').Replace('"','\"') + '"' }
$JavacArgs = @('--release','8','-encoding','UTF-8','-Xlint:-options','-cp',(QuoteJava $AndroidJar),'-d',(QuoteJava (Join-Path $Output 'classes'))) + @($JavaSources | ForEach-Object { QuoteJava $_ })
[System.IO.File]::WriteAllLines((Join-Path $Output 'javac.args'), $JavacArgs, [System.Text.UTF8Encoding]::new($false))
Run 'javac' $Javac @("@$(Join-Path $Output 'javac.args')")
$Classes = @((Get-ChildItem -LiteralPath (Join-Path $Output 'classes') -Recurse -Filter '*.class' -File).FullName)
$D8Args = @('-cp',(QuoteJava (Join-Path $Bt 'lib\d8.jar')),'com.android.tools.r8.D8','--lib',(QuoteJava $AndroidJar),'--min-api','26','--output',(QuoteJava (Join-Path $Output 'dex'))) + @($Classes | ForEach-Object { QuoteJava $_ })
[System.IO.File]::WriteAllLines((Join-Path $Output 'd8.args'), $D8Args, [System.Text.UTF8Encoding]::new($false))
Run 'd8' $Java @("@$(Join-Path $Output 'd8.args')")
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$Archive = [System.IO.Compression.ZipFile]::Open((Join-Path $Output 'base.apk'), [System.IO.Compression.ZipArchiveMode]::Update)
try {
    [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($Archive,(Join-Path $Output 'dex\classes.dex'),'classes.dex',[System.IO.Compression.CompressionLevel]::Optimal) | Out-Null
    foreach ($File in Get-ChildItem -LiteralPath $Payload -Recurse -File) {
        $Relative = [System.IO.Path]::GetRelativePath($Payload, $File.FullName).Replace('\','/')
        [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($Archive,$File.FullName,$Relative,[System.IO.Compression.CompressionLevel]::Optimal) | Out-Null
    }
} finally { $Archive.Dispose() }
Run 'zipalign' (Join-Path $Bt 'zipalign.exe') @('-f','4',(Join-Path $Output 'base.apk'),(Join-Path $Output 'aligned.apk'))
Run 'apksigner-sign' $Java @('-jar',(Join-Path $Bt 'lib\apksigner.jar'),'sign','--ks',$KeyStore,'--ks-key-alias','debug','--ks-pass','pass:android','--key-pass','pass:android','--out',(Join-Path $Output 'idroid.apk'),(Join-Path $Output 'aligned.apk'))
Run 'apksigner-verify' $Java @('-jar',(Join-Path $Bt 'lib\apksigner.jar'),'verify','--verbose','--print-certs',(Join-Path $Output 'idroid.apk'))
$Verification = Get-Content -LiteralPath (Join-Path $Output 'logs\apksigner-verify.log') -Raw
if ($Verification -notmatch [regex]::Escape($ExpectedCertificateSha256.ToLowerInvariant())) { throw 'Final APK certificate mismatch' }
Run 'zipalign-check' (Join-Path $Bt 'zipalign.exe') @('-c','-v','4',(Join-Path $Output 'idroid.apk'))
Run 'badging' (Join-Path $Bt 'aapt2.exe') @('dump','badging',(Join-Path $Output 'idroid.apk'))
$KeyHashAfter = (Get-FileHash -LiteralPath $KeyStore -Algorithm SHA256).Hash
if ($KeyHashAfter -ne $KeyHashBefore) { throw 'Signing keystore changed unexpectedly' }
$SourceFiles = @((Get-ChildItem -LiteralPath (Join-Path $Source 'app') -Recurse -File) | ForEach-Object {
    @{path=[System.IO.Path]::GetRelativePath($Source,$_.FullName).Replace('\','/'); sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()}
})
$Report = [ordered]@{
    apk=(Join-Path $Output 'idroid.apk'); sha256=(Get-FileHash -LiteralPath (Join-Path $Output 'idroid.apk') -Algorithm SHA256).Hash.ToLowerInvariant(); bytes=(Get-Item -LiteralPath (Join-Path $Output 'idroid.apk')).Length
    source=$Source; nativeOutput=$NativeOutput; versionName=$VersionName; versionCode=$VersionCode; package='dev.idroid.panel'; certificateSha256=$ExpectedCertificateSha256.ToLowerInvariant()
    sourceJavaCount=$JavaSources.Count; classCount=$Classes.Count; allSourceBuild=$false; keystoreUnchanged=$true; keystoreSha256=$KeyHashAfter.ToLowerInvariant()
    donorApk=$NativeReport.donorApk; donorApkSha256=$NativeReport.donorApkSha256; components=$NativeReport.components; sourceAppFiles=$SourceFiles
}
$Report | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath (Join-Path $Output 'apk-build.json') -Encoding utf8
[pscustomobject]$Report | Select-Object apk,sha256,bytes,versionName,versionCode,certificateSha256,sourceJavaCount,classCount,keystoreUnchanged | ConvertTo-Json
