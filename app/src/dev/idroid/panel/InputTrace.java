// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import android.util.Log;

/** Input-path diagnostics: which touch events this view actually sees, and when the
 *  window gains or loses input focus. Phase-2's input investigation logged Android
 *  touches reaching the view only intermittently after the app had been backgrounded
 *  and brought back, while panel-link touches (PanelLink, direct to ikernel) always
 *  worked. Kept at a level that shows in the app's logs. */
final class InputTrace {
    static final String TAG = "iDroidInput";
    // Explicit marker sampled once at resume; no per-touch filesystem access.
    static boolean enabled;

    private InputTrace() {}

    static void touch(int pointers) {
        // Do not format or log on the normal, disabled input path.
        if (enabled) Log.i(TAG, "touch DOWN " + pointers + "p");
    }

    static void focus(boolean has) {
        if (enabled) Log.i(TAG, "window focus " + (has ? "gained" : "lost"));
    }

    static void resumed(boolean enable) {
        enabled = enable;
        if (enabled) Log.i(TAG, "activity resumed");
    }

    static void paused() {
        if (enabled) Log.i(TAG, "activity paused");
    }
}
