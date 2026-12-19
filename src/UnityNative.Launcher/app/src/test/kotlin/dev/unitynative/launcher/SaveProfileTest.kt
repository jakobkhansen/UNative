package dev.unitynative.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

class SaveProfileTest {

    private fun profile(name: String) = SaveProfile.of(TestGames.load(File(TestGames.repo, "games/$name")))!!

    @Test fun everyGameWithACloudSectionHasAProfileThatParses() {
        for (dir in TestGames.dirs()) {
            val game = TestGames.load(dir)
            if (game.raw.has("cloud")) assertNotNull(game.id, SaveProfile.of(game))
        }
    }

    @Test fun silksongSyncsEveryFileButDotFilesAndPrunesItsRotatedBackups() {
        val p = profile("silksong")
        assertEquals("default", p.dir)
        for (name in listOf("user1.dat", "user1.dat.bak3", "shared.dat", "user1_1.0.30000.dat", "restoreData2.dat")) {
            assertTrue(name, p.syncs(name))
        }
        assertFalse(p.syncs(".nomedia"))
        assertFalse(p.syncs(".user1.dat.part"))
        assertTrue(p.prunes("user1.dat.bak12"))
        assertTrue(p.prunes("shared.dat.bak"))
        assertFalse(p.prunes("user1.dat"))
        assertTrue(p.isStrandedTemp("user2.dat.new"))
        assertFalse(p.isStrandedTemp("user2.dat"))
        assertEquals(SaveProfile.Steam("%WinAppDataLocalLow%Team Cherry/Hollow Knight Silksong/", "{accountId}", null), p.steam)
        assertEquals(SaveProfile.Gog("saves"), p.gog)
        assertTrue(p.adopt.isEmpty())
    }

    @Test fun cultOfTheLambSyncsWhatItsAutoCloudConfigDoesAndAdoptsCopiedInSaves() {
        val p = profile("cultofthelamb")
        assertEquals("saves", p.dir)
        for (name in listOf("slot_0.mp", "meta_0.mp", "persistence.json", "settings.json", "SLOT_1.MP")) {
            assertTrue(name, p.syncs(name))
        }
        assertFalse(p.syncs("slot_0.mp.bak"))
        assertFalse(p.syncs("Player.log"))
        assertFalse(p.prunes("slot_0.mp"))
        assertEquals(listOf("saves", "backup"), p.adopt)
        assertEquals(SaveProfile.Steam(null, "saves", "%GameInstall%"), p.steam)
        assertNull(p.gog)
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
