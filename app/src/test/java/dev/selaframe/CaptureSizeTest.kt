package dev.selaframe

import org.junit.Assert.assertEquals
import org.junit.Test

class CaptureSizeTest {
    @Test
    fun portraitShortSideBecomes720() = assertEquals(720 to 1560, captureSize(1080, 2340))

    @Test
    fun landscapeShortSideBecomes720() = assertEquals(1560 to 720, captureSize(2340, 1080))

    @Test
    fun smallContentIsNotEnlarged() = assertEquals(600 to 800, captureSize(600, 800))

    @Test
    fun lowerLimitsShrinkFurther() {
        assertEquals(780 to 360, captureSize(1170, 540, 360))
        assertEquals(936 to 432, captureSize(1170, 540, 432))
        assertEquals(1170 to 540, captureSize(1170, 540))
    }

    @Test
    fun resultIsEvenAndNeverLarger() = assertEquals(600 to 798, captureSize(601, 799))
}
