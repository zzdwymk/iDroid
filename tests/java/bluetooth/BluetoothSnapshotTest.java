// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

/** Offline Java test: no SDK, firmware, adapter, device, scan or pairing required. */
public final class BluetoothSnapshotTest {
    private static int checks;

    private static void check(boolean condition, String message) {
        ++checks;
        if (!condition) throw new AssertionError(message);
    }

    private static void expect(boolean foreground, boolean permission, boolean present, int raw,
                               BluetoothSnapshot.Status status, BluetoothSnapshot.EnableAction action) {
        BluetoothSnapshot snapshot = BluetoothSnapshot.capture(foreground, permission, present, raw, 42);
        check(snapshot.status == status, "status for raw=" + raw + ": " + snapshot.status);
        check(snapshot.enableAction() == action, "enable action for " + status);
        check(snapshot.hostEnabled() == (status == BluetoothSnapshot.Status.ON), "enabled must require ON");
        check("android-host-only".equals(snapshot.source), "explicit host-only source");
        check(!snapshot.guestBridgeAvailable(), "host state must not imply guest bridge");
        check(snapshot.observedElapsedRealtimeMillis == 42, "retain observation time");
        check(snapshot.rawAdapterState == ((!foreground || !permission || !present) ? -1 : raw),
                "unobservable adapter must not leak a stale state");
    }

    public static void main(String[] args) {
        expect(true, true, true, 10, BluetoothSnapshot.Status.OFF,
                BluetoothSnapshot.EnableAction.REQUEST_SYSTEM_ENABLE);
        expect(true, true, true, 11, BluetoothSnapshot.Status.TURNING_ON,
                BluetoothSnapshot.EnableAction.WAIT_FOR_TRANSITION);
        expect(true, true, true, 12, BluetoothSnapshot.Status.ON,
                BluetoothSnapshot.EnableAction.ALREADY_ENABLED);
        expect(true, true, true, 13, BluetoothSnapshot.Status.TURNING_OFF,
                BluetoothSnapshot.EnableAction.WAIT_FOR_TRANSITION);
        for (int raw : new int[] {-1, 0, 9, 14, Integer.MIN_VALUE, Integer.MAX_VALUE})
            expect(true, true, true, raw, BluetoothSnapshot.Status.UNKNOWN,
                    BluetoothSnapshot.EnableAction.UNAVAILABLE);
        expect(true, true, false, 12, BluetoothSnapshot.Status.NO_ADAPTER,
                BluetoothSnapshot.EnableAction.NO_ADAPTER);
        expect(true, false, true, 12, BluetoothSnapshot.Status.PERMISSION_REQUIRED,
                BluetoothSnapshot.EnableAction.REQUEST_PERMISSION);
        expect(true, false, false, 12, BluetoothSnapshot.Status.PERMISSION_REQUIRED,
                BluetoothSnapshot.EnableAction.REQUEST_PERMISSION);
        for (boolean permission : new boolean[] {false, true})
            for (boolean present : new boolean[] {false, true})
                expect(false, permission, present, 12, BluetoothSnapshot.Status.INACTIVE,
                        BluetoothSnapshot.EnableAction.NOT_FOREGROUND);
        BluetoothSnapshot on = BluetoothSnapshot.capture(true, true, true, 12, 0);
        BluetoothSnapshot revoked = BluetoothSnapshot.capture(true, false, true, 12, 1);
        BluetoothSnapshot stopped = BluetoothSnapshot.capture(false, true, true, 12, 2);
        check(on.hostEnabled(), "initial ON observation");
        check(!revoked.hostEnabled() && revoked.rawAdapterState == -1, "revocation invalidates ON");
        check(!stopped.hostEnabled() && stopped.rawAdapterState == -1, "onStop invalidates ON");
        check(on.isFresh(0, 0), "new observation at zero is fresh");
        check(on.hostEnabled(5000, 5000), "fresh ON at max-age boundary");
        check(!on.hostEnabled(5001, 5000), "expired ON is not currently enabled");
        check(!on.isFresh(-1, 5000), "negative or earlier clock is not fresh");
        check(!on.isFresh(0, -1), "negative max age is not fresh");
        check(!stopped.isFresh(2, 5000), "inactive never counts as fresh");
        check(revoked.isFresh(1, 5000) && !revoked.hostEnabled(1, 5000),
                "fresh permission failure is not enabled");
        BluetoothSnapshot later = BluetoothSnapshot.capture(true, true, true, 12, 100);
        check(!later.isFresh(99, 5000), "clock reset invalidates earlier boot record");
        check(!later.hostEnabled(Long.MAX_VALUE, 5000), "very old state expires without overflow");
        try {
            BluetoothSnapshot.capture(true, true, true, 12, -1);
            throw new AssertionError("negative observation time accepted");
        } catch (IllegalArgumentException expected) {
            ++checks;
        }
        System.out.println("BluetoothSnapshotTest: " + checks + " checks passed");
    }
}
