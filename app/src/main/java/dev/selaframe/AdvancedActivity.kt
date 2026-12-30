package dev.selaframe

import android.app.Activity
import android.content.Intent
import android.os.Bundle
import android.provider.Settings
import android.widget.Button
import android.widget.TextView

class AdvancedActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setScreen(R.layout.activity_advanced)
        open(R.id.report, ReportActivity::class.java)
        open(R.id.test, TestActivity::class.java)
        open(R.id.intro, IntroActivity::class.java)
        findViewById<Button>(R.id.shortcut).setOnClickListener {
            startActivity(Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS))
        }
        findViewById<TextView>(R.id.version).text = getString(R.string.version, versionName())
    }

    private fun open(button: Int, screen: Class<out Activity>) {
        findViewById<Button>(button).setOnClickListener { startActivity(Intent(this, screen)) }
    }
}
