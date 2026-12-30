package dev.selaframe

import android.os.Handler
import android.os.Looper
import android.view.Surface

/** The native recorder and overlay renderer (app/src/main/cpp). Call from the main thread. */
object NativeEngine {
    /** Errors raised after start(); invoked on the render thread, so it must not block. */
    @Volatile
    var onError: ((String) -> Unit)? = null

    /** The overlay shows nothing although frames arrive; invoked like [onError]. */
    @Volatile
    var onStall: (() -> Unit)? = null

    // Main thread only. A result is delivered only if its id is still the current one.
    private val main = Handler(Looper.getMainLooper())
    private var calibrationId = 0
    private var calibrationResult: ((Int, Double, String?) -> Unit)? = null

    init {
        System.loadLibrary("framegen")
    }

    /**
     * Finds the iteration count for a load of [loadMs] in the background. [onResult] runs on the main
     * thread with the count and the measured idle time, or with an error text. Not after
     * [cancelCalibration].
     */
    fun calibrate(loadMs: Int, onResult: (iterations: Int, idleMs: Double, error: String?) -> Unit) {
        calibrationResult = onResult
        nativeCalibrate(loadMs, ++calibrationId)
    }

    /** Returns once the calibration thread and its Vulkan context are gone. Safe at any time. */
    fun cancelCalibration() {
        calibrationId++
        calibrationResult = null
        nativeCancelCalibration()
    }

    private external fun nativeCalibrate(loadMs: Int, id: Int)

    private external fun nativeCancelCalibration()

    /**
     * Surface to record into, or null (see [lastError]). [iterations] 0 means no load. [mode] is a
     * [Mode.value]; the load applies to plain mirroring only. [info] draws the dot and frame rates.
     * [lockFps]: see [Options].
     */
    external fun start(
        w: Int, h: Int, loadMs: Int, iterations: Int, idleMs: Double, mode: Int, info: Boolean,
        lockFps: Int,
    ): Surface?

    /** With null, returns only after native code has released the previous surface. */
    external fun setOverlay(surface: Surface?)

    external fun resize(w: Int, h: Int): Surface?

    external fun lastError(): String

    /** JSON, numbers and GPU facts only. */
    external fun summary(): String

    external fun stop()

    /**
     * What this phone offers, as JSON: supported (boolean), reason (a code, empty when supported),
     * gpu, vulkan, displayTiming (boolean). Opens Vulkan for a moment: call it off the main thread.
     */
    external fun deviceInfo(): String

    // Called from jni.cpp.
    @JvmStatic
    private fun reportCalibration(id: Int, iterations: Int, idleMs: Double, error: String?) {
        main.post {
            if (id != calibrationId) return@post
            val result = calibrationResult
            calibrationResult = null
            result?.invoke(iterations, idleMs, error)
        }
    }

    @JvmStatic
    private fun reportError(message: String) {
        onError?.invoke(message)
    }

    @JvmStatic
    private fun reportStall() {
        onStall?.invoke()
    }
}
