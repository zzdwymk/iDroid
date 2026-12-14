# SPDX-License-Identifier: GPL-3.0-or-later
[CmdletBinding()]
param(
    [string]$RepositoryRoot = (Split-Path -Parent $PSScriptRoot),
    [string]$JavaHome = 'D:\software\Java\jdk-17.0.8',
    [string]$SdkRoot = 'D:\study\code\iDroid\build\perf\connectivity-v071-20261214\sdk',
    [string]$BuildToolsVersion = '36.0.0',
    [ValidateRange(26, 36)][int]$MinApi = 26,
    [string]$OutputDirectory = ''
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Invoke-CheckedTool {
    param([string]$Executable, [string[]]$Arguments, [string]$LogPath)
    & $Executable @Arguments *> $LogPath
    if ($LASTEXITCODE -ne 0) {
        throw "Tool failed with exit code ${LASTEXITCODE}: $Executable (log: $LogPath)"
    }
}

$RepositoryRoot = (Resolve-Path -LiteralPath $RepositoryRoot).ProviderPath
$source = Join-Path $RepositoryRoot 'tests\android\AppleEndpointProbe.java'
$androidJar = Join-Path $SdkRoot 'platforms\android-36\android.jar'
$tools = Join-Path $SdkRoot "build-tools\$BuildToolsVersion"
$javac = Join-Path $JavaHome 'bin\javac.exe'
$java = Join-Path $JavaHome 'bin\java.exe'
$jar = Join-Path $JavaHome 'bin\jar.exe'
$d8Jar = Join-Path $tools 'lib\d8.jar'
$dexdump = Join-Path $tools 'dexdump.exe'
foreach ($required in @($source, $androidJar, $javac, $java, $jar, $d8Jar, $dexdump)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "Required local input does not exist: $required"
    }
}
if ([string]::IsNullOrEmpty($OutputDirectory)) {
    $OutputDirectory = Join-Path $RepositoryRoot 'build\apple-host-probe'
}
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$OutputDirectory = (Resolve-Path -LiteralPath $OutputDirectory).ProviderPath
# Unique staging avoids stale class files and does not delete any previous output.
$stage = Join-Path $OutputDirectory ('work-' + [guid]::NewGuid().ToString('N'))
$classes = Join-Path $stage 'classes'
$dex = Join-Path $stage 'dex'
New-Item -ItemType Directory -Path $classes, $dex -Force | Out-Null
$inputSource = Join-Path $stage 'AppleEndpointProbe.java'
Copy-Item -LiteralPath $source -Destination $inputSource
$sourceSha = (Get-FileHash -LiteralPath $inputSource -Algorithm SHA256).Hash.ToLowerInvariant()

Invoke-CheckedTool $javac @(
    '-encoding', 'UTF-8', '-source', '8', '-target', '8', '-Xlint:-options',
    '-bootclasspath', $androidJar, '-classpath', $androidJar,
    '-d', $classes, $inputSource
) (Join-Path $stage 'javac.log')

$classJar = Join-Path $stage 'classes.jar'
# Fixed ZIP timestamps and no manifest make the resulting DEX-only JAR reproducible.
$zipDate = '2020-01-01T00:00:00Z'
Invoke-CheckedTool $jar @(
    '--create', '--file', $classJar, '--no-manifest', '--date', $zipDate,
    '-C', $classes, '.'
) (Join-Path $stage 'class-jar.log')
# Invoke the already installed D8 JAR directly; never set JAVA_HOME/PATH or download tools.
Invoke-CheckedTool $java @(
    '-Xmx1024m', '-cp', $d8Jar, 'com.android.tools.r8.D8', '--release',
    '--min-api', "$MinApi", '--lib', $androidJar, '--output', $dex, $classJar
) (Join-Path $stage 'd8.log')
$dexFile = Join-Path $dex 'classes.dex'
if (-not (Test-Path -LiteralPath $dexFile -PathType Leaf)) {
    throw 'D8 did not produce classes.dex'
}
$dexFiles = @(Get-ChildItem -LiteralPath $dex -Filter '*.dex' -File)
if ($dexFiles.Count -ne 1) { throw 'Probe must contain exactly one DEX file' }

$stagedJar = Join-Path $stage 'apple-endpoint-probe.jar'
Invoke-CheckedTool $jar @(
    '--create', '--file', $stagedJar, '--no-manifest', '--date', $zipDate,
    '-C', $dex, 'classes.dex'
) (Join-Path $stage 'dex-jar.log')
# Validate DEX before publishing; keep the readable disassembly only in ignored build/.
Invoke-CheckedTool $dexdump @('-f', '-d', $dexFile) (Join-Path $stage 'dexdump.txt')
Invoke-CheckedTool $jar @('--list', '--file', $stagedJar) (Join-Path $stage 'jar-entries.txt')

$outputJar = Join-Path $OutputDirectory 'apple-endpoint-probe.jar'
$outputDex = Join-Path $OutputDirectory 'classes.dex'
Copy-Item -LiteralPath $stagedJar -Destination $outputJar -Force
Copy-Item -LiteralPath $dexFile -Destination $outputDex -Force
Copy-Item -LiteralPath (Join-Path $stage 'dexdump.txt') -Destination (Join-Path $OutputDirectory 'dexdump.txt') -Force
$metadata = [ordered]@{
    schema = 'dev.idroid.apple_endpoint_probe.build.v1'
    source = $source
    sourceSha256 = $sourceSha
    jar = $outputJar
    jarSha256 = (Get-FileHash -LiteralPath $outputJar -Algorithm SHA256).Hash.ToLowerInvariant()
    dex = $outputDex
    dexSha256 = (Get-FileHash -LiteralPath $outputDex -Algorithm SHA256).Hash.ToLowerInvariant()
    minApi = $MinApi
    sourceLevel = 8
    targetLevel = 8
    androidJar = $androidJar
    d8Jar = $d8Jar
    javac = $javac
    logs = $stage
    deviceExecuted = $false
    apkInstalled = $false
}
$json = $metadata | ConvertTo-Json -Depth 4
Set-Content -LiteralPath (Join-Path $OutputDirectory 'build-metadata.json') -Value $json -Encoding utf8
Write-Output $json
