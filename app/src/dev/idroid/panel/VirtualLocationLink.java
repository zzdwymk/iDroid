// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import android.Manifest;
import android.app.Activity;
import android.app.Application;
import android.content.Context;
import android.content.pm.PackageManager;
import android.location.Location;
import android.location.LocationListener;
import android.location.LocationManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.provider.Settings;
import android.system.ErrnoException;
import android.system.Os;
import android.util.AtomicFile;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.util.Arrays;

/**
 * Experimental, opt-in foreground Android collector for the private 80-byte snapshot only.
 * Despite its historical name, it never generates coordinates or injects a virtual GPS fix.
 * This is independent of the official LocationLink 48-byte production bridge.
 * No guest consumes this snapshot (docs/location-bridge.md).
 * Construct in Activity.onCreate, start with the user's opt-in in onResume, stop in onPause.
 * Application lifecycle callbacks independently stop collection if the caller forgets to stop.
 * Never run this from BackgroundService, never request background location or mock-location APIs.
 */
final class VirtualLocationLink implements AutoCloseable, Application.ActivityLifecycleCallbacks {
    enum Status {
        DISABLED, FOREGROUND_REQUIRED, PERMISSION_REQUIRED, CLOCK_UNAVAILABLE,
        PROVIDERS_DISABLED, WAITING_FOR_FIX, HOST_FIX_READY, MOCK_REJECTED,
        INVALID_FIX, STORAGE_ERROR, STOPPED, CLOSED
    }

    static final String SNAPSHOT_NAME = "location-v1";
    private final Activity activity;
    private final Context app;
    private final LocationManager manager;
    private final AtomicFile store;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private boolean resumed, requested, closed, fine;
    private int providers;
    private long bootCount;
    private Status state = Status.STOPPED;
    private LocationListener listener;
    private LocationSnapshot last;
    private final Runnable watchdog = this::check;

    VirtualLocationLink(Context context, File home) {
        if (!(context instanceof Activity))
            throw new IllegalArgumentException("VirtualLocationLink requires a foreground Activity");
        activity = (Activity) context;
        app = context.getApplicationContext();
        try {
            File base = app.getFilesDir().getCanonicalFile();
            File privateHome = home.getCanonicalFile();
            if (!privateHome.equals(base)
                    && !privateHome.getPath().startsWith(base.getPath() + File.separator))
                throw new IllegalArgumentException("Location snapshot must be app-private");
            store = new AtomicFile(new File(privateHome, SNAPSHOT_NAME));
        } catch (IOException e) {
            throw new IllegalArgumentException("Cannot resolve private location directory", e);
        }
        manager = app.getSystemService(LocationManager.class);
        // An earlier process's fix must not become this user's new foreground session's fix.
        store.delete();
        activity.getApplication().registerActivityLifecycleCallbacks(this);
    }

