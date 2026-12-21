package com.ronova.audio

import android.os.Build
import android.os.Bundle
import io.flutter.embedding.android.FlutterActivity

/**
 * Hosts the Flutter UI on top of the cached engine from [RonovaEngineHolder]. The
 * `com.ronova.audio/native` MethodChannel (scan, album art, hardware analysis, notification and
 * overlay control) is wired up by `NativeChannelRouter` when that engine is created, so it is
 * available even while no Activity exists.
 */
class MainActivity : FlutterActivity() {

    override fun onCreate(savedInstanceState: Bundle?) {
        RonovaEngineHolder.ensure(applicationContext)  // must exist before the delegate looks it up
        super.onCreate(savedInstanceState)
        requestHighestRefreshRate()
    }

    override fun onResume() {
        super.onResume()
        requestHighestRefreshRate()
    }

    override fun getCachedEngineId(): String? = RonovaEngineHolder.ENGINE_ID

    // Keep the engine (and the audio control isolate) alive when the Activity goes away.
    override fun shouldDestroyEngineWithHost(): Boolean = false

    /**
     * Many phones keep apps at 60 Hz unless the app asks for the display's fastest mode. This asks
     * for the highest refresh rate the screen supports at its current resolution (90 / 120 Hz),
     * so scrolling and animations can run at the panel's full speed.
     */
    @Suppress("DEPRECATION")
    private fun requestHighestRefreshRate() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.M) return
        try {
            val display = windowManager.defaultDisplay ?: return
            val current = display.mode
            val best = display.supportedModes
                .filter { it.physicalWidth == current.physicalWidth && it.physicalHeight == current.physicalHeight }
                .maxByOrNull { it.refreshRate } ?: return
            val params = window.attributes
            if (params.preferredDisplayModeId != best.modeId || params.preferredRefreshRate != best.refreshRate) {
                params.preferredDisplayModeId = best.modeId
                params.preferredRefreshRate = best.refreshRate
                window.attributes = params
            }
        } catch (_: Throwable) {
            // Purely a smoothness hint: never let it affect startup.
        }
    }
}
