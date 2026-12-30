package dev.selaframe

import android.app.Activity
import android.content.ActivityNotFoundException
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.widget.Button
import android.widget.TextView

/** Shows the whole report before anything is copied. Nothing is sent from here. */
class ReportActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setScreen(R.layout.activity_report)
        // Android shows its own "copied" notice.
        findViewById<Button>(R.id.copy).setOnClickListener {
            getSystemService(ClipboardManager::class.java).setPrimaryClip(
                ClipData.newPlainText(
                    getString(R.string.app_name), findViewById<TextView>(R.id.body).text,
                ),
            )
        }
        val url = getString(R.string.issues_url)
        findViewById<Button>(R.id.github).apply {
            showIf(url.isNotEmpty())
            setOnClickListener {
                try {
                    startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(url)))
                } catch (e: ActivityNotFoundException) {
                    setText(R.string.no_browser)
                    isEnabled = false
                }
            }
        }
    }

    override fun onResume() {
        super.onResume()
        checkDevice(this)
        SessionController.listener = ::refresh
        refresh()
    }

    override fun onPause() {
        SessionController.listener = null
        super.onPause()
    }

    private fun refresh() {
        val settings = Settings(this)
        val refreshRate = maxRefresh(this)
        findViewById<TextView>(R.id.body).text = getString(
            R.string.report_body,
            versionName(), Build.MANUFACTURER, Build.MODEL,
            Build.VERSION.RELEASE, Build.VERSION.SDK_INT,
            screenShortSide(this), refreshRate,
            settings.deviceInfo.ifEmpty { "-" },
            settings.side, validLock(settings.lockFps, lockChoices(refreshRate)), settings.info,
            settings.lastError ?: "-",
            settings.lastSummary.ifEmpty { "-" },
        )
    }
}
