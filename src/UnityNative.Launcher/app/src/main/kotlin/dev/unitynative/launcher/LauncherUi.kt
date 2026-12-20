// The launcher's look, and the handful of controls every Compose screen is
// built from.
//
// Gamepad first. Every control here is focusable at all times -- not only in
// Android's "non-touch mode" as Compose's clickable is -- so a screen can put
// focus where it wants on open, and whatever has focus always shows it: a white
// ring, a lighter fill and a slight lift. Touch works the same controls with a
// tap. A gamepad's A reaches them as the centre key (see PadActivity).

package dev.unitynative.launcher

import androidx.compose.animation.animateColorAsState
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.focusable
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.interaction.collectIsFocusedAsState
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Switch
import androidx.compose.material3.SwitchDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.scale
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.graphics.vector.addPathNodes
import androidx.compose.ui.input.key.Key
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.key
import androidx.compose.ui.input.key.onKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.onClick
import androidx.compose.ui.semantics.role
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

object Palette {
    val Background = Color(0xFF0D0A0B)
    val Surface = Color(0xFF1C1618)
    val SurfaceHigh = Color(0xFF2C2326)
    val Accent = Color(0xFF7D3341)
    val AccentBright = Color(0xFFA8455A)
    val Text = Color.White
    val Muted = Color(0xFFB5A9AC)
    val Dim = Color(0xFF7A6E71)
    val Focus = Color.White
    val Ready = Color(0xFF7FC79A)
    val Warn = Color(0xFFE0B25C)
    val Bad = Color(0xFFE0606A)
}

private val Colors = darkColorScheme(
    primary = Palette.Accent,
    onPrimary = Color.White,
    secondary = Palette.AccentBright,
    background = Palette.Background,
    onBackground = Palette.Text,
    surface = Palette.Surface,
    onSurface = Palette.Text,
    surfaceVariant = Palette.SurfaceHigh,
    onSurfaceVariant = Palette.Muted,
    outline = Palette.Dim,
)

// A size up from Material's defaults: this is read at arm's length on a six
// inch screen.
private val Type = Typography(
    displaySmall = TextStyle(fontSize = 34.sp, fontWeight = FontWeight.Bold, lineHeight = 40.sp),
    headlineSmall = TextStyle(fontSize = 26.sp, fontWeight = FontWeight.Bold, lineHeight = 32.sp),
    titleLarge = TextStyle(fontSize = 22.sp, fontWeight = FontWeight.SemiBold, lineHeight = 28.sp),
    titleMedium = TextStyle(fontSize = 18.sp, fontWeight = FontWeight.SemiBold, lineHeight = 24.sp),
    bodyLarge = TextStyle(fontSize = 17.sp, lineHeight = 24.sp),
    bodyMedium = TextStyle(fontSize = 15.sp, lineHeight = 21.sp),
    labelLarge = TextStyle(fontSize = 17.sp, fontWeight = FontWeight.SemiBold, lineHeight = 22.sp),
    labelMedium = TextStyle(fontSize = 14.sp, fontWeight = FontWeight.Medium, lineHeight = 18.sp),
)

@Composable
fun UnityNativeTheme(content: @Composable () -> Unit) {
    MaterialTheme(colorScheme = Colors, typography = Type, content = content)
}

private fun Key.isConfirm(): Boolean =
    this == Key.DirectionCenter || this == Key.Enter || this == Key.NumPadEnter

/**
 * Focusable always, activated by the centre key, Enter (and so a gamepad's A)
 * or a tap. See the header for why this is not Compose's clickable.
 */
fun Modifier.padClickable(
    interaction: MutableInteractionSource,
    enabled: Boolean = true,
    onClick: () -> Unit,
): Modifier = this
    .semantics {
        role = Role.Button
        onClick { if (enabled) onClick(); enabled }
    }
    .onKeyEvent { e ->
        if (enabled && e.key.isConfirm()) {
            if (e.type == KeyEventType.KeyUp) onClick()
            true
        } else {
            false
        }
    }
    .focusable(enabled = enabled, interactionSource = interaction)
    .pointerInput(enabled) {
        detectTapGestures(onTap = { if (enabled) onClick() })
    }

