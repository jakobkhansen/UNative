// AchievementsActivity — every achievement of one game.
//
// Unlocked first, newest first, with the date; then the locked ones, the most
// common first, with a progress bar where the game keeps one; then the hidden
// ones still locked, which stay a single "N hidden achievements" row until Y
// (or A on that row) shows them -- for this visit only, as Steam does. An
// unlock this device has and Steam does not yet says so. Opening the screen
// syncs with Steam.

package dev.unative.launcher

import android.os.Bundle
import androidx.activity.compose.setContent
import androidx.compose.animation.animateColorAsState
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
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
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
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
import androidx.compose.ui.res.pluralStringResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import java.util.Locale

class AchievementsActivity : PadActivity() {

    companion object {
        const val EXTRA_GAME_ID = "dev.unative.launcher.extra.ACHIEVEMENTS_GAME_ID"
    }

    private lateinit var game: Game
    private var revealed by mutableStateOf(false)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val found = intent.getStringExtra(EXTRA_GAME_ID)?.let(Games::get)
        if (found == null) {
            finish()
            return
        }
        game = found
        setContent { UNativeTheme { Screen() } }
    }

    override fun onResume() {
        super.onResume()
        AchievementSync.start(this, game, "achievements opened", force = true)
    }

    override fun onPadButton(button: PadButton): Boolean = when (button) {
        PadButton.Y -> { revealed = !revealed; true }
        else -> false
    }

    private enum class Kind { ENTRY, HIDDEN_SUMMARY }

    private data class Line(val kind: Kind, val entry: Achievements.Entry? = null, val hiddenCount: Int = 0)

    @Composable
    private fun Screen() {
        val data by rememberAchievements(game)
        val running by AchievementSync.running.collectAsState()
        val view = data?.view
        val language = remember { Achievements.steamLanguage(Locale.getDefault()) }
        Box(Modifier.fillMaxSize().background(Palette.Background)) {
            HeroBackdrop(game, dim = 0.7f)
            Column(Modifier.fillMaxSize().padding(horizontal = 40.dp)) {
                Header(view, data?.account, game.id in running)
                if (view == null || view.entries.isEmpty()) {
                    Text(
                        stringResource(if (view == null) R.string.achievements_not_loaded else R.string.achievements_none),
                        style = MaterialTheme.typography.bodyLarge,
                        color = Palette.Muted,
                        modifier = Modifier.weight(1f).padding(top = 24.dp),
                    )
                } else {
                    EntryList(view, language, Modifier.weight(1f))
                }
                ButtonHints(
                    listOf(
                        "B" to stringResource(R.string.hint_back),
                        "Y" to stringResource(if (revealed) R.string.achievements_hint_conceal else R.string.achievements_hint_reveal),
                    ),
                    Modifier.padding(bottom = 6.dp),
                )
            }
        }
    }

    @Composable
    private fun Header(view: Achievements.View?, account: String?, syncing: Boolean) {
        Column(Modifier.padding(top = 20.dp, bottom = 12.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Text(game.name, style = MaterialTheme.typography.labelLarge, color = Palette.Muted)
            Text(stringResource(R.string.achievements), style = MaterialTheme.typography.headlineSmall, color = Palette.Text)
            if (view != null && view.entries.isNotEmpty()) {
                val total = view.entries.size
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text(
                        stringResource(R.string.achievements_count_percent, view.unlocked, total, view.unlocked * 100 / total),
                        style = MaterialTheme.typography.bodyLarge,
                        color = Palette.Text,
                    )
                    Spacer(Modifier.width(16.dp))
                    LinearProgressIndicator(
                        progress = { view.unlocked.toFloat() / total },
                        modifier = Modifier.widthIn(max = 320.dp).weight(1f),
                        color = Palette.AccentBright,
                        trackColor = Palette.SurfaceHigh,
                    )
                }
                StatusLine(view, account, syncing)
            }
        }
    }

    @Composable
    private fun EntryList(view: Achievements.View, language: String, modifier: Modifier) {
        val rows = remember(view, revealed) { rows(view) }
        val first = remember { FocusRequester() }
        LaunchedEffect(rows.isNotEmpty()) {
            if (rows.isNotEmpty()) {
                withFrameNanos { }
                runCatching { first.requestFocus() }
            }
        }
        LazyColumn(modifier, contentPadding = PaddingValues(bottom = 12.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            items(rows.size, key = { i -> rows[i].entry?.def?.name ?: "hidden" }) { i ->
                val row = rows[i]
                val m = if (i == 0) Modifier.focusRequester(first) else Modifier
                when (row.kind) {
                    Kind.ENTRY -> EntryRow(row.entry!!, language, m)
                    Kind.HIDDEN_SUMMARY -> HiddenRow(row.hiddenCount, m)
                }
            }
        }
    }

    private fun rows(view: Achievements.View): List<Line> {
        val unlocked = view.entries.filter { it.unlocked }.sortedByDescending { it.unlockedAt }
        val locked = view.entries.filter { !it.unlocked }
        val (hidden, shown) = locked.partition { it.def.hidden }
        val byRarity = compareByDescending<Achievements.Entry> { it.globalPercent ?: -1.0 }
        val out = ArrayList<Line>()
        unlocked.mapTo(out) { Line(Kind.ENTRY, it) }
        shown.sortedWith(byRarity).mapTo(out) { Line(Kind.ENTRY, it) }
        if (hidden.isNotEmpty()) {
            if (revealed) hidden.sortedWith(byRarity).mapTo(out) { Line(Kind.ENTRY, it) }
            else out += Line(Kind.HIDDEN_SUMMARY, hiddenCount = hidden.size)
        }
        return out
    }

    @Composable
    private fun RowFrame(modifier: Modifier, onClick: () -> Unit = {}, content: @Composable () -> Unit) {
        val interaction = remember { MutableInteractionSource() }
        val focused by interaction.collectIsFocusedAsState()
        val fill by animateColorAsState(if (focused) Palette.SurfaceHigh else Palette.Surface.copy(alpha = 0.78f), label = "row")
        val shape = RoundedCornerShape(12.dp)
        Box(
            modifier
                .fillMaxWidth()
                .clip(shape)
                .background(fill)
                .border(BorderStroke(if (focused) 3.dp else 0.dp, if (focused) Palette.Focus else Color.Transparent), shape)
                .padClickable(interaction) { onClick() }
                .padding(horizontal = 14.dp, vertical = 10.dp),
        ) { content() }
    }

    @Composable
    private fun EntryRow(entry: Achievements.Entry, language: String, modifier: Modifier) {
        val d = entry.def
        RowFrame(modifier) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                AchievementIcon(game, entry, 56.dp)
                Spacer(Modifier.width(14.dp))
                Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                    Text(
                        Achievements.text(d.displayName, language).ifEmpty { d.name },
                        style = MaterialTheme.typography.titleMedium,
                        color = if (entry.unlocked) Palette.Text else Palette.Muted,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                    val description = Achievements.text(d.description, language)
                    if (description.isNotEmpty()) {
                        Text(description, style = MaterialTheme.typography.bodyMedium, color = Palette.Dim, maxLines = 2, overflow = TextOverflow.Ellipsis)
                    }
                    entry.progress?.let { (value, max) ->
                        Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.padding(top = 4.dp)) {
                            LinearProgressIndicator(
                                progress = { (value / max).toFloat() },
                                modifier = Modifier.widthIn(max = 260.dp).weight(1f, fill = false),
                                color = Palette.AccentBright,
                                trackColor = Palette.SurfaceHigh,
                            )
                            Spacer(Modifier.width(10.dp))
                            Text("${value.toLong()} / ${max.toLong()}", style = MaterialTheme.typography.labelMedium, color = Palette.Muted)
                        }
                    }
                }
                Spacer(Modifier.width(14.dp))
                Column(horizontalAlignment = Alignment.End, verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    if (entry.waiting) Pill(stringResource(R.string.achievements_waiting_one), Palette.Warn)
                    else if (d.hidden && !entry.unlocked) Pill(stringResource(R.string.achievements_hidden), Palette.Muted)
                    if (entry.unlocked) {
                        Text(
                            if (entry.unlockedAt > 0) stringResource(R.string.achievements_unlocked_on, unlockDate(entry.unlockedAt))
                            else stringResource(R.string.achievements_unlocked),
                            style = MaterialTheme.typography.labelMedium,
                            color = Palette.Ready,
                        )
                    }
                    entry.globalPercent?.let {
                        Text(
                            stringResource(R.string.achievements_global, String.format(Locale.getDefault(), "%.1f", it)),
                            style = MaterialTheme.typography.labelMedium,
                            color = Palette.Dim,
                        )
                    }
                }
            }
        }
    }

    @Composable
    private fun HiddenRow(count: Int, modifier: Modifier) {
        RowFrame(modifier, onClick = { revealed = true }) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Box(Modifier.width(56.dp), contentAlignment = Alignment.Center) {
                    Text("?", style = MaterialTheme.typography.headlineSmall, color = Palette.Muted)
                }
                Spacer(Modifier.width(14.dp))
                Column(Modifier.weight(1f)) {
                    Text(pluralStringResource(R.plurals.achievements_hidden_count, count, count), style = MaterialTheme.typography.titleMedium, color = Palette.Muted)
                    Text(stringResource(R.string.achievements_hidden_reveal), style = MaterialTheme.typography.bodyMedium, color = Palette.Dim)
                }
            }
        }
    }
}
