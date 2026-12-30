package dev.selaframe

import android.app.Activity
import android.content.Context
import android.content.pm.PackageManager
import android.view.View
import android.view.ViewGroup
import android.view.WindowInsets

/** Android 15 draws edge to edge: R.id.root is padded clear of the system bars and cutout. */
fun Activity.setScreen(layout: Int) {
    setContentView(layout)
    findViewById<View>(R.id.root).setOnApplyWindowInsetsListener { view, insets ->
        val bars = insets.getInsets(
            WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout(),
        )
        view.setPadding(bars.left, bars.top, bars.right, bars.bottom)
        WindowInsets.CONSUMED
    }
}

/** An error or reason code in the user's words. */
fun Context.message(code: String): String {
    val (text, detail) = messageFor(code)
    return getString(text, detail)
}

fun Context.versionName(): String =
    packageManager.getPackageInfo(packageName, PackageManager.PackageInfoFlags.of(0))
        .versionName.orEmpty()

fun ViewGroup.enableChildren(enabled: Boolean) {
    for (i in 0 until childCount) getChildAt(i).isEnabled = enabled
}

fun View.showIf(shown: Boolean) {
    visibility = if (shown) View.VISIBLE else View.GONE
}
