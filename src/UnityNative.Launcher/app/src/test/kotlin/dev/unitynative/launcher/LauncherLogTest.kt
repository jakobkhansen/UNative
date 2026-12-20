package dev.unitynative.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class LauncherLogTest {

    @Test fun registeredIdentifiersAreScrubbedFromEveryLine() {
        LauncherLog.redact("Player_One", "<steam account>")
        LauncherLog.redact("98765432", "<steam account id>")
        val line = LauncherLog.scrub(
            "Cloud commit failed for root/98765432/user1.dat (signed in as player_one)",
        )
        assertEquals("Cloud commit failed for root/<steam account id>/user1.dat (signed in as <steam account>)", line)
    }

    @Test fun onlyWholeTokensAreScrubbed() {
        LauncherLog.redact("13579246", "<id>")
        // Part of a longer number, or of a word: not the identifier.
        val line = LauncherLog.scrub("wrote 135792460 bytes to x13579246")
        assertFalse(line.contains("<id>"))
        assertTrue(LauncherLog.scrub("id=13579246.").contains("id=<id>."))
    }

    @Test fun tooShortToTellFromOrdinaryTextIsNotRedacted() {
        LauncherLog.redact("ab", "<x>")
        assertEquals("ab cd", LauncherLog.scrub("ab cd"))
    }
}
