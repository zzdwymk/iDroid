// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import android.app.Activity;
import android.app.Application;
import android.location.Location;
import android.location.LocationListener;
import android.os.Handler;
import android.os.SystemClock;
import android.provider.Settings;
import android.util.AtomicFile;

import java.io.File;
import java.nio.file.Files;

/** Legacy test name; exercises VirtualLocationLink API doubles, not the official production bridge. */
public final class LocationLinkTest {
    private static int assertions;
    private static void check(boolean value, String message) {
        assertions++;
        if (!value) throw new AssertionError(message);
    }
    private static Location fix(String provider, long elapsed) {
        Location l = new Location(provider);
        l.elapsed = elapsed; l.unix = 1_700_000_000_000L;
        l.lat = 12.5; l.lon = -45.25; l.accuracy = 1000;
        return l;
    }
    public static void main(String[] args) throws Exception {
        File home = Files.createTempDirectory("idroid-location-control-").toFile();
        File file = new File(home, VirtualLocationLink.SNAPSHOT_NAME);
        Application app = new Application(); app.files = home;
        Activity activity = new Activity(app);
        Files.write(file.toPath(), new byte[]{1});
        VirtualLocationLink link = new VirtualLocationLink(activity, home);
        try {
            check(!file.exists(), "constructor removes previous-session data");
            check(app.callbacks.size() == 1, "independent lifecycle observer");
            link.start(false); app.resume(activity);
            check(link.status() == VirtualLocationLink.Status.DISABLED && app.manager.registrations == 0,
                    "default no opt-in never registers");
            link.start(true);
            check(link.status() == VirtualLocationLink.Status.PERMISSION_REQUIRED && !file.exists(), "permission required");
            app.coarse = true;
            link.start(true);
            check(app.manager.registrations == 1 && app.manager.listeners.size() == 1, "coarse only network subscription");
            LocationListener old = app.manager.listeners.get(0);
            old.onLocationChanged(fix("network", SystemClock.now - 1_000_000_000L));
            check(link.status() == VirtualLocationLink.Status.HOST_FIX_READY && file.length() == 80, "real callback publishes");
            LocationSnapshot s = LocationSnapshot.decode(Files.readAllBytes(file.toPath()), SystemClock.now, 7);
            check(s.coarse && s.provider == LocationSnapshot.NETWORK, "coarse flag and accuracy not promoted");
            old.onLocationChanged(fix("network", SystemClock.now - 2_000_000_000L));
            check(LocationSnapshot.decode(Files.readAllBytes(file.toPath()), SystemClock.now, 7).sampleElapsedNs
                    == s.sampleElapsedNs, "older provider sample does not overwrite newer one");
            Location mock = fix("network", SystemClock.now); mock.mock = true;
            old.onLocationChanged(mock);
            check(link.status() == VirtualLocationLink.Status.MOCK_REJECTED && !file.exists(), "mock never published");
            Location missing = fix("network", SystemClock.now); missing.hasAccuracy = false;
            old.onLocationChanged(missing);
            check(link.status() == VirtualLocationLink.Status.INVALID_FIX && !file.exists(), "missing accuracy not invented");
            old.onLocationChanged(fix("network", SystemClock.now - LocationSnapshot.MAX_AGE_NS));
            check(link.status() == VirtualLocationLink.Status.INVALID_FIX && !file.exists(), "old callback sample rejected");
            old.onLocationChanged(fix("network", SystemClock.now));
            SystemClock.now += LocationSnapshot.MAX_AGE_NS;
            check(link.status() == VirtualLocationLink.Status.WAITING_FOR_FIX, "status expires before watchdog tick");
            Handler.runPending();
            check(!file.exists() && link.status() == VirtualLocationLink.Status.WAITING_FOR_FIX, "watchdog removes expired file");
            old.onLocationChanged(fix("network", SystemClock.now));
            app.pause(activity); // Deliberately do NOT call stop(): independent lifecycle protection.
            check(!file.exists() && app.manager.listeners.isEmpty() && Handler.pending() == 0, "pause releases all data/work");
            int writes = AtomicFile.writes;
            old.onLocationChanged(fix("network", SystemClock.now));
            check(AtomicFile.writes == writes && !file.exists(), "queued pre-pause callback cannot recreate file");
            link.start(true);
            check(link.status() == VirtualLocationLink.Status.FOREGROUND_REQUIRED && app.manager.listeners.isEmpty(),
                    "start while paused only arms foreground request");
            app.resume(activity);
            check(app.manager.listeners.size() == 1, "onResume callback starts armed request");
            int registrations = app.manager.registrations;
            app.resume(activity);
            check(app.manager.registrations == registrations, "duplicate resume notification is idempotent");
            LocationListener current = app.manager.listeners.get(0);
            old.onLocationChanged(fix("network", SystemClock.now));
            check(!file.exists(), "old listener isolated from new session");
            current.onLocationChanged(fix("network", SystemClock.now));
            app.coarse = false; // Runtime permission revoked with a callback still queued.
            current.onLocationChanged(fix("network", SystemClock.now));
            check(link.status() == VirtualLocationLink.Status.PERMISSION_REQUIRED && !file.exists()
                    && app.manager.listeners.isEmpty(), "revocation stops and clears immediately");
            app.fine = true;
            link.start(true);
            check(app.manager.listeners.size() == 1 && app.manager.registrations >= 4, "fine subscribes both providers");
            current = app.manager.listeners.get(0);
            current.onLocationChanged(fix("gps", SystemClock.now));
            check(!LocationSnapshot.decode(Files.readAllBytes(file.toPath()), SystemClock.now, 7).coarse, "fine GPS provenance");
            app.fine = false; app.coarse = true;
            current.onLocationChanged(fix("gps", SystemClock.now));
            check(!file.exists() && app.manager.listeners.size() == 1, "fine-to-coarse transition discards prior GPS");
            old = current; current = app.manager.listeners.get(0);
            old.onLocationChanged(fix("gps", SystemClock.now));
            check(!file.exists(), "revoked-precision listener cannot recreate file");
            current.onLocationChanged(fix("network", SystemClock.now));
            activity.pip = true;
            Handler.runPending();
            check(!file.exists() && app.manager.listeners.isEmpty(), "PiP is not location foreground");
            activity.pip = false;
            app.manager.gps = false; app.manager.network = false;
            link.start(true);
            check(link.status() == VirtualLocationLink.Status.PROVIDERS_DISABLED && !file.exists(), "disabled providers no invented fix");
            app.manager.network = true;
            Handler.runPending();
            check(app.manager.listeners.size() == 1, "provider re-enable recovers while opted in and resumed");
            Settings.Global.boot = -1;
            link.start(true);
            check(link.status() == VirtualLocationLink.Status.CLOCK_UNAVAILABLE && app.manager.listeners.isEmpty(), "missing boot epoch fails closed");
            Settings.Global.boot = 7;
            app.manager.deny = true;
            link.start(true);
            check(link.status() == VirtualLocationLink.Status.PERMISSION_REQUIRED && !file.exists(), "registration security exception fails closed");
            app.manager.deny = false;
            link.start(true); current = app.manager.listeners.get(0);
            current.onLocationChanged(fix("network", SystemClock.now));
            AtomicFile.failRename = true;
            SystemClock.now++;
            current.onLocationChanged(fix("network", SystemClock.now));
            check(link.status() == VirtualLocationLink.Status.STORAGE_ERROR && !file.exists(), "silent AtomicFile rename failure verified and cleared");
            AtomicFile.failRename = false;
            current.onLocationChanged(fix("network", SystemClock.now));
            link.stop(); writes = AtomicFile.writes;
            current.onLocationChanged(fix("network", SystemClock.now));
            Handler.runPending();
            check(link.status() == VirtualLocationLink.Status.STOPPED && !file.exists() && AtomicFile.writes == writes,
                    "explicit stop cannot restart or recreate data");
            link.start(true); current = app.manager.listeners.get(0);
            current.onLocationChanged(fix("network", SystemClock.now));
            app.destroy(activity);
            writes = AtomicFile.writes;
            link.start(true); app.resume(activity); current.onLocationChanged(fix("network", SystemClock.now));
            Handler.runPending();
            check(link.status() == VirtualLocationLink.Status.CLOSED && !file.exists() && AtomicFile.writes == writes,
                    "destroyed/closed link cannot recreate data");
            check(app.callbacks.isEmpty() && app.manager.listeners.isEmpty(), "close removes lifecycle observer");
            boolean rejected = false;
            try { new VirtualLocationLink(app, home); } catch (IllegalArgumentException expected) { rejected = true; }
            check(rejected, "background context rejected");
            rejected = false;
            try { new VirtualLocationLink(activity, home.getParentFile()); }
            catch (IllegalArgumentException expected) { rejected = true; }
            check(rejected, "shared location directory rejected");
        } finally {
            link.close();
            Files.deleteIfExists(new File(file.getPath()+".new").toPath());
            Files.deleteIfExists(file.toPath());
            Files.deleteIfExists(home.toPath());
        }
        System.out.println("LocationLinkTest: " + assertions + " assertions passed (API doubles; not device E2E)");
    }
}
