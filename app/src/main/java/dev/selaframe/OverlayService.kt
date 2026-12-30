package dev.selaframe

import android.accessibilityservice.AccessibilityButtonController
import android.accessibilityservice.AccessibilityService
import android.content.Intent
import android.graphics.PixelFormat
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.WindowManager
import android.view.accessibility.AccessibilityEvent

/** Exists only to own a touch-through TYPE_ACCESSIBILITY_OVERLAY window. Reads nothing. */
class OverlayService : AccessibilityService() {
    private var view: SurfaceView? = null

    override fun onServiceConnected() {
        instance = this
        SessionController.notifyChanged()
        // The user's shortcut in Android's settings, for games that block the notification panel.
        accessibilityButtonController.registerAccessibilityButtonCallback(
            object : AccessibilityButtonController.AccessibilityButtonCallback() {
                override fun onClicked(controller: AccessibilityButtonController) {
                    if (SessionController.isActive) {
                        SessionController.dispatch(Event.UserStopped)
                    } else {
                        startActivity(
                            Intent(this@OverlayService, StartActivity::class.java)
                                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK),
                        )
                    }
                }
            },
        )
    }

    override fun onAccessibilityEvent(event: AccessibilityEvent?) {}

    override fun onInterrupt() {}

    override fun onUnbind(intent: Intent?): Boolean {
        disconnect()
        return super.onUnbind(intent)
    }

    override fun onDestroy() {
        disconnect()
        super.onDestroy()
    }

    /** [onSurface] gets the surface when it is ready or resized, and null when it goes away. */
    fun show(onSurface: (Surface?) -> Unit) {
        hide()
        val surfaceView = SurfaceView(this)
        surfaceView.holder.addCallback(object : SurfaceHolder.Callback {
            override fun surfaceCreated(holder: SurfaceHolder) = onSurface(holder.surface)

            override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) =
                onSurface(holder.surface)

            override fun surfaceDestroyed(holder: SurfaceHolder) = onSurface(null)
        })
        val params = WindowManager.LayoutParams(
            WindowManager.LayoutParams.MATCH_PARENT,
            WindowManager.LayoutParams.MATCH_PARENT,
            WindowManager.LayoutParams.TYPE_ACCESSIBILITY_OVERLAY,
            WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE or
                WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE or
                WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN or
                WindowManager.LayoutParams.FLAG_LAYOUT_NO_LIMITS,
            PixelFormat.TRANSLUCENT,
        )
        params.layoutInDisplayCutoutMode =
            WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
        params.fitInsetsTypes = 0
        params.isFitInsetsIgnoringVisibility = true
        getSystemService(WindowManager::class.java).addView(surfaceView, params)
        view = surfaceView
    }

    /** Safe to call any number of times. surfaceDestroyed runs before this returns. */
    fun hide() {
        val v = view ?: return
        view = null
        getSystemService(WindowManager::class.java).removeViewImmediate(v)
    }

    private fun disconnect() {
        if (instance !== this) return
        if (SessionController.isActive) {
            SessionController.dispatch(Event.NativeError("service_off"))
        }
        hide()
        instance = null
        SessionController.notifyChanged()
    }

    companion object {
        var instance: OverlayService? = null
            private set
    }
}
