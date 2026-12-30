package dev.selaframe

import android.Manifest
import android.app.Activity
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.media.projection.MediaProjectionManager
import android.os.Bundle

/**
 * The one way a session starts, from a screen or the tile: notification permission, Android's
 * consent dialog, the capture service. It has no picture of its own.
 */
class StartActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        // Recreated, as by a rotation: a dialog is still open and its result comes here.
        if (savedInstanceState != null) return
        if (SessionController.isActive) return finish()
        if (!canStart(this)) {
            // Into the app's own task, not this one that stays out of recents.
            startActivity(
                Intent(this, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK),
            )
            return finish()
        }
        if (checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), REQUEST_NOTIFICATIONS)
        } else {
            requestConsent()
        }
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, grantResults: IntArray) {
        // Empty: the request was interrupted. A refusal still starts; the app and tile can stop.
        if (grantResults.isEmpty()) finish() else requestConsent()
    }

    private fun requestConsent() {
        val manager = getSystemService(MediaProjectionManager::class.java)
        startActivityForResult(manager.createScreenCaptureIntent(), REQUEST_CAPTURE)
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        if (requestCode == REQUEST_CAPTURE && resultCode == RESULT_OK && data != null) {
            val load = Load(
                intent.getIntExtra(EXTRA_LOAD_MS, 0),
                intent.getIntExtra(EXTRA_ITERATIONS, 0),
                intent.getDoubleExtra(EXTRA_IDLE_MS, 0.0),
            )
            startForegroundService(
                CaptureService.startIntent(this, resultCode, data, load, options()),
            )
        }
        finish()
    }

    /** The saved settings, in another mode only when the test tools asked for it. */
    private fun options(): Options {
        val settings = Settings(this)
        val asked = intent.getIntExtra(EXTRA_MODE, Mode.FRAME_GEN.value)
        val mode = Mode.entries.firstOrNull { it.value == asked } ?: Mode.FRAME_GEN
        return Options(
            mode,
            if (mode == Mode.MIRROR) FULL_SIDE else settings.side,
            // The comparison is useless without its dot.
            settings.info || mode == Mode.AUTO,
            validLock(settings.lockFps, lockChoices(maxRefresh(this))),
        )
    }

    companion object {
        private const val REQUEST_CAPTURE = 1
        private const val REQUEST_NOTIFICATIONS = 2
        private const val EXTRA_MODE = "mode"
        private const val EXTRA_LOAD_MS = "loadMs"
        private const val EXTRA_ITERATIONS = "iterations"
        private const val EXTRA_IDLE_MS = "idleMs"

        /** For the test tools; an intent without extras starts an ordinary session. */
        fun testIntent(context: Context, mode: Mode, load: Load): Intent =
            Intent(context, StartActivity::class.java)
                .putExtra(EXTRA_MODE, mode.value)
                .putExtra(EXTRA_LOAD_MS, load.ms)
                .putExtra(EXTRA_ITERATIONS, load.iterations)
                .putExtra(EXTRA_IDLE_MS, load.idleMs)
    }
}
