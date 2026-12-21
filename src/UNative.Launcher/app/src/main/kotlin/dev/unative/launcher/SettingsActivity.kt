// SettingsActivity -- the launcher's own settings, for every game.
//
//   Accounts      Steam and GOG: sign in (LoginActivity, GogLoginActivity) and
//                 out. One at a time; see CloudAccount. Whether Steam shows the
//                 game being played (SettingsStore.steamPresence; SteamPresence).
//   Cloud saves   one switch: download before a game starts and upload after
//                 it exits (SettingsStore.cloudSync; GameLauncher acts on it).
//   Storage       what each game takes, and the build cache, which can go.
//   Support       the logs.
//   About         the version, and the licences of what ships (assets/notices).
//
// A game's own options live on its page (GamePageActivity), not here.

package dev.unative.launcher

import android.app.AlertDialog
import android.content.Intent
import android.os.Bundle
import androidx.activity.compose.BackHandler
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.focusable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.interaction.collectIsFocusedAsState
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.width
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.withFrameNanos
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.lifecycleScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

class SettingsActivity : PadActivity() {

    private lateinit var settings: SettingsStore

    /** Which page is up: the settings, the list of licences, or one licence. */
    private sealed class Page {
        object Main : Page()
        object Licences : Page()
        data class Licence(val file: String) : Page()
    }

    private var page by mutableStateOf<Page>(Page.Main)
    private var tick by mutableIntStateOf(0)
    private var gogSigningIn by mutableStateOf(false)

    private val sizes = mutableStateMapOf<String, Long>()
    private var cacheSize by mutableStateOf<Long?>(null)
    private var clearingCache by mutableStateOf(false)

    /** Clearing the cache is not offered under a running build: it deletes the tools the build is using. */
    private lateinit var builds: BuildStatusWatcher

