// SettingsStore — thin SharedPreferences wrapper for the launcher's
// user-tweakable behaviour flags. Kept deliberately tiny: raw key/value
// access, no observer plumbing — the settings screens read/write directly and
// the consumers (GameLauncher) re-read on every relevant lifecycle event.
//
// Two kinds of setting, in two files:
//
//   launcher-wide   `launcher_settings`: cloud sync, the Steam status.
//                   What the launcher does, whichever game is selected.
//
//   per game        `launcher_settings.<game id>`: what the game is told at
//                   launch (exportForGame). Each game keeps its own, and the
//                   settings screen shows only the ones its game.json
//                   "features" lists ([has]).
//
// Kept apart from TokenStore's `launcher_tokens` so secrets and behaviour
// flags have separate disk-level lifecycles (clearing the token shouldn't
// wipe sync preferences, and vice-versa).

package dev.unative.launcher

import android.content.Context
import android.content.SharedPreferences
import java.io.File

class SettingsStore(context: Context, private val fixedGame: Game? = null) {

    private val app: Context = context.applicationContext

    private val prefs: SharedPreferences =
        app.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)

    /** The game these per-game settings are for: the one given, else the selected one. */
    val game: Game get() = fixedGame ?: Games.current

    private val gamePrefs: SharedPreferences get() = gamePrefs(app, game)

    /** Whether [game] offers the option [feature] (game.json "features"). */
    fun has(feature: String): Boolean = game.has(feature)

    // ── launcher-wide ──────────────────────────────────────────────────

    /**
     * Cloud saves follow play: newer ones are downloaded right before a game
     * starts, and changed ones uploaded when you come back from it. On unless
     * turned off. Before this was one switch there were two (auto_pull,
     * auto_push); either one on carries over as on, and both off as off.
     */
    var cloudSync: Boolean
        get() = when {
            prefs.contains(KEY_CLOUD_SYNC) -> prefs.getBoolean(KEY_CLOUD_SYNC, true)
            prefs.contains(KEY_AUTO_PULL) || prefs.contains(KEY_AUTO_PUSH) ->
                prefs.getBoolean(KEY_AUTO_PULL, false) || prefs.getBoolean(KEY_AUTO_PUSH, false)
            else -> true
        }
        set(value) {
            prefs.edit().putBoolean(KEY_CLOUD_SYNC, value).remove(KEY_AUTO_PULL).remove(KEY_AUTO_PUSH).apply()
        }

    /**
     * [game]'s own answer to [cloudSync], from its settings page: null follows
     * the launcher-wide switch. Kept with the game's settings, under the same key.
     */
    var cloudSyncOverride: Boolean?
        get() = if (gamePrefs.contains(KEY_CLOUD_SYNC)) gamePrefs.getBoolean(KEY_CLOUD_SYNC, true) else null
        set(value) {
            gamePrefs.edit().apply { if (value == null) remove(KEY_CLOUD_SYNC) else putBoolean(KEY_CLOUD_SYNC, value) }.apply()
        }

    /** Whether [game]'s cloud saves follow play: its override, else [cloudSync]. */
    val syncsCloud: Boolean get() = cloudSyncOverride ?: cloudSync

    /**
     * While a Steam game runs, the account shows as playing it on Steam, and
     * Steam counts the hours (SteamPresenceService). On unless turned off.
     */
    var steamPresence: Boolean
        get() = prefs.getBoolean(KEY_STEAM_PRESENCE, true)
        set(value) { prefs.edit().putBoolean(KEY_STEAM_PRESENCE, value).apply() }

    // ── per game ───────────────────────────────────────────────────────

    enum class PerfOverlayMode { OFF, MINIMAL, DETAILED }

    /**
     * The in-game OnGUI overlay (PerfOverlay.cs, Unity side): off, minimal
     * (just the FPS number) or detailed (FPS, frame breakdown, CPU, GPU, RAM
     * and battery). Feature "perf-overlay".
     *
     * Persisted as the original `perf_overlay` on/off key plus a separate
     * `perf_overlay_mode`, so a setting saved before the mode existed reads
     * back as DETAILED -- the only look the overlay had then.
     */
    var perfOverlayMode: PerfOverlayMode
        get() {
            val p = gamePrefs
            return when {
                !p.getBoolean(KEY_PERF_OVERLAY, false) -> PerfOverlayMode.OFF
                p.getString(KEY_PERF_OVERLAY_MODE, MODE_DETAILED) == MODE_MINIMAL -> PerfOverlayMode.MINIMAL
                else -> PerfOverlayMode.DETAILED
            }
        }
        set(value) {
            val edit = gamePrefs.edit().putBoolean(KEY_PERF_OVERLAY, value != PerfOverlayMode.OFF)
            if (value != PerfOverlayMode.OFF)
                edit.putString(KEY_PERF_OVERLAY_MODE,
                               if (value == PerfOverlayMode.MINIMAL) MODE_MINIMAL else MODE_DETAILED)
            edit.apply()
        }

    /**
     * Skip the game's startup intro (studio logos and the like) and go
     * straight to the menu. The skip itself is the game's patch (Silksong's
     * IntroSkipper.cs, for one). Feature "skip-intro". Default OFF.
     */
    var skipIntro: Boolean
        get() = gamePrefs.getBoolean(KEY_SKIP_INTRO, false)
        set(value) { gamePrefs.edit().putBoolean(KEY_SKIP_INTRO, value).apply() }

    /**
     * Dual-screen support (DualScreenV2, one of the patches compiled on the
     * device): the game draws screens of its own on a secondary display,
     * driven by touch. Feature "dualscreen". Defaults ON, so the switch is
     * for turning it OFF; it is inert on a device with no second display.
     */
    var dualScreen: Boolean
        get() = gamePrefs.getBoolean(KEY_DUAL_SCREEN, true)
        set(value) { gamePrefs.edit().putBoolean(KEY_DUAL_SCREEN, value).apply() }

    /**
     * Also keep the game's own HUD on the main screen while dual-screen
     * rendering is active. Feature "top-hud". Defaults OFF. Has no effect
     * without a working second screen.
     */
    var showTopHud: Boolean
        get() = gamePrefs.getBoolean(KEY_SHOW_TOP_HUD, false)
        set(value) { gamePrefs.edit().putBoolean(KEY_SHOW_TOP_HUD, value).apply() }

    /**
     * Unlock the aspect ratio. Feature "wide-aspect".
     *
     * Silksong clamps the shape it renders into to between 1.6 : 1 and
     * 2.3916667 : 1 and letterboxes the rest, which never shows on a 16:9
     * monitor and always shows on the screens Android actually has. When this
     * is on, the build's woven gate widens that range so the game renders at
     * the screen's own proportions and the bars go away.
     *
     * Default OFF, and deliberately so: the same clamp drives the camera, so
     * opening it also shows more of the world than the art was framed for.
     * Costs a relaunch, not a rebuild.
     */
    var wideAspect: Boolean
        get() = gamePrefs.getBoolean(KEY_WIDE_ASPECT, false)
        set(value) { gamePrefs.edit().putBoolean(KEY_WIDE_ASPECT, value).apply() }

    /**
     * Direct present: the game shell stamps each frame with a presentation
     * time, so Android shows the newest frame at every refresh instead of
     * queueing them one per refresh (shell/DirectPresent.java). Feature
     * "direct-present". Defaults ON; the switch is for turning it off if a
     * device shows glitches.
     */
    var directPresent: Boolean
        get() = gamePrefs.getBoolean(KEY_DIRECT_PRESENT, true)
        set(value) { gamePrefs.edit().putBoolean(KEY_DIRECT_PRESENT, value).apply() }

    /**
     * Performance mode: the game's patches trade some effects for frame time
     * (Cult of the Lamb's skip the camera depth pass and use the game's own
     * Switch lighting shaders). Feature "performance-mode". Defaults ON, as
     * the game's own launcher had it.
     */
    var performanceMode: Boolean
        get() = gamePrefs.getBoolean(KEY_PERFORMANCE_MODE, true)
        set(value) { gamePrefs.edit().putBoolean(KEY_PERFORMANCE_MODE, value).apply() }

    /**
     * Hands the game the settings it needs, as a file it can read.
     *
     * The launcher runs in its own process, so the game cannot read these
     * preferences directly -- cross-process SharedPreferences means
     * MODE_MULTI_PROCESS, which is deprecated because it does not reliably
     * work. Written to the game's external files directory because that is
     * what Unity reports as Application.persistentDataPath for it, so the
     * patch side needs no package name and no path convention.
     *
     * Only what the GAME acts on, and only the settings its "features" list:
     * a key a game has no option for is left out, and its patch falls back to
     * its own default. The cloud-save toggles are the launcher's own business
     * and are deliberately not here.
     *
     * Written whole every time, immediately before launch, so it cannot drift
     * from what the user last chose.
     */
    fun exportForGame(context: Context) {
        val dir = Games.externalDir(context, game) ?: return
        val text = exportText()
        try {
            val out = File(dir, "game-settings.txt")
            val tmp = File(dir, "game-settings.txt.part")
            tmp.writeText(text)
            if (!tmp.renameTo(out)) {
                tmp.delete()
                throw java.io.IOException("rename to $out")
            }
            LauncherLog.log("settings for the game: ${text.replace('\n', ' ').trim()}")
        } catch (t: Throwable) {
            // Not fatal: the patches fall back to defaults, which is the
            // behaviour the game had before any of this existed.
            LauncherLog.log("could not write the game's settings", t)
        }
    }

    /** What [exportForGame] writes. */
    internal fun exportText(): String = buildString {
        if (has(FEATURE_PERF_OVERLAY)) {
            val perf = perfOverlayMode
            append(KEY_PERF_OVERLAY).append('=').append(perf != PerfOverlayMode.OFF).append('\n')
            append(KEY_PERF_OVERLAY_MODE).append('=')
                .append(if (perf == PerfOverlayMode.MINIMAL) MODE_MINIMAL else MODE_DETAILED).append('\n')
        }
        if (has(FEATURE_SKIP_INTRO)) append(KEY_SKIP_INTRO).append('=').append(skipIntro).append('\n')
        if (has(FEATURE_DUAL_SCREEN)) append(KEY_DUAL_SCREEN).append('=').append(dualScreen).append('\n')
        if (has(FEATURE_TOP_HUD)) append(KEY_SHOW_TOP_HUD).append('=').append(showTopHud).append('\n')
        if (has(FEATURE_WIDE_ASPECT)) append(KEY_WIDE_ASPECT).append('=').append(wideAspect).append('\n')
        if (has(FEATURE_DIRECT_PRESENT)) append(KEY_DIRECT_PRESENT).append('=').append(directPresent).append('\n')
        if (has(FEATURE_PERFORMANCE_MODE)) {
            append(KEY_PERFORMANCE_MODE).append('=').append(performanceMode).append('\n')
        }
    }

    companion object {
        /** The game.json "features" each per-game option belongs to. */
        const val FEATURE_DUAL_SCREEN = "dualscreen"
        const val FEATURE_TOP_HUD = "top-hud"
        const val FEATURE_SKIP_INTRO = "skip-intro"
        const val FEATURE_PERF_OVERLAY = "perf-overlay"
        const val FEATURE_WIDE_ASPECT = "wide-aspect"
        const val FEATURE_DIRECT_PRESENT = "direct-present"
        const val FEATURE_PERFORMANCE_MODE = "performance-mode"

        private const val PREFS_NAME = "launcher_settings"
        private const val KEY_CLOUD_SYNC = "cloud_sync"
        /** The two switches [KEY_CLOUD_SYNC] replaced; read once, to carry them over. */
        private const val KEY_AUTO_PULL = "auto_pull"
        private const val KEY_AUTO_PUSH = "auto_push"
        private const val KEY_STEAM_PRESENCE = "steam_presence"
        private const val KEY_PERF_OVERLAY = "perf_overlay"
        private const val KEY_PERF_OVERLAY_MODE = "perf_overlay_mode"
        private const val MODE_MINIMAL = "minimal"
        private const val MODE_DETAILED = "detailed"
        private const val KEY_SKIP_INTRO = "skip_intro"
        private const val KEY_DUAL_SCREEN = "dualscreen_enabled"
        private const val KEY_SHOW_TOP_HUD = "dualscreen_show_top_hud"
        private const val KEY_WIDE_ASPECT = "wide_aspect"
        private const val KEY_DIRECT_PRESENT = "direct_present"
        private const val KEY_PERFORMANCE_MODE = "performance_mode"
        private const val KEY_MIGRATED = ".migrated"

        /** Every per-game key; before per-game settings, all of them lived in [PREFS_NAME]. */
        private val PER_GAME_KEYS = listOf(
            KEY_PERF_OVERLAY, KEY_PERF_OVERLAY_MODE, KEY_SKIP_INTRO, KEY_DUAL_SCREEN, KEY_SHOW_TOP_HUD,
            KEY_WIDE_ASPECT, KEY_DIRECT_PRESENT, KEY_PERFORMANCE_MODE,
        )

        /** The per-game file's name, for [BuildReset] to clear with the game's build. */
        fun gamePrefsName(game: Game): String = "$PREFS_NAME.${game.id}"

        /**
         * [game]'s own settings. The first time a game's are opened, any
         * per-game key still in the launcher-wide file is moved into them:
         * those were set when there was one game, and they go to the first
         * game that asks -- the selected one, which after the update that
         * introduced this is the game they were set for. Moved, not copied,
         * so a second game starts from its defaults and a reset game does not
         * get them back.
         */
        @Synchronized
        private fun gamePrefs(app: Context, game: Game): SharedPreferences {
            val own = app.getSharedPreferences(gamePrefsName(game), Context.MODE_PRIVATE)
            if (own.getBoolean(KEY_MIGRATED, false)) return own
            val global = app.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
            val legacy = PER_GAME_KEYS.filter { global.contains(it) }
            val edit = own.edit()
            for (key in legacy) {
                when (val v = global.all[key]) {
                    is Boolean -> edit.putBoolean(key, v)
                    is String -> edit.putString(key, v)
                }
            }
            edit.putBoolean(KEY_MIGRATED, true).commit()
            if (legacy.isNotEmpty()) {
                val g = global.edit()
                for (key in legacy) g.remove(key)
                g.commit()
                LauncherLog.log("settings: moved ${legacy.size} setting(s) to ${game.id}'s own")
            }
            return own
        }
    }
}
