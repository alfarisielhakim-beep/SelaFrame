package dev.selaframe

import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt

enum class Phase { IDLE, RUNNING, HIDDEN, STOPPED }

/** width == 0 means the first size callback has not arrived yet. */
data class SessionState(
    val phase: Phase = Phase.IDLE,
    val width: Int = 0,
    val height: Int = 0,
    val error: String? = null,
) {
    val overlayVisible: Boolean get() = phase == Phase.RUNNING
}

sealed interface Event {
    data class Started(val w: Int, val h: Int) : Event
    data class Resized(val w: Int, val h: Int) : Event
    data class VisibilityChanged(val visible: Boolean) : Event
    data object ProjectionStopped : Event
    data object UserStopped : Event
    data class NativeError(val msg: String) : Event
}

fun reduce(s: SessionState, e: Event): SessionState {
    if (s.phase == Phase.STOPPED && e !is Event.Started) return s
    return when (e) {
        is Event.Started ->
            if (s.phase == Phase.HIDDEN) s.copy(width = e.w, height = e.h)
            else SessionState(Phase.RUNNING, e.w, e.h)
        is Event.Resized -> s.copy(width = e.w, height = e.h)
        is Event.VisibilityChanged -> when {
            !e.visible -> s.copy(phase = Phase.HIDDEN)
            s.phase != Phase.HIDDEN -> s
            // Visible again before any size: keep waiting, the overlay must not appear yet.
            s.width == 0 -> s.copy(phase = Phase.IDLE)
            else -> s.copy(phase = Phase.RUNNING)
        }
        Event.ProjectionStopped, Event.UserStopped -> s.copy(phase = Phase.STOPPED)
        is Event.NativeError -> s.copy(phase = Phase.STOPPED, error = e.msg)
    }
}

/** What a session shows; the values match the native Mode. AUTO: frame gen on and off in turns. */
enum class Mode(val value: Int) { MIRROR(0), FRAME_GEN(1), AUTO(2) }

/**
 * How one session runs. [side]: the short side of the picture, see [captureSize]. [info]: show the
 * dot and the frame rates. [lockFps]: pictures a second to hold in [Mode.FRAME_GEN], 0: twice the
 * game's.
 */
data class Options(
    val mode: Mode = Mode.FRAME_GEN,
    val side: Int = FULL_SIDE,
    val info: Boolean = true,
    val lockFps: Int = 0,
)

/** The restarts a stalled overlay gets, counted anew each time the session shows it. */
class StallRecovery(private val limit: Int = 3) {
    private var used = 0

    fun shown() {
        used = 0
    }

    /** True if the overlay may be restarted once more; false: give up. */
    fun tryRestart(): Boolean {
        if (used >= limit) return false
        used++
        return true
    }
}

/** The short side of the picture unless another is asked for. */
const val FULL_SIDE = 720

/** Short side at most [limit], same aspect ratio, both sides even, never enlarged. */
fun captureSize(contentW: Int, contentH: Int, limit: Int = FULL_SIDE): Pair<Int, Int> {
    val short = min(contentW, contentH)
    val scale = if (short > limit) limit.toDouble() / short else 1.0
    fun even(v: Int) = max(2, (v * scale).roundToInt() / 2 * 2)
    return even(contentW) to even(contentH)
}
