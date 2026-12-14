// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import android.Manifest;
import android.app.Activity;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothManager;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageManager;
import android.os.Build;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;

/**
 * Foreground-only host Bluetooth diagnostics and explicit user-consent flow.
 * This never scans, pairs, calls enable()/disable(), or claims to power guest Bluetooth.
 * All methods and listener callbacks run on the activity's main thread. One instance per
 * activity: call onStart/onStop, and forward permission and activity results.
 */
final class BluetoothLink {
    static final int PERMISSION_REQUEST = 7301;
    static final int ENABLE_REQUEST = 7302;
    static final long MAX_SNAPSHOT_AGE_MILLIS = 5000;

    interface Listener {
        void onBluetoothSnapshot(BluetoothSnapshot snapshot);
    }

    enum RequestResult {
        STARTED, ALREADY_GRANTED, ALREADY_ENABLED, PERMISSION_REQUIRED, NO_ADAPTER,
        WAIT_FOR_TRANSITION, NOT_FOREGROUND, IN_PROGRESS, UNAVAILABLE
    }

    private final Activity activity;
    private final Context app;
    private final Listener listener;
    private boolean foreground;
    private boolean receiverRegistered;
    private boolean permissionPending;
    private boolean enablePending;
    private BluetoothSnapshot latest;

    private final BroadcastReceiver receiver = new BroadcastReceiver() {
        @Override public void onReceive(Context context, Intent intent) {
            // Do not trust the intent's state extras: permissions may have been revoked,
            // or a state broadcast queued while the activity was leaving the foreground.
            if (foreground && BluetoothAdapter.ACTION_STATE_CHANGED.equals(intent.getAction()))
                refresh();
        }
    };

    BluetoothLink(Activity activity, Listener listener) {
        if (activity == null) throw new IllegalArgumentException("activity required");
        this.activity = activity;
        this.app = activity.getApplicationContext();
        this.listener = listener;
        this.latest = BluetoothSnapshot.capture(false, false, false, -1, SystemClock.elapsedRealtime());
    }

    void onStart() {
        requireMainThread();
        if (!foreground) {
            foreground = true;
            try {
                IntentFilter filter = new IntentFilter(BluetoothAdapter.ACTION_STATE_CHANGED);
                // Bluetooth broadcasts may originate from a privileged Bluetooth process
                // rather than the system UID; EXPORTED is needed on API 33+. This action
                // is protected by Android, and the callback re-reads the adapter anyway.
                if (Build.VERSION.SDK_INT >= 33)
                    app.registerReceiver(receiver, filter, Context.RECEIVER_EXPORTED);
                else
                    app.registerReceiver(receiver, filter);
                receiverRegistered = true;
            } catch (RuntimeException e) {
                Log.w("iDroid", "Cannot observe host Bluetooth changes", e);
            }
        }
        refresh();
    }

    void onStop() {
        requireMainThread();
        foreground = false;
        if (receiverRegistered) {
            receiverRegistered = false;
            try {
                app.unregisterReceiver(receiver);
            } catch (IllegalArgumentException e) {
                Log.w("iDroid", "Host Bluetooth receiver already unregistered", e);
            }
        }
        // An earlier ON report must not survive as a current background observation.
        publish(BluetoothSnapshot.capture(false, false, false, -1, SystemClock.elapsedRealtime()));
    }

    BluetoothSnapshot snapshot() {
        requireMainThread();
        if (foreground && !latest.isFresh(SystemClock.elapsedRealtime(), MAX_SNAPSHOT_AGE_MILLIS))
            return refresh();
        return latest;
    }

    BluetoothSnapshot refresh() {
        requireMainThread();
        long now = SystemClock.elapsedRealtime();
        if (!foreground) return publish(BluetoothSnapshot.capture(false, false, false, -1, now));
        if (!hasPermission()) return publish(BluetoothSnapshot.capture(true, false, false, -1, now));
        try {
            BluetoothManager manager = app.getSystemService(BluetoothManager.class);
            BluetoothAdapter adapter = manager == null ? null : manager.getAdapter();
            return publish(BluetoothSnapshot.capture(true, true, adapter != null,
                    adapter == null ? -1 : adapter.getState(), now));
        } catch (SecurityException e) {
            // Android can revoke permission between checkSelfPermission and getState.
            return publish(BluetoothSnapshot.capture(true, false, false, -1, now));
        } catch (RuntimeException e) {
            Log.w("iDroid", "Cannot read host Bluetooth adapter", e);
            return publish(BluetoothSnapshot.capture(true, true, true, -1, now));
        }
    }

