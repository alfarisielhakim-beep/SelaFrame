package dev.selaframe

import android.app.Activity
import android.content.Intent
import android.net.Uri
import android.os.Bundle
import android.view.View
import android.widget.Button
import android.widget.TextView
import android.provider.Settings as SystemSettings

/** Three steps: what the app does, the account risk, the accessibility service. */
class IntroActivity : Activity() {
    // shortcut: Back leaves the whole introduction; add an OnBackInvokedCallback for step back.
    private val settings by lazy { Settings(this) }
    private var step = 0
    private var sawServiceOff = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setScreen(R.layout.activity_intro)
        // Closed during the last step: resume there. Opened again from Advanced: start over.
        step = savedInstanceState?.getInt(KEY_STEP)
            ?: if (!settings.introDone && settings.riskAccepted) SERVICE else 0
        sawServiceOff = savedInstanceState?.getBoolean(KEY_SAW_OFF) ?: false
        findViewById<Button>(R.id.next).setOnClickListener { next() }
        findViewById<Button>(R.id.app_info).setOnClickListener {
            startActivity(
                Intent(
                    SystemSettings.ACTION_APPLICATION_DETAILS_SETTINGS,
                    Uri.fromParts("package", packageName, null),
                ),
            )
        }
    }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        outState.putInt(KEY_STEP, step)
        outState.putBoolean(KEY_SAW_OFF, sawServiceOff)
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

    private fun next() {
        if (step < SERVICE) {
            if (step == RISK) settings.riskAccepted = true
            step++
            findViewById<View>(R.id.scroll).scrollTo(0, 0)
            refresh()
        } else if (OverlayService.instance != null || settings.unsupportedReason != null) {
            done()
        } else {
            startActivity(Intent(SystemSettings.ACTION_ACCESSIBILITY_SETTINGS))
        }
    }

    private fun done() {
        if (isFinishing) return
        settings.introDone = true
        // On first start this is the only screen; opened again, Advanced is underneath.
        if (isTaskRoot) startActivity(Intent(this, MainActivity::class.java))
        finish()
    }

    private fun refresh() {
        val serviceOn = OverlayService.instance != null
        val unsupported = settings.unsupportedReason
        for ((index, id) in STEPS.withIndex()) findViewById<View>(id).showIf(index == step)
        findViewById<TextView>(R.id.phone).apply {
            text = when {
                unsupported != null ->
                    getString(R.string.status_unsupported, message(unsupported))
                firstCheckRunning(context) -> getString(R.string.status_checking)
                else -> null
            }
            setTextColor(getColor(if (unsupported != null) R.color.error else R.color.secondary))
            showIf(text.isNotEmpty())
        }
        findViewById<TextView>(R.id.service_state)
            .setText(if (serviceOn) R.string.service_on else R.string.service_off)
        findViewById<Button>(R.id.next).setText(
            when {
                step == 0 -> R.string.see_risk
                step == RISK -> R.string.understand
                serviceOn || unsupported != null -> R.string.finish_intro
                else -> R.string.open_accessibility
            },
        )
        if (step != SERVICE) return
        // Moves on by itself only if the service came on while this step was waiting for it.
        if (!serviceOn) sawServiceOff = true else if (sawServiceOff) done()
    }

    private companion object {
        const val RISK = 1
        const val SERVICE = 2
        const val KEY_STEP = "step"
        const val KEY_SAW_OFF = "sawServiceOff"
        val STEPS = listOf(R.id.step_what, R.id.step_risk, R.id.step_service)
    }
}
