package dev.selaframe

import android.content.Context
import android.graphics.Typeface
import android.util.AttributeSet
import android.view.View
import android.widget.RadioButton
import android.widget.RadioGroup
import kotlin.math.max

/** Radio buttons in one row of equal widths, or one per row where a label would not fit. */
class SegmentedGroup(context: Context, attrs: AttributeSet?) : RadioGroup(context, attrs) {
    // The checked label is bold, so the selection does not rest on colour. XML cannot express it.
    override fun childDrawableStateChanged(child: View) {
        super.childDrawableStateChanged(child)
        if (child is RadioButton) {
            child.setTypeface(null, if (child.isChecked) Typeface.BOLD else Typeface.NORMAL)
        }
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val free = View.MeasureSpec.UNSPECIFIED
        var widest = 0
        var shown = 0
        for (i in 0 until childCount) {
            val child = getChildAt(i)
            if (child.visibility == View.GONE) continue
            child.measure(free, free)
            widest = max(widest, child.measuredWidth)
            shown++
        }
        val available = View.MeasureSpec.getSize(widthMeasureSpec) - paddingLeft - paddingRight
        val row = widest * shown <= available
        orientation = if (row) HORIZONTAL else VERTICAL
        for (i in 0 until childCount) {
            val params = getChildAt(i).layoutParams as LayoutParams
            params.width = if (row) 0 else LayoutParams.MATCH_PARENT
            params.weight = if (row) 1f else 0f
        }
        super.onMeasure(widthMeasureSpec, heightMeasureSpec)
    }
}
