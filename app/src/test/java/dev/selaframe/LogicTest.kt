package dev.selaframe

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class LogicTest {
    @Test
    fun locksAreTheOnesTheDisplayShowsEvenly() {
        assertEquals(listOf(60, 40), lockChoices(120f))
        assertEquals(listOf(60, 40), lockChoices(119.88f))
        assertEquals(listOf(60), lockChoices(60f))
        assertEquals(emptyList<Int>(), lockChoices(90f))
        assertEquals(emptyList<Int>(), lockChoices(144f))
        assertEquals(emptyList<Int>(), lockChoices(0f))
    }

    @Test
    fun unknownStoredValuesFallBackToTheDefaults() {
        assertEquals(1080, validSide(1080))
        assertEquals(432, validSide(0))
        assertEquals(432, validSide(500))
        assertEquals(40, validLock(40, listOf(60, 40)))
        assertEquals(0, validLock(40, listOf(60)))
        assertEquals(0, validLock(90, listOf(60, 40)))
    }

    @Test
    fun heldPercentCountsTheEmptySlots() {
        assertEquals(97, lockHeldPercent(500, 470, 30))
        assertEquals(100, lockHeldPercent(1, 1, 0))
        assertEquals(99, lockHeldPercent(999, 0, 1))
        assertNull(lockHeldPercent(0, 0, 0))
    }

    @Test
    fun resolutionHintWarnsAboveTheScreenAndAt1080() {
        assertEquals(R.string.resolution_hint, resolutionHint(540, 540))
        assertEquals(R.string.resolution_same, resolutionHint(720, 540))
        assertEquals(R.string.resolution_same, resolutionHint(1080, 540))
        assertEquals(R.string.resolution_heavy, resolutionHint(1080, 1080))
    }

    @Test
    fun knownCodesGetTheirOwnText() {
        assertEquals(R.string.error_too_late to "", messageFor("too_late"))
        assertEquals(R.string.error_no_display_timing to "", messageFor("no_display_timing"))
        assertEquals(R.string.error_whole_screen to "", messageFor("whole_screen"))
        assertEquals(R.string.error_engine_failed to "lost: -4", messageFor("engine_failed: lost: -4"))
        assertEquals(
            R.string.error_missing_extension to "VK_X", messageFor("missing_extension: VK_X"),
        )
    }

    @Test
    fun otherTextIsShownAsATechnicalError() {
        for (text in listOf("ImageReader failed: -1", "engine_failed", "too_late: 5", "")) {
            assertEquals(R.string.error_technical to text, messageFor(text))
        }
    }
}
