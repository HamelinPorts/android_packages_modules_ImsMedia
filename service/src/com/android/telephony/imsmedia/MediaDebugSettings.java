package com.android.telephony.imsmedia;

import android.content.Context;
import android.os.Build;
import android.provider.Settings;

/** Packet diagnostics are sampled at audio open, without restarting either service. */
final class MediaDebugSettings {
    private MediaDebugSettings() {}

    static void apply(Context context) {
        boolean enabled = Build.IS_DEBUGGABLE && Settings.Global.getInt(
                context.getContentResolver(), "hamelinports_imsmedia_debug", 0) == 1;
        // ConfigPreference: RTP, payload and jitter buffer. Socket dumps stay off.
        JNIImsMediaService.setLogMode(2, enabled ? (1 << 4 | 1 << 5 | 1 << 6) : 0);
        android.util.Log.i("HamelinPortsIms", "Media packet diagnostics=" + enabled);
    }

    static void disable() {
        try {
            JNIImsMediaService.setLogMode(2, 0);
        } catch (RuntimeException | LinkageError exception) {
            android.util.Log.w("HamelinPortsIms", "Media packet diagnostics unavailable");
        }
    }
}
