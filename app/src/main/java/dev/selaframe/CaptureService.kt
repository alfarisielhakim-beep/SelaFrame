package dev.selaframe

import android.app.Activity
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ServiceInfo
import android.hardware.display.DisplayManager
import android.hardware.display.VirtualDisplay
import android.media.projection.MediaProjection
import android.media.projection.MediaProjectionManager
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.util.Log
import android.view.Surface

/** The artificial GPU load of one session, calibrated before consent; iterations 0 means none. */
data class Load(val ms: Int = 0, val iterations: Int = 0, val idleMs: Double = 0.0)

class CaptureService : Service() {
    private val main = Handler(Looper.getMainLooper())
    private var session: CaptureSession? = null

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent?.action == ACTION_STOP) {
            if (SessionController.isActive) SessionController.dispatch(Event.UserStopped) else stopSelf()
            return START_NOT_STICKY
        }
        val code = intent?.getIntExtra(EXTRA_CODE, Activity.RESULT_CANCELED)
        val data = intent?.getParcelableExtra(EXTRA_DATA, Intent::class.java)
        if (code != Activity.RESULT_OK || data == null || SessionController.isActive) {
            if (!SessionController.isActive) stopSelf()
            return START_NOT_STICKY
        }
        val s = CaptureSession()
        session = s
        SessionController.begin(s::release)
        Settings(this).saveResult("", null)
        SessionTile.refresh()
        try {
            startForeground(
                NOTIFICATION_ID, notification(), ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION,
            )
            val load = Load(
                intent.getIntExtra(EXTRA_LOAD_MS, 0),
                intent.getIntExtra(EXTRA_ITERATIONS, 0),
                intent.getDoubleExtra(EXTRA_IDLE_MS, 0.0),
            )
            val mode = intent.getIntExtra(EXTRA_MODE, Mode.FRAME_GEN.value)
            val options = Options(
                Mode.entries.firstOrNull { it.value == mode } ?: Mode.FRAME_GEN,
                intent.getIntExtra(EXTRA_SIDE, FULL_SIDE),
                intent.getBooleanExtra(EXTRA_INFO, true),
                intent.getIntExtra(EXTRA_LOCK_FPS, 0),
            )
            s.start(code, data, load, options)
        } catch (e: RuntimeException) {
            SessionController.dispatch(Event.NativeError("capture_failed: ${e.message}"))
        }
        return START_NOT_STICKY
    }

    override fun onDestroy() {
        if (session?.released == false) SessionController.dispatch(Event.ProjectionStopped)
        super.onDestroy()
    }

    private fun notification(): Notification {
        getSystemService(NotificationManager::class.java).createNotificationChannel(
            NotificationChannel(
                CHANNEL_ID, getString(R.string.channel_name), NotificationManager.IMPORTANCE_LOW,
            ),
        )
        val stop = PendingIntent.getService(
            this, 0,
            Intent(this, CaptureService::class.java).setAction(ACTION_STOP),
            PendingIntent.FLAG_IMMUTABLE,
        )
        return Notification.Builder(this, CHANNEL_ID)
            .setSmallIcon(R.drawable.ic_mark)
            .setContentTitle(getString(R.string.notification_title))
            .setContentText(getString(R.string.notification_text))
            .setOngoing(true)
            .setForegroundServiceBehavior(Notification.FOREGROUND_SERVICE_IMMEDIATE)
            .addAction(Notification.Action.Builder(null, getString(R.string.stop), stop).build())
            .build()
    }

    /** Everything one consent owns. [release] runs once; late callbacks check [released]. */
    private inner class CaptureSession {
        var released = false
            private set
        private var projection: MediaProjection? = null
        private var display: VirtualDisplay? = null
        private var nativeStarted = false
        private var receiverRegistered = false
        private var width = 0
        private var height = 0
        private var sized = false
        private var side = FULL_SIDE
        private val stalls = StallRecovery()

        private val callback = object : MediaProjection.Callback() {
            override fun onStop() = send(Event.ProjectionStopped)

            override fun onCapturedContentResize(width: Int, height: Int) = onContentSize(width, height)

            override fun onCapturedContentVisibilityChanged(isVisible: Boolean) =
                send(Event.VisibilityChanged(isVisible))
        }

        // Android 14 does not always stop the projection when the screen locks.
        private val screenOff = object : BroadcastReceiver() {
            override fun onReceive(context: Context?, intent: Intent?) = send(Event.ProjectionStopped)
        }

        fun start(code: Int, data: Intent, load: Load, options: Options) {
            side = options.side
            val p = getSystemService(MediaProjectionManager::class.java).getMediaProjection(code, data)
                ?: return send(Event.NativeError("consent_invalid"))
            projection = p
            p.registerCallback(callback, main)
            registerReceiver(screenOff, IntentFilter(Intent.ACTION_SCREEN_OFF), RECEIVER_NOT_EXPORTED)
            receiverRegistered = true

            // A placeholder until the first size callback reports the captured app's size.
            val metrics = resources.displayMetrics
            val (w, h) = captureSize(metrics.widthPixels, metrics.heightPixels, side)
            width = w
            height = h
            NativeEngine.onError = { message -> main.post { send(Event.NativeError(message)) } }
            NativeEngine.onStall = { main.post { onStall() } }
            nativeStarted = true
            val input: Surface =
                NativeEngine.start(
                    w, h, load.ms, load.iterations, load.idleMs, options.mode.value, options.info,
                    options.lockFps,
                ) ?: return send(Event.NativeError(NativeEngine.lastError()))
            display = p.createVirtualDisplay(
                "selaframe", w, h, resources.configuration.densityDpi,
                DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR, input, null, main,
            )
            input.release()  // the display keeps its own reference
        }

        private fun onContentSize(contentW: Int, contentH: Int) {
            val d = display
            if (released || d == null) return
            val (w, h) = captureSize(contentW, contentH, side)
            if (w != width || h != height) {
                val input = NativeEngine.resize(w, h)
                    ?: return send(Event.NativeError(NativeEngine.lastError()))
                d.resize(w, h, resources.configuration.densityDpi)
                d.surface = input
                input.release()
                width = w
                height = h
            }
            val first = !sized
            sized = true
            send(if (first) Event.Started(w, h) else Event.Resized(w, h))
        }

        // Does what going home and back does: a new input for the capture and a new overlay.
        private fun onStall() {
            val d = display
            if (released || d == null || !SessionController.state.overlayVisible) return
            if (!stalls.tryRestart()) {
                return send(Event.NativeError("overlay_stalled"))
            }
            Log.w("SelaFrame", "overlay stalled: restarting the capture input and the overlay")
            val input = NativeEngine.resize(width, height)
                ?: return send(Event.NativeError(NativeEngine.lastError()))
            d.surface = input
            input.release()
            SessionController.restartOverlay()
        }

        private fun send(event: Event) {
            if (released) return
            val wasVisible = SessionController.state.overlayVisible
            SessionController.dispatch(event)
            if (!wasVisible && SessionController.state.overlayVisible) stalls.shown()
        }

        fun release() {
            if (released) return
            released = true
            NativeEngine.onError = null
            NativeEngine.onStall = null
            OverlayService.instance?.hide()
            if (receiverRegistered) unregisterReceiver(screenOff)
            if (nativeStarted) NativeEngine.setOverlay(null)
            display?.release()
            display = null
            projection?.let {
                it.unregisterCallback(callback)
                it.stop()
            }
            projection = null
            var summary = ""
            if (nativeStarted) {
                summary = NativeEngine.summary()
                // logcat cuts a line near 4000 bytes.
                summary.chunked(LOG_CHUNK).forEach { Log.i("SelaFrame", it) }
                NativeEngine.stop()
            }
            Settings(this@CaptureService).saveResult(summary, SessionController.state.error)
            SessionTile.refresh()
            stopForeground(STOP_FOREGROUND_REMOVE)
            stopSelf()
        }
    }

    companion object {
        private const val ACTION_STOP = "dev.selaframe.STOP"
        private const val EXTRA_CODE = "code"
        private const val EXTRA_DATA = "data"
        private const val EXTRA_LOAD_MS = "loadMs"
        private const val EXTRA_ITERATIONS = "iterations"
        private const val EXTRA_IDLE_MS = "idleMs"
        private const val EXTRA_MODE = "mode"
        private const val EXTRA_SIDE = "side"
        private const val EXTRA_INFO = "info"
        private const val EXTRA_LOCK_FPS = "lockFps"
        private const val LOG_CHUNK = 3500
        private const val CHANNEL_ID = "capture"
        private const val NOTIFICATION_ID = 1

        /** Call only with a fresh, granted consent result. */
        fun startIntent(
            context: Context, code: Int, data: Intent, load: Load, options: Options,
        ): Intent =
            Intent(context, CaptureService::class.java)
                .putExtra(EXTRA_CODE, code)
                .putExtra(EXTRA_DATA, data)
                .putExtra(EXTRA_LOAD_MS, load.ms)
                .putExtra(EXTRA_ITERATIONS, load.iterations)
                .putExtra(EXTRA_IDLE_MS, load.idleMs)
                .putExtra(EXTRA_MODE, options.mode.value)
                .putExtra(EXTRA_SIDE, options.side)
                .putExtra(EXTRA_INFO, options.info)
                .putExtra(EXTRA_LOCK_FPS, options.lockFps)
    }
}
