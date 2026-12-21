package dev.unative.launcher

import dev.unative.launcher.PresenceWatch.Seen
import dev.unative.launcher.PresenceWatch.Want
import org.junit.Assert.assertEquals
import org.junit.Test

/** When SteamPresenceService shows, hides and stops the Steam status. */
class PresenceWatchTest {

    @Test fun waitsForTheGameToComeUpThenGivesUp() {
        val w = PresenceWatch(startedAt = 0)
        assertEquals(Want.HIDE, w.next(5_000, Seen.ABSENT))
        assertEquals(Want.HIDE, w.next(10_000, Seen.HIDDEN))
        assertEquals(Want.STOP, PresenceWatch(0).next(PresenceWatch.START_GRACE_MS, Seen.ABSENT))
    }

    @Test fun showsWhileOnScreenAndStopsWhenTheProcessEnds() {
        val w = PresenceWatch(startedAt = 0)
        assertEquals(Want.SHOW, w.next(1_000, Seen.VISIBLE))
        assertEquals(Want.STOP, w.next(6_000, Seen.ABSENT))
    }

    @Test fun aGlanceAwayKeepsItAndTheBackgroundClearsThenStops() {
        val w = PresenceWatch(startedAt = 0)
        assertEquals(Want.SHOW, w.next(1_000, Seen.VISIBLE))
        assertEquals(Want.SHOW, w.next(1_000 + PresenceWatch.HIDE_AFTER_MS - 1, Seen.HIDDEN))
        assertEquals(Want.HIDE, w.next(1_000 + PresenceWatch.HIDE_AFTER_MS, Seen.HIDDEN))
        // Back in the game: shown again, and the clock starts over.
        assertEquals(Want.SHOW, w.next(100_000, Seen.VISIBLE))
        assertEquals(Want.HIDE, w.next(100_000 + PresenceWatch.STOP_AFTER_MS - 1, Seen.HIDDEN))
        assertEquals(Want.STOP, w.next(100_000 + PresenceWatch.STOP_AFTER_MS, Seen.HIDDEN))
    }
}