    /** Call only from an explicit user action; denial never triggers another prompt. */
    RequestResult requestPermissionFromUser() {
        requireMainThread();
        refresh();
        if (!foreground) return RequestResult.NOT_FOREGROUND;
        if (hasPermission()) return RequestResult.ALREADY_GRANTED;
        if (permissionPending || enablePending) return RequestResult.IN_PROGRESS;
        if (Build.VERSION.SDK_INT < 31) return RequestResult.UNAVAILABLE; // missing legacy manifest permission
        try {
            permissionPending = true;
            activity.requestPermissions(new String[] {Manifest.permission.BLUETOOTH_CONNECT}, PERMISSION_REQUEST);
            return RequestResult.STARTED;
        } catch (RuntimeException e) {
            permissionPending = false;
            Log.w("iDroid", "Cannot request host Bluetooth permission", e);
            refresh();
            return RequestResult.UNAVAILABLE;
        }
    }

    /** Only opens Android's consent UI; a later result never stands in for adapter state. */
    @SuppressWarnings("deprecation")
    RequestResult requestEnableFromUser() {
        requireMainThread();
        BluetoothSnapshot current = refresh();
        if (!foreground) return RequestResult.NOT_FOREGROUND;
        if (permissionPending || enablePending) return RequestResult.IN_PROGRESS;
        switch (current.enableAction()) {
            case NOT_FOREGROUND: return RequestResult.NOT_FOREGROUND;
            case REQUEST_PERMISSION: return RequestResult.PERMISSION_REQUIRED;
            case NO_ADAPTER: return RequestResult.NO_ADAPTER;
            case ALREADY_ENABLED: return RequestResult.ALREADY_ENABLED;
            case WAIT_FOR_TRANSITION: return RequestResult.WAIT_FOR_TRANSITION;
            case UNAVAILABLE: return RequestResult.UNAVAILABLE;
            case REQUEST_SYSTEM_ENABLE: break;
            default: return RequestResult.UNAVAILABLE;
        }
        try {
            enablePending = true;
            activity.startActivityForResult(new Intent(BluetoothAdapter.ACTION_REQUEST_ENABLE), ENABLE_REQUEST);
            return RequestResult.STARTED;
        } catch (SecurityException e) {
            enablePending = false;
            publish(BluetoothSnapshot.capture(true, false, false, -1, SystemClock.elapsedRealtime()));
            return RequestResult.PERMISSION_REQUIRED;
        } catch (RuntimeException e) {
            enablePending = false;
            Log.w("iDroid", "Cannot open host Bluetooth enable dialog", e);
            refresh();
            return RequestResult.UNAVAILABLE;
        }
    }

    boolean onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        requireMainThread();
        if (requestCode != PERMISSION_REQUEST) return false;
        permissionPending = false;
        // Permission results may be empty on cancellation. Re-check Android instead.
        refresh();
        return true;
    }

    boolean onActivityResult(int requestCode, int resultCode, Intent data) {
        requireMainThread();
        if (requestCode != ENABLE_REQUEST) return false;
        enablePending = false;
        // Even RESULT_OK is not evidence of STATE_ON, nor of a working guest transport.
        refresh();
        return true;
    }

    private boolean hasPermission() {
        String permission = Build.VERSION.SDK_INT >= 31
                ? Manifest.permission.BLUETOOTH_CONNECT : Manifest.permission.BLUETOOTH;
        return app.checkSelfPermission(permission) == PackageManager.PERMISSION_GRANTED;
    }

    private BluetoothSnapshot publish(BluetoothSnapshot snapshot) {
        latest = snapshot;
        if (listener != null) listener.onBluetoothSnapshot(snapshot);
        return snapshot;
    }

    private static void requireMainThread() {
        if (Looper.myLooper() != Looper.getMainLooper())
            throw new IllegalStateException("BluetoothLink requires the main thread");
    }
}
