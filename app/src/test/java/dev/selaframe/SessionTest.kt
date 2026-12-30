package dev.selaframe

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class SessionTest {
    private val running = reduce(SessionState(), Event.Started(720, 1560))
    private val hidden = reduce(running, Event.VisibilityChanged(false))

    @Test
    fun startedRunsAndShowsOverlay() {
        assertEquals(SessionState(Phase.RUNNING, 720, 1560, null), running)
        assertTrue(running.overlayVisible)
    }

    @Test
    fun invisibleHidesOverlay() {
        assertEquals(Phase.HIDDEN, hidden.phase)
        assertFalse(hidden.overlayVisible)
    }

    @Test
    fun visibleAgainReturnsToRunning() {
        assertEquals(running, reduce(hidden, Event.VisibilityChanged(true)))
    }

    @Test
    fun stopEventsStopFromRunningAndHidden() {
        for (from in listOf(running, hidden)) {
            for (e in listOf(Event.ProjectionStopped, Event.UserStopped, Event.NativeError("x"))) {
                val s = reduce(from, e)
                assertEquals(Phase.STOPPED, s.phase)
                assertFalse(s.overlayVisible)
            }
            assertEquals("x", reduce(from, Event.NativeError("x")).error)
        }
    }

    @Test
    fun stopBeforeFirstSizeStops() {
        assertEquals(Phase.STOPPED, reduce(SessionState(), Event.ProjectionStopped).phase)
    }

    @Test
    fun resizedKeepsPhase() {
        for (from in listOf(running, hidden)) {
            assertEquals(from.copy(width = 1560, height = 720), reduce(from, Event.Resized(1560, 720)))
        }
    }

    @Test
    fun eventsAfterStoppedAreIgnoredExceptStarted() {
        val stopped = reduce(running, Event.NativeError("x"))
        val ignored = listOf(
            Event.Resized(1, 1), Event.VisibilityChanged(true), Event.VisibilityChanged(false),
            Event.ProjectionStopped, Event.UserStopped, Event.NativeError("y"),
        )
        for (e in ignored) assertEquals(stopped, reduce(stopped, e))
        assertEquals(running, reduce(stopped, Event.Started(720, 1560)))
    }

    @Test
    fun invisibleBeforeFirstSizeStaysHidden() {
        val early = reduce(SessionState(), Event.VisibilityChanged(false))
        assertEquals(Phase.HIDDEN, early.phase)
        val sized = reduce(early, Event.Started(720, 1560))
        assertEquals(hidden, sized)
        assertFalse(sized.overlayVisible)
    }

    @Test
    fun visibleAgainBeforeFirstSizeWaitsForSize() {
        val early = reduce(SessionState(), Event.VisibilityChanged(false))
        val back = reduce(early, Event.VisibilityChanged(true))
        assertEquals(SessionState(), back)
        assertFalse(back.overlayVisible)
    }

    @Test
    fun visibleBeforeFirstSizeDoesNotShowOverlay() {
        assertEquals(SessionState(), reduce(SessionState(), Event.VisibilityChanged(true)))
    }

    @Test
    fun stalledOverlayIsRestartedThreeTimesPerShow() {
        val stalls = StallRecovery()
        repeat(2) {
            stalls.shown()
            repeat(3) { assertTrue(stalls.tryRestart()) }
            assertFalse(stalls.tryRestart())
            assertFalse(stalls.tryRestart())
        }
    }
}