    private val steamLogin = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) { result ->
        val data = result.data
        val name = data?.getStringExtra(LoginActivity.EXTRA_ACCOUNT)
        val token = data?.getStringExtra(LoginActivity.EXTRA_TOKEN)
        if (result.resultCode != RESULT_OK || name.isNullOrEmpty() || token.isNullOrEmpty()) {
            LauncherLog.log("Login cancelled")
        } else {
            CloudAccount.signedInToSteam(this, TokenStore.Credentials(name, token))
        }
        tick++
    }

    private val gogLogin = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) { result ->
        val code = result.data?.getStringExtra(GogLoginActivity.EXTRA_CODE)
        if (result.resultCode != RESULT_OK || code.isNullOrEmpty()) {
            LauncherLog.log("GOG sign-in cancelled")
            return@registerForActivityResult
        }
        gogSigningIn = true
        lifecycleScope.launch {
            try {
                GogAuth.authenticateWithCode(this@SettingsActivity, code)
                CloudAccount.signedInToGog(this@SettingsActivity)
            } catch (t: Throwable) {
                LauncherLog.log("GOG sign-in failed: ${t.message ?: t.javaClass.simpleName}")
            } finally {
                gogSigningIn = false
                tick++
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        settings = SettingsStore(this)
        builds = BuildStatusWatcher(this)
        setContent { UNativeTheme { Screen() } }
    }

    override fun onResume() {
        super.onResume()
        tick++
        measure()
    }

    private fun measure() {
        lifecycleScope.launch {
            for (game in Games.visible()) {
                sizes[game.id] = withContext(Dispatchers.IO) { DiskUsage.game(this@SettingsActivity, game) }
            }
            cacheSize = withContext(Dispatchers.IO) { DiskUsage.cache(this@SettingsActivity) }
        }
    }

    // ── Accounts ───────────────────────────────────────────────────────

    private fun signOut(account: CloudAccount) {
        AlertDialog.Builder(this)
            .setTitle(getString(R.string.sign_out_title, account.label))
            .setMessage(R.string.sign_out_message)
            .setPositiveButton(R.string.sign_out_confirm) { _, _ ->
                CloudAccount.signOut(this, account)
                tick++
            }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }

    // ── Build cache ────────────────────────────────────────────────────

    private fun confirmClearCache() {
        AlertDialog.Builder(this)
            .setTitle(R.string.settings_clear_cache_title)
            .setMessage(R.string.settings_clear_cache_message)
            .setNegativeButton(R.string.settings_cancel, null)
            .setPositiveButton(R.string.settings_clear_cache_confirm) { _, _ -> clearCache() }
            .show()
    }

    /**
     * Every game's cache. BuildReset acts on the current game, so each is
     * selected in turn and the one that was current is selected again after.
     */
    private fun clearCache() {
        clearingCache = true
        val before = Games.current.id
        lifecycleScope.launch {
            val result = withContext(Dispatchers.IO) {
                runCatching {
                    var freed = 0L
                    try {
                        for (game in Games.all()) {
                            Games.select(this@SettingsActivity, game.id)
                            freed += BuildReset.clearCache(this@SettingsActivity)
                        }
                    } finally {
                        Games.select(this@SettingsActivity, before)
                    }
                    freed
                }
            }
            result.exceptionOrNull()?.let { LauncherLog.log("could not clear the build cache", it) }
            clearingCache = false
            if (isFinishing || isDestroyed) return@launch
            AlertDialog.Builder(this@SettingsActivity)
                .setMessage(
                    result.fold(
                        { getString(R.string.settings_clear_cache_done, (it / 1024 / 1024).toInt()) },
                        { getString(R.string.settings_clear_cache_failed, it.message ?: it.javaClass.simpleName) },
                    ),
                )
                .setPositiveButton(android.R.string.ok, null)
                .show()
            measure()
        }
    }

    // ── UI ─────────────────────────────────────────────────────────────

    @Composable
    private fun Screen() {
        BackHandler(enabled = page != Page.Main) {
            page = when (page) {
                is Page.Licence -> Page.Licences
                else -> Page.Main
            }
        }
        Box(Modifier.fillMaxSize().background(Palette.Background)) {
            Column(Modifier.fillMaxSize()) {
                Text(
                    when (val p = page) {
                        Page.Main -> stringResource(R.string.gs_title)
                        Page.Licences -> stringResource(R.string.gs_licences)
                        is Page.Licence -> p.file
                    },
                    style = MaterialTheme.typography.headlineSmall,
                    color = Palette.Text,
                    modifier = Modifier.padding(start = 40.dp, top = 20.dp, bottom = 4.dp),
                )
                Box(Modifier.weight(1f).fillMaxWidth()) {
                    when (val p = page) {
                        Page.Main -> MainPage()
                        Page.Licences -> LicencesPage()
                        is Page.Licence -> LicencePage(p.file)
                    }
                }
                ButtonHints(
                    listOf("A" to stringResource(R.string.hint_select), "B" to stringResource(R.string.hint_back)),
                    Modifier.padding(start = 16.dp, bottom = 6.dp),
                )
            }
        }
    }

    @Composable
    private fun MainPage() {
        val first = remember { FocusRequester() }
        LaunchedEffect(Unit) {
            withFrameNanos { }
            runCatching { first.requestFocus() }
        }
        val t = tick
        val steam = remember(t) { TokenStore(this).read() }
        val gog = remember(t) { GogAuth.isSignedIn(this) }
        LazyColumn(
            Modifier.fillMaxSize(),
            contentPadding = PaddingValues(horizontal = 40.dp, vertical = 8.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            item { SectionHeader(stringResource(R.string.gs_accounts)) }
            item {
                SettingRow(
                    stringResource(R.string.gs_steam),
                    modifier = Modifier.focusRequester(first),
                    subtitle = steam?.let { stringResource(R.string.gs_signed_in_as, it.accountName) }
                        ?: stringResource(R.string.gs_signed_out),
                    onClick = {
                        if (steam != null) signOut(CloudAccount.Steam(steam))
                        else steamLogin.launch(Intent(this@SettingsActivity, LoginActivity::class.java))
                    },
                ) { TrailingLabel(stringResource(if (steam != null) R.string.gs_sign_out else R.string.gs_sign_in)) }
            }
            item {
                SettingRow(
                    stringResource(R.string.gs_gog),
                    subtitle = when {
                        gogSigningIn -> stringResource(R.string.gs_signing_in)
                        gog -> stringResource(R.string.gs_signed_in)
                        else -> stringResource(R.string.gs_signed_out)
                    },
                    enabled = !gogSigningIn,
                    onClick = {
                        if (gog) signOut(CloudAccount.Gog)
                        else gogLogin.launch(Intent(this@SettingsActivity, GogLoginActivity::class.java))
                    },
                ) { TrailingLabel(stringResource(if (gog) R.string.gs_sign_out else R.string.gs_sign_in)) }
            }
            item {
                Text(
                    stringResource(R.string.gs_accounts_note),
                    style = MaterialTheme.typography.bodyMedium,
                    color = Palette.Dim,
                    modifier = Modifier.padding(horizontal = 4.dp),
                )
            }
            item {
                var v by remember { mutableStateOf(settings.steamPresence) }
                ToggleRow(stringResource(R.string.gs_steam_presence), v, {
                    v = it; settings.steamPresence = it; LauncherLog.log("Settings: Steam status → $it")
                }, subtitle = stringResource(R.string.gs_steam_presence_subtitle))
            }

            item { SectionHeader(stringResource(R.string.gs_cloud)) }
            item {
                var v by remember { mutableStateOf(settings.cloudSync) }
                ToggleRow(stringResource(R.string.gs_cloud_sync), v, {
                    v = it; settings.cloudSync = it; LauncherLog.log("Settings: cloud sync → $it")
                }, subtitle = stringResource(R.string.gs_cloud_sync_subtitle))
            }

            item { SectionHeader(stringResource(R.string.gs_storage)) }
            items(Games.visible(), key = { it.id }) { game ->
                SettingRow(
                    game.name,
                    subtitle = stringResource(R.string.gs_storage_game),
                ) {
                    TrailingLabel(sizes[game.id]?.let(DiskUsage::format) ?: stringResource(R.string.gs_calculating))
                }
            }
            item {
                SettingRow(
                    stringResource(R.string.gs_cache),
                    subtitle = stringResource(R.string.gs_cache_subtitle),
                    enabled = !clearingCache && builds.running == null && (cacheSize ?: 0L) > 0L,
                    onClick = ::confirmClearCache,
                ) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        TrailingLabel(
                            when {
                                clearingCache -> stringResource(R.string.settings_clear_cache_working)
                                else -> cacheSize?.let(DiskUsage::format) ?: stringResource(R.string.gs_calculating)
                            },
                        )
                        Spacer(Modifier.width(12.dp))
                        TrailingLabel(stringResource(R.string.gs_cache_clear), accent = true)
                    }
                }
            }

            item { SectionHeader(stringResource(R.string.gs_support)) }
            item {
                SettingRow(
                    stringResource(R.string.gs_logs),
                    subtitle = stringResource(R.string.gs_logs_subtitle),
                    onClick = { startActivity(Intent(this@SettingsActivity, LogActivity::class.java)) },
                )
            }

            item { SectionHeader(stringResource(R.string.gs_about)) }
            item {
                val version = remember {
                    runCatching { packageManager.getPackageInfo(packageName, 0).versionName }.getOrNull() ?: "?"
                }
                SettingRow(
                    stringResource(R.string.gs_version, version),
                    subtitle = stringResource(R.string.gs_version_subtitle),
                )
            }
            item {
                SettingRow(
                    stringResource(R.string.gs_licences),
                    subtitle = stringResource(R.string.gs_licences_subtitle),
                    onClick = { page = Page.Licences },
                )
            }
        }
    }

    @Composable
    private fun TrailingLabel(text: String, accent: Boolean = false) {
        Text(
            text,
            style = MaterialTheme.typography.labelLarge,
            color = if (accent) Palette.AccentBright else Palette.Text,
        )
    }

    @Composable
    private fun LicencesPage() {
        val files = remember { assets.list("notices").orEmpty().sorted() }
        val first = remember { FocusRequester() }
        LaunchedEffect(Unit) {
            withFrameNanos { }
            runCatching { first.requestFocus() }
        }
        LazyColumn(
            Modifier.fillMaxSize(),
            contentPadding = PaddingValues(horizontal = 40.dp, vertical = 12.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            items(files.size) { i ->
                SettingRow(
                    files[i],
                    modifier = if (i == 0) Modifier.focusRequester(first) else Modifier,
                    onClick = { page = Page.Licence(files[i]) },
                )
            }
        }
    }

    /**
     * One licence, a paragraph per row. Each paragraph takes focus in turn, so
     * the D-pad scrolls the text and the focused one is always marked.
     */
    @Composable
    private fun LicencePage(file: String) {
        val paragraphs = remember(file) {
            runCatching { assets.open("notices/$file").bufferedReader().use { it.readText() } }
                .getOrDefault("")
                .split(Regex("\\n\\s*\\n"))
                .map { it.trim() }
                .filter { it.isNotEmpty() }
        }
        val first = remember { FocusRequester() }
        LaunchedEffect(file) {
            withFrameNanos { }
            runCatching { first.requestFocus() }
        }
        LazyColumn(
            Modifier.fillMaxSize(),
            contentPadding = PaddingValues(horizontal = 40.dp, vertical = 12.dp),
            verticalArrangement = Arrangement.spacedBy(4.dp),
        ) {
            items(paragraphs.size) { i ->
                val interaction = remember { MutableInteractionSource() }
                val focused by interaction.collectIsFocusedAsState()
                val shape = RoundedCornerShape(8.dp)
                Text(
                    paragraphs[i],
                    style = MaterialTheme.typography.bodyMedium.copy(fontFamily = FontFamily.Monospace, fontSize = 13.sp),
                    color = if (focused) Palette.Text else Palette.Muted,
                    modifier = Modifier
                        .fillMaxWidth()
                        .widthIn(max = 900.dp)
                        .let { if (i == 0) it.focusRequester(first) else it }
                        .clip(shape)
                        .background(if (focused) Palette.Surface else Color.Transparent)
                        .border(if (focused) 2.dp else 0.dp, if (focused) Palette.Dim else Color.Transparent, shape)
                        .focusable(interactionSource = interaction)
                        .padding(10.dp),
                )
            }
        }
    }
}
