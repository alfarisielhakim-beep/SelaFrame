package dev.selaframe

import android.app.PendingIntent
import android.content.Intent
import android.service.quicksettings.Tile
import android.service.quicksettings.TileService

/** The Quick Settings tile: starts a session with the saved settings, or stops the running one. */
class SessionTile : TileService() {
    override fun onStartListening() {
        onChange = ::update
        update()
    }

    override fun onStopListening() {
        onChange = null
    }

    override fun onClick() {
        when {
            SessionController.isActive -> SessionController.dispatch(Event.UserStopped)
            // The consent dialog cannot appear over the lock screen.
            isLocked -> unlockAndRun(::open)
            else -> open()
        }
    }

    private fun open() {
        val screen = if (canStart(this)) StartActivity::class.java else MainActivity::class.java
        startActivityAndCollapse(
            PendingIntent.getActivity(
                this, 0,
                Intent(this, screen).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK),
                PendingIntent.FLAG_IMMUTABLE,
            ),
        )
    }

    private fun update() {
        qsTile?.apply {
            state = if (SessionController.isActive) Tile.STATE_ACTIVE else Tile.STATE_INACTIVE
            updateTile()
        }
    }

    companion object {
        private var onChange: (() -> Unit)? = null

        /** A session began or ended. A tile that is not listening reads the state when it does. */
        fun refresh() {
            onChange?.invoke()
        }
    }
}
