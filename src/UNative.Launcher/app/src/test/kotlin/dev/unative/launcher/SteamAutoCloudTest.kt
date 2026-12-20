package dev.unative.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/** A game's Steam Cloud saves from Steam's own Auto-Cloud rules. */
class SteamAutoCloudTest {

    private fun rule(root: String, path: String, pattern: String = "*", vararg platforms: String) =
        SteamAutoCloud.Rule(root, path, pattern, platforms.toList())

    private fun hints(json: String) = SaveProfile.parse(org.json.JSONObject(json))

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
    fun linuxPersistentDataPathHasUnity3dInFront() {
        val p = SteamAutoCloud.profile(listOf(rule("LinuxXdgDataHome", "unity3d/Co/Game/slots"))).getOrThrow()
        assertEquals("slots", p.dir)
    }

    /** Saves under the install folder on Steam, mapped to persistentDataPath on Windows by an override. */
    @Test
    fun aWindowsRootOverrideMapsAnotherRootToPersistentDataPath() {
        val rules = listOf(rule("GameInstall", "saves", "*.json"), rule("GameInstall", "saves", "*.mp"))
        val overrides = listOf(
            SteamAutoCloud.Override("GameInstall", "MacOS", "MacAppSupport", listOf("saves" to "Studio/Game/saves")),
            SteamAutoCloud.Override("GameInstall", "Windows", "WinAppDataLocalLow", listOf("saves" to "Studio/Game/saves")),
        )
        val p = SteamAutoCloud.profile(rules, overrides, hints("""{"adopt": ["saves", "backup"]}""")).getOrThrow()
        assertEquals("saves", p.dir)
        assertEquals(listOf("*.json", "*.mp"), p.files)
        assertEquals(listOf("saves", "backup"), p.adopt)
        // The spelling is read off the cloud's files; the rule's own for a first upload.
        assertNull(p.steam!!.root)
        assertEquals("saves", p.steam!!.folder)
        assertEquals("%GameInstall%", p.steam!!.fallbackRoot)
    }

    /**
     * Cult of the Lamb names its folder and files for GOG, which has no Steam
     * rules to work them out from; Steam must still come out exactly as the
     * rules alone make it.
     */
    @Test
    fun cultOfTheLambsGogHintsLeaveItsSteamProfileAlone() {
        val rules = listOf(rule("GameInstall", "saves", "*.json"), rule("GameInstall", "saves", "*.mp"))
        val overrides = listOf(
            SteamAutoCloud.Override("GameInstall", "Windows", "WinAppDataLocalLow",
                listOf("saves" to "Massive Monster/Cult Of The Lamb/saves")),
        )
        val game = TestGames.load(java.io.File(TestGames.repo, "games/cultofthelamb"))
        val hinted = SaveProfile.require(game)
        val withHints = SteamAutoCloud.profile(rules, overrides, hinted).getOrThrow()
        val rulesOnly = SteamAutoCloud.profile(rules, overrides, hints("""{"adopt": ["saves", "backup"]}""")).getOrThrow()
        assertEquals(rulesOnly.copy(gog = null), withHints.copy(gog = null))
        // And for GOG, where the hints are the whole profile.
        assertEquals("saves", hinted.dir)
        assertEquals("saves", hinted.gog!!.location)
        assertEquals(listOf("*.json", "*.mp"), hinted.files)
    }

    /** A folder named after the account on the desktop, and the folder the Android game falls back to. */
    @Test
    fun anAccountFolderNeedsTheGamesAndroidFolder() {
        val rules = listOf(rule("WinAppDataLocalLow", "Studio/Game/{Steam3AccountID}", "*.dat"))
        val missing = SteamAutoCloud.profile(rules)
        assertTrue(missing.isFailure)
        assertTrue(missing.exceptionOrNull()!!.message!!.contains("\"dir\""))

        val p = SteamAutoCloud.profile(
            rules,
            hints = hints("""{"dir": "default", "prune": ["*.bak*"], "strandedTemps": ["*.dat.new"], "gog": {"location": "saves"}}"""),
        ).getOrThrow()
        assertEquals("default", p.dir)
        assertEquals(listOf("*.dat"), p.files)
        assertEquals("%WinAppDataLocalLow%Studio/Game/", p.steam!!.root)
        assertEquals("{accountId}", p.steam!!.folder)
        assertEquals(listOf("*.dat.new"), p.strandedTemps)
        assertEquals("saves", p.gog!!.location)
    }

