package dev.unitynative.launcher

import android.view.KeyEvent
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class LauncherUiLogicTest {

    private fun game(id: String, name: String, shortName: String? = null, appId: Int? = null): Game = Game.parse(
        """
        {"schema": 1, "id": "$id", "name": "$name", ${shortName?.let { "\"shortName\": \"$it\"," } ?: ""}
         "dataDir": "x_Data", "recipe": ["acquire"]
         ${appId?.let { """, "stores": {"steam": {"appId": $it, "depotId": 1, "os": "linux"}}""" } ?: ""}}
        """.trimIndent(),
        emptyList(),
    )

    private val silksong = game("silksong", "Hollow Knight: Silksong", shortName = "Silksong", appId = 1030300)
    private val lamb = game("cultofthelamb", "Cult of the Lamb", appId = 1313140)
    private val other = game("other", "Pokémon-like Adventure")
    private val all = listOf(silksong, lamb, other)

    private val states = mapOf(
        "silksong" to GameState.READY,
        "cultofthelamb" to GameState.PORTING,
        "other" to GameState.NOT_PORTED,
    )

    private fun ids(query: String, filter: HomeFilter = HomeFilter.ALL) =
        GameSearch.filter(all, query, filter) { states.getValue(it.id) }.map { it.id }

    @Test fun blankQueryShowsEverythingInOrder() {
        assertEquals(listOf("silksong", "cultofthelamb", "other"), ids(""))
        assertEquals(listOf("silksong", "cultofthelamb", "other"), ids("   "))
    }

    @Test fun searchIgnoresCaseAndPunctuationAndMatchesEveryWord() {
        assertEquals(listOf("silksong"), ids("hollow knight silksong"))
        assertEquals(listOf("silksong"), ids("KNIGHT:"))
        assertEquals(listOf("cultofthelamb"), ids("lamb cult"))
        assertEquals(listOf("other"), ids("pokémon"))
        assertEquals(emptyList<String>(), ids("lamb silksong"))
    }

    @Test fun searchMatchesPrefixesWhileTyping() {
        assertEquals(listOf("silksong"), ids("silk"))
        assertEquals(listOf("cultofthelamb"), ids("cu"))
    }

    @Test fun filterSplitsReadyFromEverythingElse() {
        assertEquals(listOf("silksong"), ids("", HomeFilter.READY))
        // A port in progress is not ready yet.
        assertEquals(listOf("cultofthelamb", "other"), ids("", HomeFilter.NOT_PORTED))
        assertEquals(emptyList<String>(), ids("lamb", HomeFilter.READY))
    }

    @Test fun filterCyclesThroughAllThree() {
        assertEquals(HomeFilter.READY, HomeFilter.ALL.next())
        assertEquals(HomeFilter.NOT_PORTED, HomeFilter.READY.next())
        assertEquals(HomeFilter.ALL, HomeFilter.NOT_PORTED.next())
    }

    @Test fun statusPrefersARunningPortThenTheBuild() {
        assertEquals(GameState.PORTING, GameStatus.of(porting = true, built = true, started = true))
        assertEquals(GameState.READY, GameStatus.of(porting = false, built = true, started = true))
        assertEquals(GameState.INCOMPLETE, GameStatus.of(porting = false, built = false, started = true))
        assertEquals(GameState.NOT_PORTED, GameStatus.of(porting = false, built = false, started = false))
    }

    @Test fun artComesFromSteamsCdnByAppId() {
        assertEquals(
            "https://cdn.cloudflare.steamstatic.com/steam/apps/1030300/library_600x900_2x.jpg",
            GameArt.url(silksong, ArtKind.COVER),
        )
        assertEquals(
            "https://cdn.cloudflare.steamstatic.com/steam/apps/1313140/library_hero.jpg",
            GameArt.url(lamb, ArtKind.HERO),
        )
        assertEquals("https://cdn.cloudflare.steamstatic.com/steam/apps/1030300/logo.png", GameArt.url(silksong, ArtKind.LOGO))
    }

    @Test fun aGameNotOnSteamHasNoArtUrlAndFallsBackToItsIcon() {
        assertNull(GameArt.url(other, ArtKind.COVER))
        assertEquals("games/other/icon.png", GameArt.iconAsset(other))
    }

    @Test fun gamepadAndKeyboardConfirmKeysAreA() {
        for (code in listOf(KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_DPAD_CENTER, KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER)) {
            assertEquals(PadButton.A, PadKeys.buttonFor(code))
        }
        assertEquals(PadButton.B, PadKeys.buttonFor(KeyEvent.KEYCODE_BUTTON_B))
        assertEquals(PadButton.X, PadKeys.buttonFor(KeyEvent.KEYCODE_BUTTON_X))
        assertEquals(PadButton.Y, PadKeys.buttonFor(KeyEvent.KEYCODE_BUTTON_Y))
        assertNull(PadKeys.buttonFor(KeyEvent.KEYCODE_DPAD_RIGHT))
        assertNull(PadKeys.buttonFor(KeyEvent.KEYCODE_BACK))
    }

    @Test fun onlyButtonAIsTranslatedForCompose() {
        assertEquals(KeyEvent.KEYCODE_DPAD_CENTER, PadKeys.translate(KeyEvent.KEYCODE_BUTTON_A))
        assertNull(PadKeys.translate(KeyEvent.KEYCODE_DPAD_CENTER))
        assertNull(PadKeys.translate(KeyEvent.KEYCODE_BUTTON_Y))
    }
}
