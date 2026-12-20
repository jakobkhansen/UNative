package dev.unitynative.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test

class SaveProfileTest {

    private fun hints(json: String) = SaveProfile.parse(org.json.JSONObject(json))

    @Test fun everyGameWithACloudSectionHasAProfileThatParses() {
        for (dir in TestGames.dirs()) {
            val game = TestGames.load(dir)
            if (game.raw.optJSONObject("cloud") != null) assertNotNull(game.id, SaveProfile.of(game))
        }
    }

    @Test fun hintsWithoutASteamLayoutLeaveItToSteamsRules() {
        val p = hints("""{"dir": "default", "files": ["*"], "prune": ["*.bak*"], "strandedTemps": ["*.dat.new"], "gog": {"location": "saves"}}""")
        assertEquals("default", p.dir)
        assertEquals(null, p.steam)
        for (name in listOf("user1.dat", "user1.dat.bak3", "shared.dat")) assertTrue(name, p.syncs(name))
        assertFalse(p.syncs(".nomedia"))
        assertFalse(p.syncs(".user1.dat.part"))
        assertTrue(p.prunes("user1.dat.bak12"))
        assertFalse(p.prunes("user1.dat"))
        assertTrue(p.isStrandedTemp("user2.dat.new"))
        assertEquals(SaveProfile.Gog("saves"), p.gog)

        val adoptOnly = hints("""{"adopt": ["saves", "backup"]}""")
        assertEquals("", adoptOnly.dir)
        assertTrue(adoptOnly.files.isEmpty())
        assertEquals(listOf("saves", "backup"), adoptOnly.adopt)
    }

    @Test fun anExplicitSteamLayoutStillNeedsItsFolder() {
        val p = hints("""{"dir": "saves", "files": ["*.json", "*.mp"], "steam": {"folder": "saves", "fallbackRoot": "%GameInstall%"}}""")
        assertEquals(SaveProfile.Steam(null, "saves", "%GameInstall%"), p.steam)
        for (name in listOf("slot_0.mp", "persistence.json", "SLOT_1.MP")) assertTrue(name, p.syncs(name))
        assertFalse(p.syncs("slot_0.mp.bak"))
        try {
            hints("""{"steam": {"folder": "saves", "fallbackRoot": "%GameInstall%"}}""")
            throw AssertionError("a Steam layout without dir parsed")
        } catch (_: java.io.IOException) {
        }
    }

    @Test fun globsMatchWholeNamesOnly() {
        assertTrue(SaveProfile.glob("*.mp", "slot_0.mp"))
        assertFalse(SaveProfile.glob("*.mp", "slot_0.mp.part"))
        assertTrue(SaveProfile.glob("user?.dat", "user1.dat"))
        assertFalse(SaveProfile.glob("user?.dat", "user12.dat"))
        // Regex metacharacters in a name are literal.
        assertFalse(SaveProfile.glob("a.b", "axb"))
    }
}
