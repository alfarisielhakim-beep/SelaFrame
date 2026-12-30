package dev.selaframe

import android.app.Activity
import android.graphics.Color
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.View
import android.view.WindowManager
import android.widget.Button
import android.widget.RadioGroup
import android.widget.TextView
import org.json.JSONException
import org.json.JSONObject

/** Developer tools: other modes, an artificial load, the overlay alone, raw numbers. */
class TestActivity : Activity() {
    private val settings by lazy { Settings(this) }
    private val handler = Handler(Looper.getMainLooper())
    private var testShowing = false
    private val endTest = Runnable { stopOverlayTest() }
    private var calibrating = false
    private var calibrationError: String? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setScreen(R.layout.activity_test)
        for ((id, ms) in LOADS) {
            findViewById<TextView>(id).text = getString(R.string.load_option, ms)
        }
        findViewById<RadioGroup>(R.id.load_group).check(R.id.load_0)
        findViewById<RadioGroup>(R.id.mode_group).setOnCheckedChangeListener { _, _ -> refresh() }
        findViewById<Button>(R.id.start).setOnClickListener {
            if (SessionController.isActive) SessionController.dispatch(Event.UserStopped) else start()
        }
        findViewById<Button>(R.id.overlay_test).setOnClickListener { startOverlayTest() }
    }

    override fun onResume() {
        super.onResume()
        checkDevice(this)
        SessionController.listener = ::refresh
        refresh()
    }

    override fun onPause() {
        // Stop and destroy come after this, so nothing calibrates behind another screen.
        cancelCalibration()
        SessionController.listener = null
        super.onPause()
    }

    override fun onDestroy() {
        stopOverlayTest()
        super.onDestroy()
    }

    private fun selectedMode(): Mode =
        when (findViewById<RadioGroup>(R.id.mode_group).checkedRadioButtonId) {
            R.id.mode_mirror -> Mode.MIRROR
            R.id.mode_auto -> Mode.AUTO
            else -> Mode.FRAME_GEN
        }

    private fun refresh() {
        // The accessibility service went away while we were measuring.
        if (calibrating && OverlayService.instance == null) cancelCalibration()
        val active = SessionController.isActive
        val blocked = startBlocked(this).takeIf { !active }
        val idle = !calibrating && !testShowing
        findViewById<RadioGroup>(R.id.mode_group).enableChildren(!calibrating)
        findViewById<RadioGroup>(R.id.load_group).enableChildren(!calibrating)
        // The artificial load belongs to plain mirroring.
        findViewById<View>(R.id.load_section).showIf(selectedMode() == Mode.MIRROR)
        findViewById<Button>(R.id.start).apply {
            setText(if (active) R.string.stop else R.string.start)
            isEnabled = active || (blocked == null && idle)
        }
        findViewById<Button>(R.id.overlay_test).isEnabled =
            !active && idle && OverlayService.instance != null
        findViewById<TextView>(R.id.message).apply {
            text = when {
                calibrating -> getString(R.string.measuring)
                active -> getString(R.string.overlay_test_running)
                blocked != null -> getString(blocked)
                else -> (calibrationError ?: settings.lastError)?.let(::message)
            }
            showIf(text.isNotEmpty())
        }
        val summary = settings.lastSummary
        findViewById<TextView>(R.id.result).text = frameGenResult(summary)
        findViewById<TextView>(R.id.summary).text =
            if (summary.isEmpty()) "" else getString(R.string.raw_numbers, summary)
    }

    /** The numbers on the frame generation of the last session; empty for plain mirroring. */
    private fun frameGenResult(summary: String): String {
        val gen = try {
            JSONObject(summary).optJSONObject("framegen")
        } catch (e: JSONException) {
            null
        } ?: return ""
        val total = gen.optJSONObject("total") ?: return ""
        val late = total.optLong("skippedLate")
        val cut = total.optLong("skippedSceneCut")
        val duplicate = total.optLong("skippedDuplicate")
        val rate = total.optLong("skippedRate")
        val engine = gen.optDouble("ingestMedianMs") + gen.optDouble("generateMedianMs")
        fun ms(value: Double) = if (value.isFinite()) "%.1f".format(value) else "-"
        val text = getString(
            R.string.framegen_result,
            total.optLong("middle"), late + cut + duplicate + rate, late, cut, duplicate, rate,
            ms(engine), ms(gen.optDouble("delayMs")),
        )
        if (gen.isNull("disabledReason")) return text
        return text + "\n" + message(gen.optString("disabledReason"))
    }

    // shortcut: on a first-ever start from here Android asks for notifications after the
    // calibration, not before; move the request here if that ever skews a measurement.
    private fun start() {
        stopOverlayTest()
        calibrationError = null
        val mode = selectedMode()
        val checked = findViewById<RadioGroup>(R.id.load_group).checkedRadioButtonId
        val loadMs = LOADS.firstOrNull { it.first == checked }?.second ?: 0
        if (loadMs == 0 || mode != Mode.MIRROR) {
            startActivity(StartActivity.testIntent(this, mode, Load()))
            return
        }
        // Measured before the consent dialog brings the game up, on a screen that stays static.
        calibrating = true
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        refresh()
        NativeEngine.calibrate(loadMs) { iterations, idleMs, error ->
            endCalibration()
            if (error != null) {
                calibrationError = error
            } else {
                startActivity(
                    StartActivity.testIntent(this, mode, Load(loadMs, iterations, idleMs)),
                )
            }
            refresh()
        }
    }

    private fun cancelCalibration() {
        if (!calibrating) return
        NativeEngine.cancelCalibration()
        endCalibration()
        refresh()
    }

    private fun endCalibration() {
        calibrating = false
        window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
    }

    private fun startOverlayTest() {
        val overlay = OverlayService.instance ?: return
        if (SessionController.isActive) return
        overlay.show { surface ->
            if (surface != null && surface.isValid) {
                val canvas = surface.lockCanvas(null)
                canvas.drawColor(Color.MAGENTA)
                surface.unlockCanvasAndPost(canvas)
            }
        }
        testShowing = true
        handler.postDelayed(endTest, TEST_MS)
        refresh()
    }

    private fun stopOverlayTest() {
        if (!testShowing) return
        testShowing = false
        handler.removeCallbacks(endTest)
        OverlayService.instance?.hide()
        refresh()
    }

    private companion object {
        const val TEST_MS = 5_000L
        val LOADS = listOf(R.id.load_0 to 0, R.id.load_4 to 4, R.id.load_8 to 8, R.id.load_12 to 12)
    }
}
