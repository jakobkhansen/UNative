// Home-screen shortcuts: one per game, straight into it.
//
// The shortcut starts PlayShortcutActivity with the game's id, which plays the
// game when it is ready and opens its page when it is not. Its icon is the
// game's own icon from the APK.

package dev.unitynative.launcher

import android.content.Context
import android.content.Intent
import android.content.pm.ShortcutInfo
import android.content.pm.ShortcutManager
import android.graphics.drawable.Icon

object Shortcuts {
    const val EXTRA_GAME_ID = "dev.unitynative.launcher.extra.SHORTCUT_GAME_ID"

    /** The intent a shortcut for [gameId] carries. A shortcut's intent must have an action. */
    fun intent(context: Context, gameId: String): Intent =
        Intent(context, PlayShortcutActivity::class.java)
            .setAction(Intent.ACTION_VIEW)
            .putExtra(EXTRA_GAME_ID, gameId)

    /**
     * Asks the home screen to pin a shortcut for [game]. False when the home
     * screen does not take pinned shortcuts; true means only that it was
     * asked -- the home screen shows its own confirmation.
     */
    fun pin(context: Context, game: Game): Boolean {
        val manager = context.getSystemService(ShortcutManager::class.java) ?: return false
        if (!manager.isRequestPinShortcutSupported) return false
        val icon = GameArt.icon(context, game)?.let(Icon::createWithBitmap)
        val info = ShortcutInfo.Builder(context, "play-${game.id}")
            .setShortLabel(game.shortName)
            .setLongLabel(context.getString(R.string.shortcut_play, game.name))
            .setIntent(intent(context, game.id))
            .apply { if (icon != null) setIcon(icon) }
            .build()
        return runCatching { manager.requestPinShortcut(info, null) }
            .onFailure { LauncherLog.log("could not pin a shortcut for ${game.id}", it) }
            .getOrDefault(false)
            .also { if (it) LauncherLog.log("shortcut: asked the home screen to pin ${game.id}") }
    }
}
