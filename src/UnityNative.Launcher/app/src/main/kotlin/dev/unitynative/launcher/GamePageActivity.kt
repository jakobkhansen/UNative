// GamePageActivity -- one game: play it, port it, and everything about it.
//
// The hero art fills the screen behind the game's logo and one big button,
// which is whatever the game needs next: Play when it is built and its files
// are here, otherwise Port / Resume porting / Rebuild, which hand over to the
// porting screen (SetupActivity) and its progress. Under it, the game's cloud
// saves; beside it, the game's own settings (only those its game.json
// "features" lists), its mods, a home-screen shortcut, the logs and Uninstall.
//
// "Play" is GameLauncher, the same path Home's A and a shortcut take.

package dev.unitynative.launcher

import android.app.AlertDialog
import android.content.Intent
import android.os.Bundle
import android.widget.CheckBox
import android.widget.FrameLayout
import androidx.activity.compose.setContent
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.Build
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.withFrameNanos
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.res.stringArrayResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.lifecycle.lifecycleScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

class GamePageActivity : PadActivity() {

    companion object {
        const val EXTRA_GAME_ID = "dev.unitynative.launcher.extra.GAME_ID"
    }

    private lateinit var game: Game
    private lateinit var launcher: GameLauncher

    /** What the big button does; null while it is being worked out. */
    private enum class Primary { PLAY, PORT, RESUME, REBUILD, PORTING }

