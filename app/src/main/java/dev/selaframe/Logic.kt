package dev.selaframe

import kotlin.math.abs
import kotlin.math.roundToInt

/** Short sides of the generated picture offered on the main screen. */
val SIDES = listOf(360, 432, 540, 720, 1080)
const val DEFAULT_SIDE = 432

fun validSide(stored: Int): Int = if (stored in SIDES) stored else DEFAULT_SIDE

/** The locked rates a display of [maxRefresh] Hz can show evenly, with 2% of slack. */
fun lockChoices(maxRefresh: Float): List<Int> = listOf(60, 40).filter { target ->
    val multiple = (maxRefresh / target).roundToInt() * target
    multiple > 0 && abs(maxRefresh - multiple) <= 0.02f * multiple
}

/** 0, which is x2, if [stored] is not one of [choices]. */
fun validLock(stored: Int, choices: List<Int>): Int = if (stored in choices) stored else 0

/** Share of a locked session's slots that got a new picture, rounded down; null without slots. */
fun lockHeldPercent(real: Long, middle: Long, held: Long): Int? {
    val slots = real + middle + held
    return if (slots > 0) ((real + middle) * 100 / slots).toInt() else null
}

/** The line under the resolution choice. Format it with [screenShort]. */
fun resolutionHint(side: Int, screenShort: Int): Int = when {
    side > screenShort -> R.string.resolution_same
    side >= 1080 -> R.string.resolution_heavy
    else -> R.string.resolution_hint
}

/** Text and format argument for an error or reason code, from native code or from Kotlin. */
fun messageFor(code: String): Pair<Int, String> {
    val name = code.substringBefore(": ")
    val detail = code.substringAfter(": ", "")
    val known = if (detail.isEmpty()) {
        when (name) {
            "too_late" -> R.string.error_too_late
            "no_display_timing" -> R.string.error_no_display_timing
            "whole_screen" -> R.string.error_whole_screen
            "no_vulkan" -> R.string.error_no_vulkan
            "service_off" -> R.string.error_service_off
            "consent_invalid" -> R.string.error_consent
            "overlay_stalled" -> R.string.error_stalled
            else -> null
        }
    } else {
        when (name) {
            "engine_failed" -> R.string.error_engine_failed
            "missing_extension" -> R.string.error_missing_extension
            "capture_failed" -> R.string.error_capture
            "overlay_failed" -> R.string.error_overlay
            else -> null
        }
    }
    return if (known != null) known to detail else R.string.error_technical to code
}
