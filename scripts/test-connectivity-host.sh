#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Offline tests only. --skip-java explicitly runs the native/Go subset.
set -eu
cd "$(dirname "$0")/.."
skip_java=false
case "${1:-}" in
  "") ;;
  --skip-java) skip_java=true ;;
  *) echo "usage: $0 [--skip-java]" >&2; exit 2 ;;
esac
go_bin=${GO_BIN:-go}
cc_bin=${CC:-cc}
javac_bin=${JAVAC_BIN:-javac}
java_bin=${JAVA_BIN:-java}
out=build/connectivity-host-tests
mkdir -p "$out"
sh tests/host/run-dns-tests.sh
"$cc_bin" -std=c11 -O1 -g -Wall -Wextra -Werror \
  guest/location/location_snapshot.c guest/location/location_snapshot_test.c \
  -lm -o "$out/location-snapshot-test"
"$out/location-snapshot-test"
(cd tools/fwprep && GOTOOLCHAIN=local "$go_bin" test -count=1 ./...)
if [ "$skip_java" = false ]; then
  python3 tests/java/location/run-tests.py --javac "$javac_bin" --java "$java_bin"
  "$javac_bin" --release 8 -Xlint:all -d "$out" \
    app/src/dev/idroid/panel/BluetoothSnapshot.java \
    tests/java/bluetooth/BluetoothSnapshotTest.java
  "$java_bin" -cp "$out" dev.idroid.panel.BluetoothSnapshotTest
else
  echo "Java tests SKIPPED explicitly; this is not the full regression suite."
fi
git diff --check
echo "Selected offline connectivity tests passed; no device or guest integration was exercised."
