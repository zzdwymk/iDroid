#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run pure Java and collector-control-flow tests, without Android or a device.

The tiny generated Android doubles model only the APIs VirtualLocationLink calls. They do not
validate Android platform callback timing, sensor hardware, file modes or guest delivery.
Compile the production sources separately against android.jar as documented.
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

STUBS = {
    "android/Manifest.java": '''package android;
public final class Manifest { public static final class permission {
public static final String ACCESS_FINE_LOCATION="fine", ACCESS_COARSE_LOCATION="coarse"; } }''',
    "android/content/pm/PackageManager.java": '''package android.content.pm;
public final class PackageManager { public static final int PERMISSION_GRANTED=0; }''',
    "android/content/ContentResolver.java": '''package android.content;
public final class ContentResolver {}''',
    "android/content/Context.java": '''package android.content;
import java.io.File;
import android.location.LocationManager;
public class Context {
public boolean fine, coarse; public File files; public LocationManager manager = new LocationManager();
public Context getApplicationContext() { return this; }
public File getFilesDir() { return files; }
public int checkSelfPermission(String permission) { return (permission.equals("fine") ? fine : coarse) ? 0 : -1; }
public <T> T getSystemService(Class<T> type) { return type.cast(manager); }
public ContentResolver getContentResolver() { return new ContentResolver(); }
}''',
    "android/app/Application.java": '''package android.app;
import android.content.Context;
import android.os.Bundle;
import java.util.ArrayList;
public final class Application extends Context {
public interface ActivityLifecycleCallbacks {
void onActivityCreated(Activity a, Bundle b); void onActivityStarted(Activity a);
void onActivityResumed(Activity a); void onActivityPaused(Activity a); void onActivityStopped(Activity a);
void onActivitySaveInstanceState(Activity a, Bundle b); void onActivityDestroyed(Activity a);
}
public final ArrayList<ActivityLifecycleCallbacks> callbacks = new ArrayList<>();
public void registerActivityLifecycleCallbacks(ActivityLifecycleCallbacks c) { callbacks.add(c); }
public void unregisterActivityLifecycleCallbacks(ActivityLifecycleCallbacks c) { callbacks.remove(c); }
public void resume(Activity a) { for (ActivityLifecycleCallbacks c : new ArrayList<>(callbacks)) c.onActivityResumed(a); }
public void pause(Activity a) { for (ActivityLifecycleCallbacks c : new ArrayList<>(callbacks)) c.onActivityPaused(a); }
public void destroy(Activity a) { for (ActivityLifecycleCallbacks c : new ArrayList<>(callbacks)) c.onActivityDestroyed(a); }
}''',
    "android/app/Activity.java": '''package android.app;
import android.content.Context;
public final class Activity extends Context {
public boolean finishing, destroyed, pip; public final Application app;
public Activity(Application app) { this.app=app; }
public Application getApplication() { return app; }
@Override public Context getApplicationContext() { return app; }
@Override public int checkSelfPermission(String permission) { return app.checkSelfPermission(permission); }
public boolean isFinishing() { return finishing; } public boolean isDestroyed() { return destroyed; }
public boolean isInPictureInPictureMode() { return pip; }
}''',
    "android/location/Location.java": '''package android.location;
public final class Location {
public String provider; public long elapsed, unix; public double lat, lon; public float accuracy;
public boolean mock, hasAccuracy=true;
public Location(String provider) { this.provider=provider; }
public String getProvider() { return provider; } public boolean isMock() { return mock; }
public boolean isFromMockProvider() { return mock; } public boolean hasAccuracy() { return hasAccuracy; }
public long getElapsedRealtimeNanos() { return elapsed; } public long getTime() { return unix; }
public double getLatitude() { return lat; } public double getLongitude() { return lon; }
public float getAccuracy() { return accuracy; }
}''',
    "android/location/LocationListener.java": '''package android.location;
import android.os.Bundle;
public interface LocationListener {
void onLocationChanged(Location location); void onProviderDisabled(String provider);
void onProviderEnabled(String provider); void onStatusChanged(String provider, int status, Bundle extras);
}''',
    "android/location/LocationManager.java": '''package android.location;
import android.os.Looper;
import java.util.ArrayList;
public final class LocationManager {
public static final String GPS_PROVIDER="gps", NETWORK_PROVIDER="network";
public boolean gps=true, network=true, deny; public int registrations;
public final ArrayList<LocationListener> listeners = new ArrayList<>();
public boolean isProviderEnabled(String provider) { return provider.equals("gps") ? gps : network; }
public void requestLocationUpdates(String provider, long time, float distance, LocationListener listener, Looper looper) {
if (deny) throw new SecurityException("test revocation");
registrations++; if (!listeners.contains(listener)) listeners.add(listener);
}
public void removeUpdates(LocationListener listener) { listeners.remove(listener); }
}''',
    "android/os/Bundle.java": '''package android.os;
public final class Bundle {}''',
    "android/os/Build.java": '''package android.os;
public final class Build { public static final class VERSION { public static int SDK_INT=36; } }''',
    "android/os/Looper.java": '''package android.os;
public final class Looper { private static final Looper MAIN=new Looper();
public static Looper getMainLooper() { return MAIN; } public static Looper myLooper() { return MAIN; } }''',
    "android/os/Handler.java": '''package android.os;
import java.util.ArrayList;
public final class Handler {
private static final ArrayList<Runnable> queue=new ArrayList<>(); public Handler(Looper looper) {}
public void removeCallbacks(Runnable runnable) { queue.removeIf(r -> r == runnable); }
public boolean postDelayed(Runnable runnable, long delay) { queue.add(runnable); return true; }
public static void runPending() { ArrayList<Runnable> pending=new ArrayList<>(queue); queue.clear();
for (Runnable r : pending) r.run(); }
public static int pending() { return queue.size(); }
}''',
    "android/os/SystemClock.java": '''package android.os;
public final class SystemClock { public static long now=20_000_000_000L;
public static long elapsedRealtimeNanos() { return now; } }''',
    "android/provider/Settings.java": '''package android.provider;
import android.content.ContentResolver;
public final class Settings { public static final class Global {
public static final String BOOT_COUNT="boot_count"; public static int boot=7;
public static int getInt(ContentResolver resolver, String key, int fallback) { return boot; } } }''',
    "android/system/ErrnoException.java": '''package android.system;
public final class ErrnoException extends Exception { private static final long serialVersionUID=1L; }''',
    "android/system/Os.java": '''package android.system;
import java.io.FileDescriptor;
public final class Os { public static void fchmod(FileDescriptor fd, int mode) throws ErrnoException {} }''',
    "android/util/Log.java": '''package android.util;
public final class Log { public static int w(String tag, String message) { return 0; } }''',
    "android/util/AtomicFile.java": '''package android.util;
import java.io.File;
import java.io.FileOutputStream;
import java.io.FileInputStream;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
public final class AtomicFile {
public static int writes; public static boolean failRename; private final File file, temp;
public AtomicFile(File file) { this.file=file; temp=new File(file.getPath()+".new"); }
public void delete() { file.delete(); temp.delete(); }
public FileOutputStream startWrite() throws IOException { writes++; return new FileOutputStream(temp); }
public FileInputStream openRead() throws IOException { return new FileInputStream(file); }
public void finishWrite(FileOutputStream stream) { try { stream.close(); if (failRename) return;
Files.move(temp.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING); }
catch (IOException e) { throw new IllegalStateException(e); } }
public void failWrite(FileOutputStream stream) { try { stream.close(); } catch (IOException ignored) {} temp.delete(); }
}''',
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--javac", default="javac")
    parser.add_argument("--java", default="java")
    parser.add_argument("--work-dir", type=Path, help="Parent directory for temporary test outputs")
    args = parser.parse_args()
    if args.work_dir is not None:
        args.work_dir.mkdir(parents=True, exist_ok=True)
    root = Path(__file__).resolve().parents[3]
    app = root / "app/src/dev/idroid/panel"
    with tempfile.TemporaryDirectory(prefix="idroid-location-java-", dir=args.work_dir) as temp:
        base = Path(temp)
        sources = []
        for name, text in STUBS.items():
            source = base / name
            source.parent.mkdir(parents=True, exist_ok=True)
            source.write_text("// SPDX-License-Identifier: GPL-3.0-or-later\n" + text + "\n", encoding="utf-8")
            sources.append(str(source))
        sources += [str(app / "LocationSnapshot.java"), str(app / "VirtualLocationLink.java"),
                    str(Path(__file__).with_name("LocationSnapshotTest.java")),
                    str(Path(__file__).with_name("LocationLinkTest.java"))]
        classes = base / "classes"
        classes.mkdir()
        subprocess.run([args.javac, "--release", "8", "-Xlint:all", "-d", str(classes), *sources], check=True)
        for test in ["LocationSnapshotTest", "LocationLinkTest"]:
            subprocess.run([args.java, "-cp", str(classes), "dev.idroid.panel." + test], check=True)


if __name__ == "__main__":
    main()