enum class ButtonStyle { PRIMARY, SECONDARY, QUIET, DANGER }

@Composable
fun ActionButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    style: ButtonStyle = ButtonStyle.SECONDARY,
    icon: ImageVector? = null,
    enabled: Boolean = true,
    focusRequester: FocusRequester? = null,
    large: Boolean = false,
) {
    val interaction = remember { MutableInteractionSource() }
    val focused by interaction.collectIsFocusedAsState()
    val click by rememberUpdatedState(onClick)
    val base = when (style) {
        ButtonStyle.PRIMARY -> Palette.Accent
        ButtonStyle.SECONDARY -> Palette.SurfaceHigh
        ButtonStyle.QUIET -> Color.Transparent
        ButtonStyle.DANGER -> Color(0xFF3A1A20)
    }
    val fill by animateColorAsState(
        when {
            !focused -> base
            style == ButtonStyle.PRIMARY -> Palette.AccentBright
            else -> Color(0xFF4A3D41)
        },
        label = "fill",
    )
    val lift by animateFloatAsState(if (focused) 1.04f else 1f, label = "lift")
    val shape = RoundedCornerShape(if (large) 14.dp else 10.dp)
    Row(
        modifier = modifier
            .let { if (focusRequester != null) it.focusRequester(focusRequester) else it }
            .scale(lift)
            .clip(shape)
            .background(fill)
            .border(BorderStroke(if (focused) 3.dp else 0.dp, if (focused) Palette.Focus else Color.Transparent), shape)
            .padClickable(interaction, enabled) { click() }
            .alpha(if (enabled) 1f else 0.4f)
            .padding(horizontal = if (large) 28.dp else 18.dp, vertical = if (large) 14.dp else 10.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.Center,
    ) {
        if (icon != null) {
            Icon(icon, contentDescription = null, tint = Palette.Text, modifier = Modifier.size(if (large) 28.dp else 20.dp))
            Spacer(Modifier.width(10.dp))
        }
        Text(
            text,
            style = if (large) MaterialTheme.typography.titleLarge else MaterialTheme.typography.labelLarge,
            color = Palette.Text,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
        )
    }
}

/** A focusable row with a title, a note under it and something on its right. */
@Composable
fun SettingRow(
    title: String,
    modifier: Modifier = Modifier,
    subtitle: String? = null,
    enabled: Boolean = true,
    onClick: (() -> Unit)? = null,
    onKey: ((Key) -> Boolean)? = null,
    trailing: @Composable (() -> Unit)? = null,
) {
    val interaction = remember { MutableInteractionSource() }
    val focused by interaction.collectIsFocusedAsState()
    val fill by animateColorAsState(if (focused) Palette.SurfaceHigh else Palette.Surface.copy(alpha = 0.72f), label = "row")
    val shape = RoundedCornerShape(12.dp)
    val click by rememberUpdatedState(onClick)
    Row(
        modifier = modifier
            .fillMaxWidth()
            .clip(shape)
            .background(fill)
            .border(BorderStroke(if (focused) 3.dp else 0.dp, if (focused) Palette.Focus else Color.Transparent), shape)
            .let { m ->
                if (onKey == null) m else m.onKeyEvent { e ->
                    enabled && e.type == KeyEventType.KeyDown && onKey(e.key)
                }
            }
            .padClickable(interaction, enabled) { click?.invoke() }
            .alpha(if (enabled) 1f else 0.45f)
            .padding(horizontal = 18.dp, vertical = 12.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Column(Modifier.weight(1f)) {
            Text(title, style = MaterialTheme.typography.titleMedium, color = Palette.Text)
            if (!subtitle.isNullOrEmpty()) {
                Text(subtitle, style = MaterialTheme.typography.bodyMedium, color = Palette.Muted)
            }
        }
        if (trailing != null) {
            Spacer(Modifier.width(16.dp))
            trailing()
        }
    }
}

@Composable
fun ToggleRow(
    title: String,
    checked: Boolean,
    onChange: (Boolean) -> Unit,
    modifier: Modifier = Modifier,
    subtitle: String? = null,
    enabled: Boolean = true,
) {
    SettingRow(
        title = title,
        subtitle = subtitle,
        enabled = enabled,
        modifier = modifier,
        onClick = { onChange(!checked) },
    ) {
        Switch(
            checked = checked,
            onCheckedChange = null,
            enabled = enabled,
            colors = SwitchDefaults.colors(
                checkedThumbColor = Color.White,
                checkedTrackColor = Palette.AccentBright,
                uncheckedThumbColor = Palette.Muted,
                uncheckedTrackColor = Palette.Background,
            ),
        )
    }
}

/** A row that cycles through [options]: A for the next one, left and right to step. */
@Composable
fun ChoiceRow(
    title: String,
    options: List<String>,
    selected: Int,
    onSelect: (Int) -> Unit,
    modifier: Modifier = Modifier,
    subtitle: String? = null,
) {
    val n = options.size
    SettingRow(
        title = title,
        subtitle = subtitle,
        modifier = modifier,
        onClick = { onSelect((selected + 1) % n) },
        onKey = { key ->
            when (key) {
                Key.DirectionLeft -> { onSelect((selected - 1 + n) % n); true }
                Key.DirectionRight -> { onSelect((selected + 1) % n); true }
                else -> false
            }
        },
    ) {
        Text(
            "‹  ${options[selected]}  ›",
            style = MaterialTheme.typography.titleMedium,
            color = Palette.Text,
        )
    }
}

@Composable
fun SectionHeader(text: String, modifier: Modifier = Modifier) {
    Text(
        text.uppercase(),
        style = MaterialTheme.typography.labelMedium.copy(letterSpacing = 1.5.sp),
        color = Palette.Muted,
        modifier = modifier.padding(top = 18.dp, bottom = 8.dp, start = 4.dp),
    )
}

/** The gamepad's buttons and what they do here, along the bottom of a screen. */
@Composable
fun ButtonHints(hints: List<Pair<String, String>>, modifier: Modifier = Modifier) {
    Row(
        modifier = modifier.padding(horizontal = 24.dp, vertical = 10.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(20.dp),
    ) {
        for ((button, action) in hints) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                PadGlyph(button)
                Spacer(Modifier.width(8.dp))
                Text(action, style = MaterialTheme.typography.labelMedium, color = Palette.Text)
            }
        }
    }
}

/**
 * Material's "Download" glyph (arrow into a tray): the badge on a game that
 * is still to be ported. Not in material-icons-core, and icons-extended is
 * ~10 MB of dex for one icon, so its path is drawn here.
 */
val DownloadIcon: ImageVector by lazy {
    ImageVector.Builder("Download", 24.dp, 24.dp, 24f, 24f)
        .addPath(addPathNodes("M5,20h14v-2H5V20zM19,9h-4V3H9v6H5l7,7L19,9z"), fill = SolidColor(Color.Black))
        .build()
}

/** A gamepad button's letter in a circle, as the hints and the buttons they belong to show it. */
@Composable
fun PadGlyph(button: String, modifier: Modifier = Modifier) {
    Box(
        modifier
            .size(26.dp)
            .clip(CircleShape)
            .background(Palette.Text.copy(alpha = 0.9f)),
        contentAlignment = Alignment.Center,
    ) {
        Text(button, color = Palette.Background, fontWeight = FontWeight.Bold, fontSize = 14.sp)
    }
}

/** A small rounded label, for statuses. */
@Composable
fun Pill(text: String, color: Color, modifier: Modifier = Modifier, height: Dp = 26.dp) {
    Box(
        modifier
            .clip(RoundedCornerShape(height / 2))
            .background(color.copy(alpha = 0.18f))
            .border(1.dp, color.copy(alpha = 0.6f), RoundedCornerShape(height / 2))
            .padding(horizontal = 12.dp, vertical = 3.dp),
        contentAlignment = Alignment.Center,
    ) {
        Text(text, style = MaterialTheme.typography.labelMedium, color = color, maxLines = 1, softWrap = false)
    }
}