    @Test
    fun theSixtyFourBitIdIsATokenToo() {
        val p = SteamAutoCloud.profile(
            listOf(rule("WinAppDataLocalLow", "Co/Game/{64BitSteamID}/slots")),
            hints = hints("""{"dir": "slots"}"""),
        ).getOrThrow()
        assertEquals("{steamId64}/slots", p.steam!!.folder)
        assertEquals("76561197960265729/slots/", SteamCloudLayout.prefix(emptyList(), p.steam!!, 1L).removePrefix(p.steam!!.root!!))
    }

    @Test
    fun otherRootsAreNotAndroidsToGuess() {
        assertTrue(SteamAutoCloud.profile(listOf(rule("WinMyDocuments", "My Games/Game"))).isFailure)
        assertTrue(SteamAutoCloud.profile(emptyList()).isFailure)
    }

    /**
     * A program that runs natively keeps its saves where Steam's override for
     * its OS sends them, in its home; the cloud keeps the spelling it has.
     */
    @Test
    fun aNativeProgramsSavesAreWhereItsOsOverrideSendsThem() {
        val rules = listOf(rule("WinMyDocuments", "My Games/Game", "a.sav"), rule("WinMyDocuments", "My Games/Game", "b.sav"))
        val overrides = listOf(
            SteamAutoCloud.Override("WinMyDocuments", "MacOS", "MacAppSupport", listOf("My Games/Game" to "Game")),
            SteamAutoCloud.Override("WinMyDocuments", "Linux", "LinuxXdgDataHome", listOf("My Games/Game" to "Game")),
        )
        val p = SteamAutoCloud.profile(rules, overrides, nativeOs = "linux").getOrThrow()
        assertEquals("${Recomp.HOME}/.local/share/Game", p.dir)
        assertEquals(listOf("a.sav", "b.sav"), p.files)
        assertNull(p.steam!!.root)
        // A first upload takes the rule's own spelling, which every desktop maps; otherwise what the cloud has.
        assertEquals("%WinMyDocuments%My Games/Game/", SteamCloudLayout.prefix(emptyList(), p.steam!!, 1L))
        assertEquals("%LinuxXdgDataHome%Game/", SteamCloudLayout.prefix(listOf("%LinuxXdgDataHome%Game/a.sav"), p.steam!!, 1L))
    }

    @Test
    fun aNativeProgramsOwnRootIsTheCloudsSpelling() {
        val p = SteamAutoCloud.profile(listOf(rule("LinuxXdgDataHome", "Studio/Game", "*.sav")), nativeOs = "linux").getOrThrow()
        assertEquals("${Recomp.HOME}/.local/share/Studio/Game", p.dir)
        assertEquals("%LinuxXdgDataHome%Studio/Game/", p.steam!!.root)
        assertEquals("", p.steam!!.folder)
    }

    /** A rule for other platforms is not the program's; an override for "every OS but Windows" is. */
    @Test
    fun aNativeProgramFollowsSteamsPlatformsAndOsCompare() {
        val rules = listOf(
            rule("WinMyDocuments", "Game", "*.sav"),
            rule("LinuxXdgDataHome", "Other", "*.x", "windows"),
            rule("LinuxXdgDataHome", "Other", "*.y", "windows"),
        )
        val overrides = listOf(
            SteamAutoCloud.Override("WinMyDocuments", "Windows", "LinuxHome", listOf("Game" to ".game"), compare = "<>"),
        )
        val p = SteamAutoCloud.profile(rules, overrides, nativeOs = "linux").getOrThrow()
        assertEquals("${Recomp.HOME}/.game", p.dir)
        assertEquals(listOf("*.sav"), p.files)
    }
}
