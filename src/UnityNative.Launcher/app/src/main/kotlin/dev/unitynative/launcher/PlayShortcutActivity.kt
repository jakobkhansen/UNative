// PlayShortcutActivity -- where a home-screen shortcut lands.
//
// Selects the shortcut's game and plays it through GameLauncher, exactly as
// Play on its page would: cloud pull first if that is on, the build checks, and
// the game on top of this screen. Back from the game it pushes the saves (if
// that is on) and gets out of the way. A game that is not ready to play opens
// its page instead -- one being ported in the background among them, which
// GameStatus.quick reports as PORTING -- and so does a launch that stops at
// one of its questions.

package dev.unitynative.launcher

import android.content.Intent
import android.os.Bundle
import androidx.activity.compose.setContent
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp

class PlayShortcutActivity : PadActivity() {

    private lateinit var game: Game
    private lateinit var launcher: GameLauncher

    /** Back from the game, and waiting for the auto-push (if any) to finish. */
    private var leaving by mutableStateOf(false)

    private var pendingPlay = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val found = intent.getStringExtra(Shortcuts.EXTRA_GAME_ID)?.let(Games::get)
        if (found == null) {
            LauncherLog.log("shortcut: no game \"${intent.getStringExtra(Shortcuts.EXTRA_GAME_ID)}\"")
            startActivity(Intent(this, HomeActivity::class.java))
            finish()
            return
        }
        game = found
        Games.select(this, game.id)
        LauncherLog.log("shortcut: ${game.id}")
        if (GameStatus.quick(this, game) != GameState.READY) {
            openPage()
            return
        }
        launcher = GameLauncher(this, object : GameLauncher.Host {
            override fun onLaunchAborted() = openPage()
            override fun onHandedOff() = finish()
        })
        setContent {
            UnityNativeTheme {
                Box(Modifier.fillMaxSize().background(Palette.Background)) {
                    HeroBackdrop(game, dim = 0.45f, fadeStart = true)
                    Column(
                        Modifier.align(Alignment.CenterStart).padding(48.dp),
                        verticalArrangement = Arrangement.spacedBy(18.dp),
                    ) {
                        GameLogo(game, maxHeight = 110.dp, modifier = Modifier.widthIn(max = 420.dp))
                        Row(verticalAlignment = Alignment.CenterVertically) {
                            CircularProgressIndicator(Modifier.size(26.dp), color = Palette.Text, strokeWidth = 3.dp)
                            Spacer(Modifier.width(14.dp))
                            Text(
                                launcher.busy?.let { busyLabel(it) } ?: stringResource(R.string.shortcut_starting, game.shortName),
                                style = MaterialTheme.typography.titleLarge,
                                color = Palette.Text,
                            )
                        }
                        launcher.progress?.let {
                            Text(it, style = MaterialTheme.typography.bodyMedium, color = Palette.Muted, maxLines = 1,
                                overflow = TextOverflow.Ellipsis, modifier = Modifier.widthIn(max = 560.dp))
                        }
                    }
                }
                LaunchedEffect(leaving, launcher.busy) {
                    if (leaving && launcher.busy == null) finish()
                }
            }
        }
        pendingPlay = savedInstanceState == null
    }

    override fun onResume() {
        super.onResume()
        if (!::launcher.isInitialized) return
        if (launcher.onResume()) leaving = true
        // Not from onCreate: the game would start before this screen's first
        // onResume, which would then read as the return from it.
        if (pendingPlay) {
            pendingPlay = false
            launcher.play()
        }
    }

    private fun openPage() {
        startActivity(
            Intent(this, GamePageActivity::class.java).putExtra(GamePageActivity.EXTRA_GAME_ID, game.id),
        )
        finish()
    }
}
