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
    static boolean first = true;

    private InputTrace() {}

    static void touch(String action) {
        // Every DOWN: the first one after resume is the one that goes missing.
        Log.i(TAG, "touch " + action);
    }

    static void focus(boolean has) {
        Log.i(TAG, "window focus " + (has ? "gained" : "lost"));
    }

    static void resumed() {
        Log.i(TAG, "activity resumed");
        first = true;
    }

    static void paused() {
        Log.i(TAG, "activity paused");
    }
}
