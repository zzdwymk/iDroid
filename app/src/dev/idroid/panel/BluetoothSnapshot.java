// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

/**
 * One observation of Android's host adapter, not a guest Bluetooth controller.
 * Deliberately Android-free so permission, lifecycle and enable decisions are testable.
 * State numbers 10..13 are the public BluetoothAdapter.STATE_* constants.
 */
final class BluetoothSnapshot {
    static final String SOURCE = "android-host-only";

    enum Status {
        INACTIVE, PERMISSION_REQUIRED, NO_ADAPTER, OFF, TURNING_ON, ON, TURNING_OFF, UNKNOWN
    }

    enum EnableAction {
        NOT_FOREGROUND, REQUEST_PERMISSION, NO_ADAPTER, REQUEST_SYSTEM_ENABLE,
        ALREADY_ENABLED, WAIT_FOR_TRANSITION, UNAVAILABLE
    }

    final String source = SOURCE;
    final Status status;
    /** Android elapsedRealtime, not wall time and not a guest controller timestamp. */
    final long observedElapsedRealtimeMillis;
    /** -1 when the adapter could not be observed, including after leaving the foreground. */
    final int rawAdapterState;

    private BluetoothSnapshot(Status status, int rawAdapterState, long observedMillis) {
        if (observedMillis < 0) throw new IllegalArgumentException("negative observation time");
        this.status = status;
        this.rawAdapterState = rawAdapterState;
        this.observedElapsedRealtimeMillis = observedMillis;
    }

    static BluetoothSnapshot capture(boolean foreground, boolean permissionGranted,
                                     boolean adapterPresent, int adapterState, long observedMillis) {
        if (!foreground) return new BluetoothSnapshot(Status.INACTIVE, -1, observedMillis);
        if (!permissionGranted)
            return new BluetoothSnapshot(Status.PERMISSION_REQUIRED, -1, observedMillis);
        if (!adapterPresent) return new BluetoothSnapshot(Status.NO_ADAPTER, -1, observedMillis);
        Status status;
        switch (adapterState) {
            case 10: status = Status.OFF; break;
            case 11: status = Status.TURNING_ON; break;
            case 12: status = Status.ON; break;
            case 13: status = Status.TURNING_OFF; break;
            default: status = Status.UNKNOWN; break;
        }
        return new BluetoothSnapshot(status, adapterState, observedMillis);
    }

    /** Whether this observation was ON; use the timed overload for a current UI claim. */
    boolean hostEnabled() {
        return status == Status.ON;
    }

    boolean isFresh(long nowElapsedRealtimeMillis, long maxAgeMillis) {
        return status != Status.INACTIVE && maxAgeMillis >= 0
                && nowElapsedRealtimeMillis >= observedElapsedRealtimeMillis
                && nowElapsedRealtimeMillis - observedElapsedRealtimeMillis <= maxAgeMillis;
    }

    boolean hostEnabled(long nowElapsedRealtimeMillis, long maxAgeMillis) {
        return hostEnabled() && isFresh(nowElapsedRealtimeMillis, maxAgeMillis);
    }

    /** No HCI transport or verified bluetoothd consumer exists in this implementation. */
    boolean guestBridgeAvailable() {
        return false;
    }

    EnableAction enableAction() {
        switch (status) {
            case INACTIVE: return EnableAction.NOT_FOREGROUND;
            case PERMISSION_REQUIRED: return EnableAction.REQUEST_PERMISSION;
            case NO_ADAPTER: return EnableAction.NO_ADAPTER;
            case OFF: return EnableAction.REQUEST_SYSTEM_ENABLE;
            case ON: return EnableAction.ALREADY_ENABLED;
            case TURNING_ON:
            case TURNING_OFF: return EnableAction.WAIT_FOR_TRANSITION;
            default: return EnableAction.UNAVAILABLE;
        }
    }
}
