// The art of a game, drawn: its cover card, the hero image behind a screen and
// its title logo. Each falls back to something of the game's own (its icon from
// the APK, or its name) when there is no Steam art or it cannot be fetched.

package dev.unative.launcher

import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.BlurredEdgeTreatment
import androidx.compose.ui.draw.blur
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ColorFilter
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import coil3.compose.AsyncImage

/** The game's icon from the APK, centred, with its name under it. */
@Composable
private fun BoxScope.IconFallback(game: Game) {
    val context = LocalContext.current
    val icon = remember(game.id) { GameArt.icon(context, game)?.asImageBitmap() }
    Box(
        Modifier
            .matchParentSize()
            .background(Brush.verticalGradient(listOf(Palette.SurfaceHigh, Palette.Accent.copy(alpha = 0.55f)))),
    )
    Column(
        Modifier.align(Alignment.Center).padding(12.dp),
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        if (icon != null) {
            Image(
                icon, contentDescription = null,
                modifier = Modifier.fillMaxWidth(0.62f).clip(RoundedCornerShape(16.dp)),
                contentScale = ContentScale.Fit,
            )
            Spacer(Modifier.height(12.dp))
        }
        Text(
            game.name, color = Palette.Text, textAlign = TextAlign.Center,
            style = MaterialTheme.typography.titleMedium,
        )
    }
}

/** The portrait cover, filling [modifier]. */
@Composable
fun CoverArt(game: Game, modifier: Modifier = Modifier) {
    val context = LocalContext.current
    val url = remember(game.id) { GameArt.url(game, ArtKind.COVER) }
    var failed by remember(game.id) { mutableStateOf(url == null) }
    Box(modifier.background(Palette.SurfaceHigh)) {
        if (!failed) {
            AsyncImage(
                model = url,
                contentDescription = game.name,
                imageLoader = GameArt.loader(context),
                modifier = Modifier.fillMaxSize(),
                contentScale = ContentScale.Crop,
                onError = { failed = true },
            )
        } else {
            IconFallback(game)
        }
    }
}

/**
 * The wide hero art behind a screen, darkened by [dim] (0..1) and faded into
 * the page at the bottom and towards [fadeStart] so text over it stays legible.
 */
@Composable
fun HeroBackdrop(game: Game?, dim: Float, modifier: Modifier = Modifier, fadeStart: Boolean = false) {
    val context = LocalContext.current
    Box(modifier.fillMaxSize().background(Palette.Background)) {
        val url = game?.let { remember(it.id) { GameArt.url(it, ArtKind.HERO) } }
        if (url != null) {
            AsyncImage(
                model = url,
                contentDescription = null,
                imageLoader = GameArt.loader(context),
                modifier = Modifier.fillMaxSize(),
                contentScale = ContentScale.Crop,
            )
        } else if (game != null) {
            Box(
                Modifier.fillMaxSize().background(
                    Brush.radialGradient(listOf(Palette.Accent.copy(alpha = 0.45f), Palette.Background)),
                ),
            )
        }
        Box(Modifier.fillMaxSize().background(Color.Black.copy(alpha = dim)))
        Box(
            Modifier.fillMaxSize().background(
                Brush.verticalGradient(0.45f to Color.Transparent, 1f to Palette.Background),
            ),
        )
        if (fadeStart) {
            Box(
                Modifier.fillMaxHeight().fillMaxWidth(0.7f).background(
                    Brush.horizontalGradient(0f to Palette.Background.copy(alpha = 0.92f), 1f to Color.Transparent),
                ),
            )
        }
    }
}

/**
 * The title logo, or the game's name in large type when there is none.
 *
 * With [glow] (Android 12+, where blur exists), a soft light silhouette of
 * itself behind it, to lift it off a darkened hero. Without, it is drawn as
 * Steam draws it: on the hero art it was made for (see [HeroHeader]).
 */
@Composable
fun GameLogo(
    game: Game,
    maxHeight: Dp,
    modifier: Modifier = Modifier,
    alignment: Alignment = Alignment.CenterStart,
    glow: Boolean = true,
) {
    val context = LocalContext.current
    val url = remember(game.id) { GameArt.url(game, ArtKind.LOGO) }
    var failed by remember(game.id) { mutableStateOf(url == null) }
    if (!failed) {
        Box(modifier, contentAlignment = alignment) {
            if (glow && android.os.Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.S) {
                AsyncImage(
                    model = url,
                    contentDescription = null,
                    imageLoader = GameArt.loader(context),
                    modifier = Modifier.height(maxHeight).blur(14.dp, BlurredEdgeTreatment.Unbounded),
                    contentScale = ContentScale.Fit,
                    alignment = alignment,
                    colorFilter = ColorFilter.tint(Color.White.copy(alpha = 0.45f)),
                )
            }
            AsyncImage(
                model = url,
                contentDescription = game.name,
                imageLoader = GameArt.loader(context),
                modifier = Modifier.height(maxHeight),
                contentScale = ContentScale.Fit,
                alignment = alignment,
                onError = { failed = true },
            )
        }
    } else {
        Text(
            game.name,
            style = MaterialTheme.typography.displaySmall,
            fontWeight = FontWeight.Bold,
            color = Palette.Text,
            modifier = modifier,
        )
    }
}

/**
 * The top of a game's page, as Steam's library has it: the hero art across
 * the full width, not darkened, with the logo on it. Steam has one logo per
 * game, a transparent PNG made to sit on that game's hero, so this is the one
 * backdrop every logo is legible on -- dark ink included. [height] tall, the
 * hero cropped to it from the middle, fading into the page at its foot.
 * Without a hero, a tint of the accent.
 */
@Composable
fun HeroHeader(game: Game, height: Dp, modifier: Modifier = Modifier) {
    val context = LocalContext.current
    val hero = remember(game.id) { GameArt.url(game, ArtKind.HERO) }
    Box(modifier.fillMaxWidth().height(height).background(Palette.Background), contentAlignment = Alignment.Center) {
        if (hero != null) {
            AsyncImage(
                model = hero,
                contentDescription = null,
                imageLoader = GameArt.loader(context),
                modifier = Modifier.matchParentSize(),
                contentScale = ContentScale.Crop,
            )
        } else {
            Box(
                Modifier.matchParentSize().background(
                    Brush.radialGradient(listOf(Palette.Accent.copy(alpha = 0.45f), Palette.Background)),
                ),
            )
        }
        Box(Modifier.matchParentSize().background(Brush.verticalGradient(0.75f to Color.Transparent, 1f to Palette.Background)))
        GameLogo(
            game,
            maxHeight = height - 36.dp,
            modifier = Modifier.fillMaxWidth(0.5f),
            alignment = Alignment.Center,
            glow = false,
        )
    }
}