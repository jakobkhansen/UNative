// The achievements on screen: an achievement's icon, the card on a game's page
// and the data both read. See AchievementsActivity for the whole list.
//
// Everything is read from disk (Achievements.view), so a device that is offline
// shows what it last knew; a sync that finishes bumps AchievementSync.updates
// and whatever is on screen reads again.

package dev.unative.launcher

import android.content.Context
import androidx.compose.animation.animateColorAsState
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.interaction.collectIsFocusedAsState
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.State
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ColorFilter
import androidx.compose.ui.graphics.ColorMatrix
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.pluralStringResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import coil3.compose.AsyncImage
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.io.File

/** What the screens show: the account (null signed out) and its achievements (null before the first fetch). */
data class AchievementsOnDevice(val account: String?, val view: Achievements.View?)

/** [game]'s achievements, read again on [tick] and after every sync. */
@Composable
fun rememberAchievements(game: Game, tick: Int = 0): State<AchievementsOnDevice?> {
    val context = LocalContext.current
    val updates by AchievementSync.updates.collectAsState()
    return produceState<AchievementsOnDevice?>(null, game.id, updates, tick) {
        value = withContext(Dispatchers.IO) { load(context, game) }
    }
}

private fun load(context: Context, game: Game): AchievementsOnDevice {
    val account = AchievementSync.account(context)?.accountName
    val view = runCatching { Achievements.view(context, game, account) }
        .onFailure { LauncherLog.log("achievements: could not read ${game.id}'s: ${it.message}") }
        .getOrNull()
    return AchievementsOnDevice(account, view)
}

private val GREY = ColorFilter.colorMatrix(ColorMatrix().apply { setToSaturation(0f) })

/**
 * The icon of [entry]: its colour icon when unlocked, the grey one when not
 * (or the colour one greyed, for a game that has none). From the device when
 * it has the file, else from Steam's CDN.
 */
@Composable
fun AchievementIcon(game: Game, entry: Achievements.Entry, size: Dp) {
    val context = LocalContext.current
    val shape = RoundedCornerShape(size / 8)
    val file = if (entry.unlocked) entry.def.icon else entry.def.iconGray ?: entry.def.icon
    val greyed = !entry.unlocked && entry.def.iconGray == null
    val model = remember(game.id, file) {
        val appId = game.steam?.appId
        if (file == null || appId == null) null
        else File(Achievements.iconDir(Achievements.dir(context, game)), file).takeIf { it.isFile }
            ?: Achievements.iconUrl(appId, file)
    }
    Box(Modifier.size(size).clip(shape).background(Palette.SurfaceHigh)) {
        if (model != null) {
            AsyncImage(
                model = model,
                contentDescription = null,
                imageLoader = GameArt.loader(context),
                modifier = Modifier.size(size).alpha(if (entry.unlocked) 1f else 0.75f),
                contentScale = ContentScale.Crop,
                colorFilter = if (greyed) GREY else null,
            )
        }
    }
}

/**
 * The game page's card: how many are unlocked, the latest few, and how the
 * sync stands. Opens the whole list. Only for a game on Steam.
 */
@Composable
fun AchievementsCard(game: Game, tick: Int, onOpen: () -> Unit) {
    val data by rememberAchievements(game, tick)
    val running by AchievementSync.running.collectAsState()
    val syncing = game.id in running
    val interaction = remember { MutableInteractionSource() }
    val focused by interaction.collectIsFocusedAsState()
    val fill by animateColorAsState(if (focused) Palette.SurfaceHigh else Palette.Surface.copy(alpha = 0.8f), label = "card")
    val shape = RoundedCornerShape(14.dp)
    val view = data?.view
    Column(
        Modifier
            .fillMaxWidth()
            .clip(shape)
            .background(fill)
            .border(BorderStroke(if (focused) 3.dp else 0.dp, if (focused) Palette.Focus else Color.Transparent), shape)
            .padClickable(interaction, enabled = view != null) { onOpen() }
            .padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(stringResource(R.string.achievements), style = MaterialTheme.typography.titleMedium, color = Palette.Text, modifier = Modifier.weight(1f))
            if (view != null) Text("›", style = MaterialTheme.typography.titleLarge, color = Palette.Muted)
        }
        val d = data
        when {
            d == null -> Unit
            view == null -> Text(
                stringResource(
                    when {
                        d.account == null -> R.string.achievements_signed_out
                        syncing -> R.string.achievements_loading
                        else -> R.string.achievements_not_loaded
                    },
                ),
                style = MaterialTheme.typography.bodyMedium,
                color = Palette.Muted,
            )
            view.entries.isEmpty() -> Text(stringResource(R.string.achievements_none), style = MaterialTheme.typography.bodyMedium, color = Palette.Muted)
            else -> CardSummary(game, view, d.account, syncing)
        }
    }
}

@Composable
private fun CardSummary(game: Game, view: Achievements.View, account: String?, syncing: Boolean) {
    val total = view.entries.size
    Text(
        stringResource(R.string.achievements_count, view.unlocked, total),
        style = MaterialTheme.typography.bodyLarge,
        color = Palette.Text,
    )
    LinearProgressIndicator(
        progress = { if (total == 0) 0f else view.unlocked.toFloat() / total },
        modifier = Modifier.fillMaxWidth(),
        color = Palette.AccentBright,
        trackColor = Palette.SurfaceHigh,
    )
    val recent = remember(view) { view.entries.filter { it.unlocked }.sortedByDescending { it.unlockedAt }.take(RECENT) }
    if (recent.isNotEmpty()) {
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
            for (e in recent) AchievementIcon(game, e, 44.dp)
            val more = view.unlocked - recent.size
            if (more > 0) Text("+$more", style = MaterialTheme.typography.labelLarge, color = Palette.Muted, maxLines = 1, softWrap = false)
        }
    }
    StatusLine(view, account, syncing)
}

/** Waiting unlocks, a sync running, or being signed out, in one line. */
@Composable
fun StatusLine(view: Achievements.View, account: String?, syncing: Boolean) {
    Row(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
        if (view.waiting > 0) Pill(pluralStringResource(R.plurals.achievements_waiting, view.waiting, view.waiting), Palette.Warn)
        val note = when {
            syncing -> stringResource(R.string.achievements_syncing)
            account == null -> stringResource(R.string.achievements_signed_out_short)
            view.steam == null -> stringResource(R.string.achievements_offline)
            else -> null
        }
        if (note != null) Text(note, style = MaterialTheme.typography.bodyMedium, color = Palette.Dim)
    }
}

private const val RECENT = 5

/** Steam's unlock time as a date, in the device's format. */
fun unlockDate(seconds: Long): String =
    java.text.DateFormat.getDateInstance(java.text.DateFormat.MEDIUM).format(java.util.Date(seconds * 1000))
