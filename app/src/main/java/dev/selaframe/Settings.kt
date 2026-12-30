package dev.selaframe

import android.content.Context
import org.json.JSONException
import org.json.JSONObject

class Settings(context: Context) {
    private val prefs = context.getSharedPreferences("settings", Context.MODE_PRIVATE)

    var side: Int
        get() = validSide(prefs.getInt("side", DEFAULT_SIDE))
        set(value) = prefs.edit().putInt("side", value).apply()

    /** 0: x2. Read it through [validLock]: the display decides which locks exist. */
    var lockFps: Int
        get() = prefs.getInt("lockFps", 0)
        set(value) = prefs.edit().putInt("lockFps", value).apply()

    var info: Boolean
        get() = prefs.getBoolean("info", true)
        set(value) = prefs.edit().putBoolean("info", value).apply()

    var riskAccepted: Boolean
        get() = prefs.getBoolean("riskAccepted", false)
        set(value) = prefs.edit().putBoolean("riskAccepted", value).apply()

    var introDone: Boolean
        get() = prefs.getBoolean("introDone", false)
        set(value) = prefs.edit().putBoolean("introDone", value).apply()

    /** [NativeEngine.deviceInfo] of this phone; empty while unknown. */
    var deviceInfo: String
        get() = prefs.getString("deviceInfo", null).orEmpty()
        set(value) = prefs.edit().putString("deviceInfo", value).apply()

    /** A reason code; null while the phone is not known to be unsupported. */
    val unsupportedReason: String?
        get() = try {
            val device = JSONObject(deviceInfo)
            if (device.optBoolean("supported", true)) null else device.optString("reason")
        } catch (e: JSONException) {
            null
        }

    /** Kept on disk so the last session's result outlives the process. */
    val lastSummary: String get() = prefs.getString("lastSummary", null).orEmpty()
    val lastError: String? get() = prefs.getString("lastError", null)

    fun saveResult(summary: String, error: String?) {
        prefs.edit().putString("lastSummary", summary).putString("lastError", error).apply()
    }
}
