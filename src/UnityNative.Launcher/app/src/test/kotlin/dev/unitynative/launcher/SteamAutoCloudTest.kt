package dev.unitynative.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/** A game's Steam Cloud saves from Steam's own Auto-Cloud rules. */
class SteamAutoCloudTest {

    private fun rule(root: String, path: String, pattern: String = "*", vararg platforms: String) =
        SteamAutoCloud.Rule(root, path, pattern, platforms.toList())

    @Test
    fun savesInPersistentDataPathItself() {
        val p = SteamAutoCloud.profile(listOf(rule("WinAppDataLocalLow", "Some Company/Some Game", "*.save"))).getOrThrow()
        assertEquals(".", p.dir)
        assertEquals(listOf("*.save"), p.files)
        assertEquals("%WinAppDataLocalLow%Some Company/Some Game/", p.steam!!.root)
        assertEquals("", p.steam!!.folder)
    }

    @Test
    fun aFolderBelowPersistentDataPathAndEveryPattern() {
        val p = SteamAutoCloud.profile(
            listOf(
                rule("WinAppDataLocalLow", "Co/Game/saves", "*.json"),
                rule("WinAppDataLocalLow", "Co/Game/saves", "*.mp"),
                rule("WinAppDataLocalLow", "Co/Game/logs", "*.txt"),
            ),
        ).getOrThrow()
        assertEquals("saves", p.dir)
        assertEquals(listOf("*.json", "*.mp"), p.files)
    }

    @Test
    fun windowsSpellingWinsOverAnotherPlatforms() {
        val p = SteamAutoCloud.profile(
            listOf(
                rule("MacAppSupport", "Co/Game", "*", "macos"),
                rule("WinAppDataLocalLow", "Co/Game", "*.sav", "windows"),
            ),
        ).getOrThrow()
        assertEquals("%WinAppDataLocalLow%Co/Game/", p.steam!!.root)
        assertEquals(listOf("*.sav"), p.files)
    }

    @Test
    fun linuxPersistentDataPathHasUnity3dInFront() {
        val p = SteamAutoCloud.profile(listOf(rule("LinuxXdgDataHome", "unity3d/Co/Game/slots"))).getOrThrow()
        assertEquals("slots", p.dir)
    }

    @Test
    fun accountFoldersAndOtherRootsNeedAProfile() {
        assertTrue(SteamAutoCloud.profile(listOf(rule("WinAppDataLocalLow", "Co/Game/{64BitSteamID}"))).isFailure)
        assertTrue(SteamAutoCloud.profile(listOf(rule("GameInstall", "saves"))).isFailure)
        assertTrue(SteamAutoCloud.profile(emptyList()).isFailure)
    }
}
