package dev.selaframe

import android.app.Activity
import android.content.Intent
import android.os.Bundle
import android.text.Spanned
import android.text.SpannableString
import android.text.style.ForegroundColorSpan
import android.text.style.RelativeSizeSpan
import android.view.View
import android.widget.Button
import android.widget.RadioGroup
import android.widget.Switch
import android.widget.TextView
import org.json.JSONException
import org.json.JSONObject
import android.provider.Settings as SystemSettings

class MainActivity : Activity() {
    private val settings by lazy { Settings(this) }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        if (!settings.introDone) {
            startActivity(Intent(this, IntroActivity::class.java))
            finish()
            return
        }
        setScreen(R.layout.activity_main)
        view<TextView>(R.id.title).text = title()
        view<Button>(R.id.turn_on).setOnClickListener {
            startActivity(Intent(SystemSettings.ACTION_ACCESSIBILITY_SETTINGS))
        }
        view<RadioGroup>(R.id.mode_group).setOnCheckedChangeListener { _, checked ->
            MODES.firstOrNull { it.first == checked }?.let { settings.lockFps = it.second }
            refresh()
        }
        for ((id, side) in SIDE_IDS.zip(SIDES)) {
            view<TextView>(id).text = getString(R.string.resolution_option, side)
        }
        view<RadioGroup>(R.id.side_group).setOnCheckedChangeListener { _, checked ->
            SIDES.getOrNull(SIDE_IDS.indexOf(checked))?.let { settings.side = it }
            refresh()
        }
        view<Switch>(R.id.info).apply {
            isChecked = settings.info
            setOnCheckedChangeListener { _, checked -> settings.info = checked }
        }
        view<Button>(R.id.advanced).setOnClickListener {
            startActivity(Intent(this, AdvancedActivity::class.java))
        }
        view<Button>(R.id.start).setOnClickListener {
            if (SessionController.isActive) SessionController.dispatch(Event.UserStopped)
            else startActivity(Intent(this, StartActivity::class.java))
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

    private fun <T : View> view(id: Int): T = findViewById(id)

    /** The name with a smaller "Beta", which wraps to its own line when large text needs it. */
    private fun title(): CharSequence {
        val name = getString(R.string.app_name)
        val text = SpannableString("$name ${getString(R.string.beta)}")
        for (span in listOf(RelativeSizeSpan(0.6f), ForegroundColorSpan(getColor(R.color.secondary)))) {
            text.setSpan(span, name.length, text.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
        }
        return text
    }

    private fun refresh() {
        val active = SessionController.isActive
        val serviceOn = OverlayService.instance != null
        val unsupported = settings.unsupportedReason

        view<TextView>(R.id.status).apply {
            text = when {
                active && SessionController.state.phase == Phase.IDLE ->
                    getString(R.string.status_starting)
                active -> getString(R.string.status_running)
                unsupported != null ->
                    getString(R.string.status_unsupported, message(unsupported))
                firstCheckRunning(context) -> getString(R.string.status_checking)
                !serviceOn -> getString(R.string.status_service_off)
                else -> getString(R.string.status_ready)
            }
            setTextColor(
                getColor(
                    when {
                        active -> R.color.accent
                        unsupported != null -> R.color.error
                        !serviceOn -> R.color.warning
                        else -> R.color.text
                    },
                ),
            )
        }
        view<View>(R.id.turn_on).showIf(!active && !serviceOn && unsupported == null)
        view<View>(R.id.locked).showIf(active)

        val choices = lockChoices(maxRefresh(this))
        for ((id, lock) in MODES) view<View>(id).showIf(lock == 0 || lock in choices)
        val lock = validLock(settings.lockFps, choices)
        val modes = view<RadioGroup>(R.id.mode_group)
        modes.check(MODES.first { it.second == lock }.first)
        modes.enableChildren(!active)
        view<TextView>(R.id.mode_hint).text =
            if (lock == 0) getString(R.string.mode_x2_hint)
            else getString(R.string.mode_lock_hint, lock)

        val sides = view<RadioGroup>(R.id.side_group)
        sides.check(SIDE_IDS[SIDES.indexOf(settings.side)])
        sides.enableChildren(!active)
        val screen = screenShortSide(this)
        view<TextView>(R.id.side_hint).text =
            getString(resolutionHint(settings.side, screen), screen)
        view<View>(R.id.info).isEnabled = !active

        val blocked = startBlocked(this).takeIf { !active }
        view<TextView>(R.id.blocked).apply {
            text = blocked?.let(::getString)
            showIf(blocked != null)
        }
        view<Button>(R.id.start).apply {
            setText(if (active) R.string.stop else R.string.start)
            isEnabled = blocked == null
        }

        val error = settings.lastError?.takeIf { !active }?.let(::message)
        val result = if (active) null else lastResult()
        show(R.id.error, error)
        show(R.id.result, result)
        view<View>(R.id.card).showIf(error != null || result != null)
    }

    private fun show(id: Int, text: String?) {
        view<TextView>(id).apply {
            this.text = text
            showIf(text != null)
        }
    }

    /** What the last frame gen session did, in everyday words; null after other sessions. */
    private fun lastResult(): String? {
        val gen = try {
            JSONObject(settings.lastSummary).optJSONObject("framegen")
        } catch (e: JSONException) {
            null
        } ?: return null
        val total = gen.optJSONObject("total") ?: return null
        // A missing count would read as 0.
        if (gen.optString("mode") != "framegen" || !total.has("middle")) return null
        val added = total.optLong("middle")
        val lines = mutableListOf(
            resources.getQuantityString(R.plurals.last_frames, added.toInt(), added),
        )
        val lock = gen.optInt("lockFps")
        if (lock > 0 && total.has("real") && gen.has("held")) {
            lockHeldPercent(total.optLong("real"), added, gen.optLong("held"))?.let {
                lines += getString(R.string.lock_held, lock.toString(), it)
            }
        }
        val rests = gen.optInt("rests")
        if (rests > 0) lines += resources.getQuantityString(R.plurals.last_rests, rests, rests)
        if (!gen.isNull("disabledReason")) lines += message(gen.optString("disabledReason"))
        return lines.joinToString("\n")
    }

    private companion object {
        /** Each mode button and the rate it locks, 0 for x2. */
        val MODES = listOf(R.id.mode_x2 to 0, R.id.mode_lock_60 to 60, R.id.mode_lock_40 to 40)

        /** The buttons for [SIDES], in that order. */
        val SIDE_IDS = listOf(
            R.id.side_360, R.id.side_432, R.id.side_540, R.id.side_720, R.id.side_1080,
        )
    }
}
