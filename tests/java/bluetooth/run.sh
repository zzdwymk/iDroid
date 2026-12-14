#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
cd "$(dirname "$0")/../../.."
OUT=tests/java/bluetooth/.classes
mkdir -p "$OUT"
JAVAC=javac
JAVA=java
if [ -n "${JAVA_HOME:-}" ]; then
    JAVAC="$JAVA_HOME/bin/javac"
    JAVA="$JAVA_HOME/bin/java"
fi
"$JAVAC" --release 8 -Xlint:all -d "$OUT" \
    app/src/dev/idroid/panel/BluetoothSnapshot.java \
    tests/java/bluetooth/BluetoothSnapshotTest.java
"$JAVA" -cp "$OUT" dev.idroid.panel.BluetoothSnapshotTest