    static boolean hasPermission(Context c) {
        return c.checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION) == PackageManager.PERMISSION_GRANTED
                || c.checkSelfPermission(Manifest.permission.ACCESS_COARSE_LOCATION) == PackageManager.PERMISSION_GRANTED;
    }

    private boolean finePermission() {
        return app.checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION) == PackageManager.PERMISSION_GRANTED;
    }

    private static void requireMainThread() {
        if (Looper.myLooper() != Looper.getMainLooper())
            throw new IllegalStateException("Location lifecycle must run on the main thread");
    }

    /** Permission UI belongs to SettingsActivity; granting permission alone is not an opt-in. */
    void start(boolean userEnabled) {
        requireMainThread();
        if (closed) return;
        requested = userEnabled;
        halt(userEnabled ? Status.FOREGROUND_REQUIRED : Status.DISABLED);
        if (requested && resumed) begin();
    }

    /** Removes subscriptions, delayed work and all persisted samples before returning. */
    void stop() {
        requireMainThread();
        if (closed) return;
        requested = false;
        halt(Status.STOPPED);
    }

    synchronized Status status() {
        if (state == Status.HOST_FIX_READY && (last == null
                || !last.fresh(SystemClock.elapsedRealtimeNanos(), bootCount)))
            return Status.WAITING_FOR_FIX;
        return state;
    }

    private synchronized void status(Status next) { state = next; }

    private void clear(Status next) {
        last = null;
        store.delete();
        status(next);
    }

    private void halt(Status next) {
        handler.removeCallbacks(watchdog);
        LocationListener old = listener;
        listener = null; // Invalidate queued callbacks BEFORE unregistering.
        providers = 0;
        if (old != null && manager != null) {
            try { manager.removeUpdates(old); }
            catch (RuntimeException e) { Log.w("iDroid", "Cannot remove location subscription"); }
        }
        clear(next);
    }

    private int enabledProviders(boolean precise) {
        if (manager == null) return 0;
        int mask = 0;
        try {
            if (precise && manager.isProviderEnabled(LocationManager.GPS_PROVIDER)) mask |= LocationSnapshot.GPS;
        } catch (IllegalArgumentException ignored) { }
        try {
            if (manager.isProviderEnabled(LocationManager.NETWORK_PROVIDER)) mask |= LocationSnapshot.NETWORK;
        } catch (IllegalArgumentException ignored) { }
        return mask;
    }

    private void begin() {
        if (closed || !requested || !resumed) return;
        if (activity.isFinishing() || activity.isDestroyed() || activity.isInPictureInPictureMode()) {
            halt(Status.FOREGROUND_REQUIRED);
            return;
        }
        if (!hasPermission(app)) {
            halt(Status.PERMISSION_REQUIRED);
            return;
        }
        fine = finePermission();
        try {
            bootCount = Settings.Global.getInt(app.getContentResolver(), Settings.Global.BOOT_COUNT, -1);
        } catch (RuntimeException e) {
            bootCount = -1;
        }
        if (bootCount < 0) {
            halt(Status.CLOCK_UNAVAILABLE);
            return;
        }
        int wanted;
        try { wanted = enabledProviders(fine); }
        catch (SecurityException e) { halt(Status.PERMISSION_REQUIRED); return; }
        halt(wanted == 0 ? Status.PROVIDERS_DISABLED : Status.WAITING_FOR_FIX);
        if (wanted != 0) {
            // One listener per start. A callback queued before pause/restart cannot write a file.
            LocationListener current = new LocationListener() {
                @Override public void onLocationChanged(Location location) {
                    if (listener == this) accept(location);
                }
                @Override public void onProviderDisabled(String provider) {
                    if (listener == this) clear(Status.PROVIDERS_DISABLED);
                }
                @Override public void onProviderEnabled(String provider) { }
                @Override public void onStatusChanged(String provider, int status, Bundle extras) { }
            };
            listener = current;
            if ((wanted & LocationSnapshot.GPS) != 0)
                subscribe(LocationManager.GPS_PROVIDER, LocationSnapshot.GPS, current);
            if ((wanted & LocationSnapshot.NETWORK) != 0 && listener == current)
                subscribe(LocationManager.NETWORK_PROVIDER, LocationSnapshot.NETWORK, current);
            if (providers == 0 && listener == current) halt(Status.PROVIDERS_DISABLED);
        }
        if (requested && resumed) handler.postDelayed(watchdog, 1000);
    }

    private void subscribe(String provider, int bit, LocationListener current) {
        try {
            manager.requestLocationUpdates(provider, 1000, 0, current, Looper.getMainLooper());
            providers |= bit;
        } catch (SecurityException e) {
            halt(Status.PERMISSION_REQUIRED);
        } catch (IllegalArgumentException e) {
            // Devices need not implement both providers. Do not fall back to passive/mock fixes.
        }
    }

    private void check() {
        if (closed || !requested || !resumed) return;
        if (!hasPermission(app)) { halt(Status.PERMISSION_REQUIRED); return; }
        if (activity.isFinishing() || activity.isDestroyed() || activity.isInPictureInPictureMode()) {
            halt(Status.FOREGROUND_REQUIRED);
            return;
        }
        try {
            if (finePermission() != fine || enabledProviders(fine) != providers) {
                begin();
                return;
            }
        } catch (SecurityException e) { halt(Status.PERMISSION_REQUIRED); return; }
        if (last != null && !last.fresh(SystemClock.elapsedRealtimeNanos(), bootCount))
            clear(Status.WAITING_FOR_FIX);
        handler.postDelayed(watchdog, 1000);
    }

    private void accept(Location location) {
        if (closed || !requested || !resumed) return;
        if (!hasPermission(app)) { halt(Status.PERMISSION_REQUIRED); return; }
        if (finePermission() != fine) { begin(); return; }
        boolean mock = Build.VERSION.SDK_INT >= 31 ? location.isMock() : location.isFromMockProvider();
        if (mock) { clear(Status.MOCK_REJECTED); return; }
        int provider = LocationManager.GPS_PROVIDER.equals(location.getProvider()) ? LocationSnapshot.GPS
                : LocationManager.NETWORK_PROVIDER.equals(location.getProvider()) ? LocationSnapshot.NETWORK : 0;
        LocationSnapshot sample;
        try {
            if (!location.hasAccuracy() || (providers & provider) == 0)
                throw new IllegalArgumentException("Missing accuracy or inactive provider");
            sample = LocationSnapshot.create(provider, !fine, false, SystemClock.elapsedRealtimeNanos(),
                    location.getElapsedRealtimeNanos(), location.getTime(), location.getLatitude(),
                    location.getLongitude(), location.getAccuracy(), bootCount);
        } catch (IllegalArgumentException e) { clear(Status.INVALID_FIX); return; }
        // A slower provider must not replace a newer sample with an older one.
        if (last != null && sample.sampleElapsedNs < last.sampleElapsedNs) return;
        FileOutputStream out = null;
        try {
            out = store.startWrite();
            Os.fchmod(out.getFD(), 0600);
            byte[] bytes = sample.bytes();
            out.write(bytes);
            out.getFD().sync();
            store.finishWrite(out);
            out = null;
            // AtomicFile logs some rename failures instead of throwing: verify publication.
            byte[] published = new byte[LocationSnapshot.SIZE];
            try (FileInputStream in = store.openRead()) {
                int offset = 0;
                while (offset < published.length) {
                    int n = in.read(published, offset, published.length - offset);
                    if (n <= 0) throw new IOException("Incomplete location publication");
                    offset += n;
                }
                if (in.read() != -1 || !Arrays.equals(bytes, published))
                    throw new IOException("Location publication mismatch");
            }
            last = sample;
            status(Status.HOST_FIX_READY);
        } catch (IOException | ErrnoException e) {
            if (out != null) store.failWrite(out);
            clear(Status.STORAGE_ERROR);
            Log.w("iDroid", "Cannot publish private location snapshot"); // Never log coordinates.
        }
    }

    @Override public void close() {
        requireMainThread();
        if (closed) return;
        closed = true;
        requested = false;
        resumed = false;
        halt(Status.CLOSED);
        activity.getApplication().unregisterActivityLifecycleCallbacks(this);
    }

    @Override public void onActivityResumed(Activity a) {
        if (a != activity || closed || resumed) return;
        resumed = true;
        if (requested) begin();
    }
    @Override public void onActivityPaused(Activity a) {
        if (a != activity || closed) return;
        resumed = false;
        halt(requested ? Status.FOREGROUND_REQUIRED : Status.STOPPED);
    }
    @Override public void onActivityStopped(Activity a) {
        if (a == activity && !closed) { resumed = false; halt(Status.FOREGROUND_REQUIRED); }
    }
    @Override public void onActivityDestroyed(Activity a) { if (a == activity) close(); }
    @Override public void onActivityCreated(Activity a, Bundle b) { }
    @Override public void onActivityStarted(Activity a) { }
    @Override public void onActivitySaveInstanceState(Activity a, Bundle b) { }
}
