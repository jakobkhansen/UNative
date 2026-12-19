package dev.unitynative.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** Where SteamCloudStore finds a game's saves among the cloud's entries. */
class SteamCloudLayoutTest {

    private val silksong = SaveProfile.Steam("%WinAppDataLocalLow%Team Cherry/Hollow Knight Silksong/", "{accountId}", null)
    private val cotl = SaveProfile.Steam(null, "saves", "%GameInstall%")
    private val account = 85122579L
    private val silksongHome = "%WinAppDataLocalLow%Team Cherry/Hollow Knight Silksong/85122579/"

    @Test fun silksongUploadsToTheAccountFolderWhenTheCloudIsEmpty() {
        assertEquals(silksongHome, SteamCloudLayout.prefix(emptyList(), silksong, account))
    }

    @Test fun silksongKeepsToTheAccountFolderAndIgnoresDesktopRestorePoints() {
        val names = listOf(
            "${silksongHome}Restore_Points1/user1.dat.bak1",
            "${silksongHome}user1.dat",
        )
        val prefix = SteamCloudLayout.prefix(names, silksong, account)
        assertEquals(silksongHome, prefix)
        assertEquals(listOf("${silksongHome}user1.dat"), names.filter { SteamCloudLayout.isInFolder(it, prefix, silksong) })
    }

    @Test fun silksongFallsBackToTheShallowestFolderInTheCloud() {
        val names = listOf("%Other%Silksong/1/Restore_Points1/user1.dat.bak1", "%Other%Silksong/1/user1.dat")
        assertEquals("%Other%Silksong/1/", SteamCloudLayout.prefix(names, silksong, account))
    }

    @Test fun cultOfTheLambReadsTheRootOffTheSavesAlreadyThere() {
        val root = "%WinAppDataLocalLow%Massive Monster/Cult Of The Lamb/saves/"
        val names = listOf("${root}slot_0.mp", "${root}meta_0.mp", "%MacAppSupport%x/saves/slot_0.mp", "other/thing.json")
        val prefix = SteamCloudLayout.prefix(names, cotl, account)
        assertEquals(root, prefix)
        assertTrue(SteamCloudLayout.isInFolder("${root}slot_0.mp", prefix, cotl))
        assertFalse(SteamCloudLayout.isInFolder("${root}old/slot_0.mp", prefix, cotl))
        assertFalse(SteamCloudLayout.isInFolder("other/thing.json", prefix, cotl))
    }

    @Test fun cultOfTheLambUsesTheFallbackRootOnlyWithNothingToReadItFrom() {
        assertEquals("%GameInstall%saves/", SteamCloudLayout.prefix(emptyList(), cotl, account))
        assertEquals("%GameInstall%saves/", SteamCloudLayout.prefix(listOf("elsewhere/x.json"), cotl, account))
        assertEquals("%GameInstall%saves/", SteamCloudLayout.prefix(listOf("user://%GameInstall%saves\\slot_2.mp"), cotl, account))
    }

    @Test fun basenamesDropTheFolderWhateverItsSpelling() {
        assertEquals("user1.dat", SteamCloudLayout.basename("${silksongHome}user1.dat"))
        assertEquals("slot_2.mp", SteamCloudLayout.basename("user://%GameInstall%saves\\slot_2.mp"))
    }
}
