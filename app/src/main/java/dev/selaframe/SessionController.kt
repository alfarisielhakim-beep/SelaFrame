package dev.selaframe

import android.os.Handler
import android.os.Looper
import android.util.Log

/**
 * The only owner of [SessionState]. Events are applied on the main thread, and the overlay and
 * the capture resources follow the resulting state.
 */
object SessionController {
    private const val TAG = "SelaFrame"
    private val main = Handler(Looper.getMainLooper())

    var state = SessionState()
        private set

    /** UI refresh hook, called on the main thread. */
    var listener: (() -> Unit)? = null

    /** Non-null while a session holds resources. */
    private var release: (() -> Unit)? = null

    val isActive: Boolean get() = release != null

    fun begin(release: () -> Unit) {
        check(this.release == null)
        this.release = release
        state = SessionState()
        notifyChanged()
    }

    fun dispatch(event: Event) {
        if (Looper.myLooper() != Looper.getMainLooper()) {
            main.post { dispatch(event) }
            return
        }
        val wasVisible = state.overlayVisible
        state = reduce(state, event)
        Log.i(TAG, "phase=${state.phase.ordinal} size=${state.width}x${state.height}")
        if (wasVisible && !state.overlayVisible) OverlayService.instance?.hide()
        if (!wasVisible && state.overlayVisible) showOverlay()
        if (state.phase == Phase.STOPPED) {
            // Cleared before the call so that nothing can run it twice.
            val r = release
            release = null
            r?.invoke()
        }
        notifyChanged()
    }

    fun notifyChanged() {
        listener?.invoke()
    }

    /** Replaces a visible overlay with a new one, as hiding and showing the session does. */
    fun restartOverlay() {
        if (state.overlayVisible) showOverlay()
    }

    private fun showOverlay() {
        val overlay = OverlayService.instance
        if (overlay == null) {
            dispatch(Event.NativeError("service_off"))
            return
        }
        try {
            overlay.show { NativeEngine.setOverlay(it) }
        } catch (e: RuntimeException) {
            dispatch(Event.NativeError("overlay_failed: ${e.message}"))
        }
    }
}
