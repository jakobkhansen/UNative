// GameSettingsActivity -- one game's settings, opened from the gear beside Play.
//
//   Game        the game's own options: only those its game.json "features"
//               lists. Read by the game at launch (SettingsStore.exportForGame).
//   Overrides   the launcher-wide settings this game can set for itself:
//               cloud sync (Default follows Settings, or always on, or off).
//
// Launcher-wide settings (accounts, the default cloud sync, storage, the logs)
// are SettingsActivity.

package dev.unative.launcher

import android.os.Bundle
import androidx.activity.compose.setContent
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.withFrameNanos
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.res.stringArrayResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp

class GameSettingsActivity : PadActivity() {

    companion object {
        const val EXTRA_GAME_ID = "dev.unative.launcher.extra.SETTINGS_GAME_ID"
    }

    private lateinit var game: Game

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        game = intent.getStringExtra(EXTRA_GAME_ID)?.let(Games::get) ?: run {
            finish()
            return
        }
        setContent { UNativeTheme { Screen() } }
    }

    @Composable
    private fun Screen() {
        val first = remember { FocusRequester() }
        LaunchedEffect(Unit) {
            withFrameNanos { }
            runCatching { first.requestFocus() }
        }
        Box(Modifier.fillMaxSize().background(Palette.Background)) {
            HeroBackdrop(game, dim = 0.7f)
            Column(Modifier.fillMaxSize().padding(horizontal = 40.dp)) {
                Column(
                    Modifier
                        .weight(1f)
                        .align(Alignment.CenterHorizontally)
                        .widthIn(max = 900.dp)
                        .verticalScroll(rememberScrollState())
                        .padding(top = 20.dp, bottom = 16.dp),
                    verticalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    Text(game.name, style = MaterialTheme.typography.labelLarge, color = Palette.Muted)
                    Text(stringResource(R.string.game_settings_title), style = MaterialTheme.typography.headlineSmall, color = Palette.Text)
                    GameOptions(first)
                    Overrides(if (hasGameOptions()) null else first)
                }
                ButtonHints(
                    listOf("A" to stringResource(R.string.hint_select), "B" to stringResource(R.string.hint_back)),
                    Modifier.padding(bottom = 6.dp),
                )
            }
        }
    }

    private val options = SettingsStore.Companion.let { f ->
        listOf(
            f.FEATURE_PERF_OVERLAY, f.FEATURE_SKIP_INTRO, f.FEATURE_DUAL_SCREEN, f.FEATURE_TOP_HUD,
            f.FEATURE_WIDE_ASPECT, f.FEATURE_DIRECT_PRESENT, f.FEATURE_PERFORMANCE_MODE,
        )
    }

    private fun hasGameOptions() = options.any(game::has)

    /** The game's own options: only those its game.json "features" lists. [first] goes on the first row. */
    @Composable
    private fun GameOptions(first: FocusRequester) {
        if (!hasGameOptions()) return
        val s = remember { SettingsStore(this, game) }
        val f = SettingsStore.Companion
        var focusTaken = false
        fun focus(): Modifier = if (focusTaken) Modifier else Modifier.focusRequester(first).also { focusTaken = true }
        SectionHeader(stringResource(R.string.game_settings))
        val note = " (takes effect on next game launch)"
        if (s.has(f.FEATURE_PERF_OVERLAY)) {
            var mode by remember { mutableStateOf(s.perfOverlayMode) }
            ChoiceRow(
                stringResource(R.string.settings_perf_overlay),
                options = stringArrayResource(R.array.settings_perf_overlay_modes).toList(),
                selected = mode.ordinal,
                subtitle = stringResource(R.string.settings_perf_overlay_subtitle),
                modifier = focus(),
                onSelect = {
                    mode = SettingsStore.PerfOverlayMode.entries[it]
                    s.perfOverlayMode = mode
                    LauncherLog.log("Settings: perf overlay → ${mode.name.lowercase()}$note")
                },
            )
        }
        if (s.has(f.FEATURE_SKIP_INTRO)) {
            var v by remember { mutableStateOf(s.skipIntro) }
            ToggleRow(stringResource(R.string.settings_skip_intro), v, {
                v = it; s.skipIntro = it; LauncherLog.log("Settings: skip intro → $it$note")
            }, subtitle = stringResource(R.string.settings_skip_intro_subtitle), modifier = focus())
        }
        var dual by remember { mutableStateOf(s.dualScreen) }
        if (s.has(f.FEATURE_DUAL_SCREEN)) {
            ToggleRow(stringResource(R.string.settings_dual_screen), dual, {
                dual = it; s.dualScreen = it; LauncherLog.log("Settings: dual screen → $it (next game launch; requires DualScreen build)")
            }, subtitle = stringResource(R.string.settings_dual_screen_subtitle), modifier = focus())
        }
        if (s.has(f.FEATURE_TOP_HUD)) {
            var v by remember { mutableStateOf(s.showTopHud) }
            ToggleRow(stringResource(R.string.settings_show_top_hud), v, {
                v = it; s.showTopHud = it; LauncherLog.log("Settings: show health HUD on top screen → $it$note")
            }, subtitle = stringResource(R.string.settings_show_top_hud_subtitle),
                enabled = !s.has(f.FEATURE_DUAL_SCREEN) || dual, modifier = focus())
        }
        if (s.has(f.FEATURE_WIDE_ASPECT)) {
            var v by remember { mutableStateOf(s.wideAspect) }
            ToggleRow(stringResource(R.string.settings_wide_aspect), v, {
                v = it; s.wideAspect = it; LauncherLog.log("Settings: unlock aspect ratio → $it$note")
            }, subtitle = stringResource(R.string.settings_wide_aspect_subtitle), modifier = focus())
        }
        if (s.has(f.FEATURE_DIRECT_PRESENT)) {
            var v by remember { mutableStateOf(s.directPresent) }
            ToggleRow(stringResource(R.string.settings_direct_present), v, {
                v = it; s.directPresent = it; LauncherLog.log("Settings: direct present → $it$note")
            }, subtitle = stringResource(R.string.settings_direct_present_subtitle), modifier = focus())
        }
        if (s.has(f.FEATURE_PERFORMANCE_MODE)) {
            var v by remember { mutableStateOf(s.performanceMode) }
            ToggleRow(stringResource(R.string.settings_performance_mode), v, {
                v = it; s.performanceMode = it; LauncherLog.log("Settings: performance mode → $it$note")
            }, subtitle = stringResource(R.string.settings_performance_mode_subtitle), modifier = focus())
        }
    }

    /** The launcher-wide settings this game overrides. [first], when given, goes on the first row. */
    @Composable
    private fun Overrides(first: FocusRequester?) {
        val s = remember { SettingsStore(this, game) }
        SectionHeader(stringResource(R.string.game_overrides))
        Text(
            stringResource(R.string.game_overrides_note),
            style = MaterialTheme.typography.bodyMedium,
            color = Palette.Dim,
            modifier = Modifier.padding(horizontal = 4.dp, vertical = 2.dp),
        )
        if (game.steam != null || game.gog != null) {
            var choice by remember { mutableStateOf(s.cloudSyncOverride) }
            val global = s.cloudSync
            val labels = listOf(
                stringResource(R.string.game_override_default, stringResource(if (global) R.string.game_override_on else R.string.game_override_off)),
                stringResource(R.string.game_override_on),
                stringResource(R.string.game_override_off),
            )
            ChoiceRow(
                stringResource(R.string.gs_cloud_sync),
                options = labels,
                selected = when (choice) { null -> 0; true -> 1; false -> 2 },
                subtitle = stringResource(R.string.game_override_cloud_subtitle),
                modifier = if (first != null) Modifier.focusRequester(first) else Modifier,
                onSelect = {
                    choice = when (it) { 1 -> true; 2 -> false; else -> null }
                    s.cloudSyncOverride = choice
                    LauncherLog.log("Settings: ${game.id} cloud sync → ${choice ?: "default"}")
                },
            )
        } else {
            Text(
                stringResource(R.string.game_overrides_none),
                style = MaterialTheme.typography.bodyMedium,
                color = Palette.Muted,
                modifier = Modifier.padding(horizontal = 4.dp),
            )
        }
    }
}
