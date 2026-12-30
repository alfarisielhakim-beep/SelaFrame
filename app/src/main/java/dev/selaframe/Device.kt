package dev.selaframe

import android.content.Context
import android.hardware.display.DisplayManager
import android.os.Handler
import android.os.Looper
import android.view.Display
import android.view.WindowManager
import kotlin.concurrent.thread
import kotlin.math.min

private var deviceAsked = false
private var deviceChecking = false

/** Once per process, off the main thread; the screen's listener hears of the answer. */
fun checkDevice(context: Context) {
    if (deviceAsked) return
    deviceAsked = true
    deviceChecking = true
    val settings = Settings(context.applicationContext)
    thread {
        val info = try {
            NativeEngine.deviceInfo()
        } catch (e: UnsatisfiedLinkError) {
            ""  // a native library without the check: the phone counts as supported
        }
        Handler(Looper.getMainLooper()).post {
            settings.deviceInfo = info
            deviceChecking = false
            SessionController.notifyChanged()
        }
    }
}

/** True until this phone has been checked for the first time. */
fun firstCheckRunning(context: Context): Boolean =
    deviceChecking && Settings(context).deviceInfo.isEmpty()

/** Why Start is off, as a string resource, or null. */
fun startBlocked(context: Context): Int? = when {
    Settings(context).unsupportedReason != null -> R.string.blocked_unsupported
    firstCheckRunning(context) -> R.string.blocked_checking
    OverlayService.instance == null -> R.string.blocked_service
    else -> null
}

/** False: the main screen has something to show before a session can start. */
fun canStart(context: Context): Boolean =
    Settings(context).riskAccepted && startBlocked(context) == null

fun maxRefresh(context: Context): Float = context.getSystemService(DisplayManager::class.java)
    .getDisplay(Display.DEFAULT_DISPLAY).supportedModes.maxOf { it.refreshRate }

/** In pixels. Needs an activity context. */
fun screenShortSide(context: Context): Int =
    context.getSystemService(WindowManager::class.java).maximumWindowMetrics.bounds
        .let { min(it.width(), it.height()) }