    private var primary by mutableStateOf<Primary?>(null)
    private var hasBuild by mutableStateOf(false)
    private var refreshTick by mutableIntStateOf(0)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val found = intent.getStringExtra(EXTRA_GAME_ID)?.let(Games::get)
        if (found == null) {
            LauncherLog.log("game page: no game \"${intent.getStringExtra(EXTRA_GAME_ID)}\"")
            finish()
            return
        }
        game = found
        Games.select(this, game.id)
        launcher = GameLauncher(this)
        setContent { UnityNativeTheme { Page() } }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        val id = intent.getStringExtra(EXTRA_GAME_ID)
        if (id != null && id != game.id) {
            // Another game's page asked for over this one: start afresh.
            finish()
            startActivity(intent)
        }
    }

    override fun onResume() {
        super.onResume()
        // Home, or a shortcut, may have selected another game since.
        Games.select(this, game.id)
        launcher.onResume()
        refreshTick++
        refresh()
    }

    /** Works out the big button: the full check, off the main thread. */
    private fun refresh() {
        lifecycleScope.launch {
            val (quick, playable, built) = withContext(Dispatchers.IO) {
                Triple(GameStatus.quick(this@GamePageActivity, game), GameStatus.playable(this@GamePageActivity, game),
                    BuildReset.hasBuild(this@GamePageActivity))
            }
            hasBuild = built
            primary = when {
                quick == GameState.PORTING -> Primary.PORTING
                playable -> Primary.PLAY
                quick == GameState.READY -> Primary.REBUILD
                quick == GameState.INCOMPLETE -> Primary.RESUME
                else -> Primary.PORT
            }
        }
    }

    private fun onPrimary() {
        Games.select(this, game.id)
        when (primary) {
            Primary.PLAY -> launcher.play()
            Primary.PORTING -> startActivity(
                Intent(this, SetupActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_REORDER_TO_FRONT),
            )
            Primary.PORT, Primary.RESUME, Primary.REBUILD -> startActivity(Intent(this, SetupActivity::class.java))
            null -> Unit
        }
    }

    // ── Uninstall ──────────────────────────────────────────────────────

    private fun confirmUninstall() {
        val box = CheckBox(this).apply { setText(R.string.game_uninstall_files) }
        val inset = (20 * resources.displayMetrics.density).toInt()
        val holder = FrameLayout(this).apply {
            setPadding(inset, inset / 2, inset, 0)
            addView(box)
        }
        AlertDialog.Builder(this)
            .setTitle(getString(R.string.game_uninstall_title, game.name))
            .setMessage(R.string.game_uninstall_message)
            .setView(holder)
            .setNegativeButton(R.string.settings_cancel, null)
            .setPositiveButton(R.string.game_uninstall_confirm) { _, _ -> uninstall(box.isChecked) }
            .show()
    }

    private fun uninstall(removeGameFiles: Boolean) {
        Games.select(this, game.id)
        val progress = AlertDialog.Builder(this)
            .setMessage(R.string.game_uninstall_working)
            .setCancelable(false)
            .show()
        lifecycleScope.launch {
            // Gigabytes over thousands of files, and not cancellable: a half
            // deleted build is the state this exists to get out of.
            val result = withContext(Dispatchers.IO) {
                runCatching { BuildReset.clear(this@GamePageActivity, removeGameFiles) }
            }
            result.exceptionOrNull()?.let { LauncherLog.log("could not uninstall ${game.id}", it) }
            runCatching { progress.dismiss() }
            if (isFinishing || isDestroyed) return@launch
            AlertDialog.Builder(this@GamePageActivity)
                .setMessage(
                    result.fold(
                        { getString(R.string.game_uninstall_done, DiskUsage.format(it)) },
                        { getString(R.string.game_uninstall_failed, it.message ?: it.javaClass.simpleName) },
                    ),
                )
                .setPositiveButton(android.R.string.ok, null)
                .show()
            refreshTick++
            refresh()
        }
    }

    private fun addShortcut() {
        val ok = Shortcuts.pin(this, game)
        if (!ok) {
            AlertDialog.Builder(this)
                .setMessage(R.string.game_shortcut_unsupported)
                .setPositiveButton(android.R.string.ok, null)
                .show()
        }
    }

    // ── UI ─────────────────────────────────────────────────────────────

    @Composable
    private fun Page() {
        Box(Modifier.fillMaxSize().background(Palette.Background)) {
            HeroBackdrop(game, dim = 0.35f, fadeStart = true)
            Column(Modifier.fillMaxSize()) {
                Row(Modifier.weight(1f).fillMaxWidth().padding(horizontal = 40.dp)) {
                    LeftColumn(Modifier.weight(1f).fillMaxHeight())
                    Spacer(Modifier.width(32.dp))
                    RightColumn(Modifier.weight(1f).fillMaxHeight())
                }
                ButtonHints(
                    listOf("A" to stringResource(R.string.hint_select), "B" to stringResource(R.string.hint_back)),
                    Modifier.padding(start = 16.dp, bottom = 6.dp),
                )
            }
        }
    }

    @Composable
    private fun LeftColumn(modifier: Modifier) {
        val playRequester = remember { FocusRequester() }
        val p = primary
        LaunchedEffect(p != null) {
            if (p != null) {
                withFrameNanos { }
                runCatching { playRequester.requestFocus() }
            }
        }
        Column(
            modifier.verticalScroll(rememberScrollState()).padding(top = 16.dp, bottom = 16.dp),
            verticalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            GameLogo(game, maxHeight = 84.dp, modifier = Modifier.widthIn(max = 380.dp))
            if (game.developer.isNotEmpty()) {
                Text(stringResource(R.string.game_by, game.developer), style = MaterialTheme.typography.bodyLarge, color = Palette.Muted)
            }
            Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                ActionButton(
                    text = stringResource(
                        when (p) {
                            Primary.PLAY -> R.string.game_play
                            Primary.PORT -> R.string.game_port
                            Primary.RESUME -> R.string.game_resume_port
                            Primary.REBUILD -> R.string.game_rebuild
                            Primary.PORTING -> R.string.game_porting
                            null -> R.string.game_checking
                        },
                    ),
                    icon = if (p == Primary.PLAY) Icons.Filled.PlayArrow else Icons.Filled.Build,
                    onClick = ::onPrimary,
                    style = ButtonStyle.PRIMARY,
                    large = true,
                    enabled = p != null,
                    focusRequester = playRequester,
                    modifier = Modifier.weight(1f),
                )
                if (launcher.busy != null) {
                    Spacer(Modifier.width(16.dp))
                    CircularProgressIndicator(Modifier.size(26.dp), color = Palette.Text, strokeWidth = 3.dp)
                }
            }
            CloudCard()
        }
    }

    @Composable
    private fun CloudCard() {
        val account = launcher.account
        val busy = launcher.busy
        val settings = remember { SettingsStore(this, game) }
        Column(
            Modifier
                .fillMaxWidth()
                .clip(RoundedCornerShape(14.dp))
                .background(Palette.Surface.copy(alpha = 0.8f))
                .padding(16.dp),
            verticalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            Text(stringResource(R.string.game_cloud), style = MaterialTheme.typography.titleMedium, color = Palette.Text)
            val status = when {
                busy != null -> busyLabel(busy)
                game.steam == null && game.gog == null -> stringResource(R.string.game_cloud_no_store)
                account == null -> stringResource(R.string.game_cloud_signed_out)
                !account.syncs(game) -> stringResource(R.string.game_cloud_unsupported, game.shortName, account.label)
                account is CloudAccount.Steam -> stringResource(R.string.game_cloud_steam, account.credentials.accountName)
                else -> stringResource(R.string.game_cloud_gog)
            }
            Text(status, style = MaterialTheme.typography.bodyMedium, color = Palette.Muted)
            if (busy != null) {
                launcher.progress?.let {
                    Text(it, style = MaterialTheme.typography.bodyMedium, color = Palette.Dim, maxLines = 2, overflow = TextOverflow.Ellipsis)
                }
            } else if (account != null && account.syncs(game)) {
                val tick = refreshTick
                val auto = remember(tick) {
                    val off = getString(R.string.game_cloud_auto_off)
                    getString(
                        R.string.game_cloud_auto,
                        if (settings.autoPull) getString(R.string.game_cloud_auto_download) else off,
                        if (settings.autoPush) getString(R.string.game_cloud_auto_upload) else off,
                    )
                }
                Text(auto, style = MaterialTheme.typography.bodyMedium, color = Palette.Dim)
            }
            Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                if (account != null && account.syncs(game)) {
                    ActionButton("↓  " + stringResource(R.string.game_cloud_download), onClick = { launcher.pull() }, enabled = busy == null)
                    ActionButton("↑  " + stringResource(R.string.game_cloud_upload), onClick = { launcher.push() }, enabled = busy == null)
                } else if (account == null && (game.steam != null || game.gog != null)) {
                    ActionButton(
                        stringResource(R.string.game_cloud_sign_in),
                        onClick = { startActivity(Intent(this@GamePageActivity, SettingsActivity::class.java)) },
                    )
                }
            }
        }
    }

    @Composable
    private fun RightColumn(modifier: Modifier) {
        Column(
            modifier.verticalScroll(rememberScrollState()).padding(top = 20.dp, bottom = 16.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            GameSettings()
            SectionHeader(stringResource(R.string.game_manage))
            if ("mods" in game.recipe) {
                SettingRow(
                    stringResource(R.string.game_mods),
                    subtitle = stringResource(R.string.game_mods_subtitle),
                    onClick = {
                        Games.select(this@GamePageActivity, game.id)
                        startActivity(Intent(this@GamePageActivity, ModsActivity::class.java))
                    },
                )
            }
            SettingRow(
                stringResource(R.string.game_shortcut),
                subtitle = stringResource(R.string.game_shortcut_subtitle),
                onClick = ::addShortcut,
            ) {
                androidx.compose.material3.Icon(Icons.Filled.Add, contentDescription = null, tint = Palette.Text)
            }
            SettingRow(
                stringResource(R.string.game_logs),
                subtitle = stringResource(R.string.game_logs_subtitle),
                onClick = { startActivity(Intent(this@GamePageActivity, LogActivity::class.java)) },
            )
            SettingRow(
                stringResource(R.string.game_uninstall),
                subtitle = stringResource(R.string.game_uninstall_subtitle),
                enabled = hasBuild && primary != Primary.PORTING && launcher.busy == null,
                onClick = ::confirmUninstall,
            )
        }
    }

    /** The game's own options: only those its game.json "features" lists. */
    @Composable
    private fun GameSettings() {
        val s = remember { SettingsStore(this, game) }
        val tick = refreshTick
        val f = SettingsStore.Companion
        if (listOf(
                f.FEATURE_PERF_OVERLAY, f.FEATURE_SKIP_INTRO, f.FEATURE_DUAL_SCREEN, f.FEATURE_TOP_HUD,
                f.FEATURE_WIDE_ASPECT, f.FEATURE_DIRECT_PRESENT, f.FEATURE_PERFORMANCE_MODE,
            ).none(s::has)
        ) return
        SectionHeader(stringResource(R.string.game_settings))
        val note = " (takes effect on next game launch)"
        if (s.has(f.FEATURE_PERF_OVERLAY)) {
            var mode by remember(tick) { mutableStateOf(s.perfOverlayMode) }
            ChoiceRow(
                stringResource(R.string.settings_perf_overlay),
                options = stringArrayResource(R.array.settings_perf_overlay_modes).toList(),
                selected = mode.ordinal,
                subtitle = stringResource(R.string.settings_perf_overlay_subtitle),
                onSelect = {
                    mode = SettingsStore.PerfOverlayMode.entries[it]
                    s.perfOverlayMode = mode
                    LauncherLog.log("Settings: perf overlay → ${mode.name.lowercase()}$note")
                },
            )
        }
        if (s.has(f.FEATURE_SKIP_INTRO)) {
            var v by remember(tick) { mutableStateOf(s.skipIntro) }
            ToggleRow(stringResource(R.string.settings_skip_intro), v, {
                v = it; s.skipIntro = it; LauncherLog.log("Settings: skip intro → $it$note")
            }, subtitle = stringResource(R.string.settings_skip_intro_subtitle))
        }
        var dual by remember(tick) { mutableStateOf(s.dualScreen) }
        if (s.has(f.FEATURE_DUAL_SCREEN)) {
            ToggleRow(stringResource(R.string.settings_dual_screen), dual, {
                dual = it; s.dualScreen = it; LauncherLog.log("Settings: dual screen → $it (next game launch; requires DualScreen build)")
            }, subtitle = stringResource(R.string.settings_dual_screen_subtitle))
        }
        if (s.has(f.FEATURE_TOP_HUD)) {
            var v by remember(tick) { mutableStateOf(s.showTopHud) }
            ToggleRow(stringResource(R.string.settings_show_top_hud), v, {
                v = it; s.showTopHud = it; LauncherLog.log("Settings: show health HUD on top screen → $it$note")
            }, subtitle = stringResource(R.string.settings_show_top_hud_subtitle),
                enabled = !s.has(f.FEATURE_DUAL_SCREEN) || dual)
        }
        if (s.has(f.FEATURE_WIDE_ASPECT)) {
            var v by remember(tick) { mutableStateOf(s.wideAspect) }
            ToggleRow(stringResource(R.string.settings_wide_aspect), v, {
                v = it; s.wideAspect = it; LauncherLog.log("Settings: unlock aspect ratio → $it$note")
            }, subtitle = stringResource(R.string.settings_wide_aspect_subtitle))
        }
        if (s.has(f.FEATURE_DIRECT_PRESENT)) {
            var v by remember(tick) { mutableStateOf(s.directPresent) }
            ToggleRow(stringResource(R.string.settings_direct_present), v, {
                v = it; s.directPresent = it; LauncherLog.log("Settings: direct present → $it$note")
            }, subtitle = stringResource(R.string.settings_direct_present_subtitle))
        }
        if (s.has(f.FEATURE_PERFORMANCE_MODE)) {
            var v by remember(tick) { mutableStateOf(s.performanceMode) }
            ToggleRow(stringResource(R.string.settings_performance_mode), v, {
                v = it; s.performanceMode = it; LauncherLog.log("Settings: performance mode → $it$note")
            }, subtitle = stringResource(R.string.settings_performance_mode_subtitle))
        }
    }
}
