# SPDX-License-Identifier: GPL-3.0-or-later
param([string]$JavaHome = $env:JAVA_HOME)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$output = Join-Path $PSScriptRoot '.classes'
New-Item -ItemType Directory -Path $output -Force | Out-Null
$javac = if ($JavaHome) { Join-Path $JavaHome 'bin\javac.exe' } else { 'javac' }
$java = if ($JavaHome) { Join-Path $JavaHome 'bin\java.exe' } else { 'java' }
& $javac --release 8 -Xlint:all -d $output `
    (Join-Path $root 'app\src\dev\idroid\panel\BluetoothSnapshot.java') `
    (Join-Path $PSScriptRoot 'BluetoothSnapshotTest.java')
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $java -cp $output dev.idroid.panel.BluetoothSnapshotTest
exit $LASTEXITCODE
