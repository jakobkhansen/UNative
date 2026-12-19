// Where each game stands, as the Home list and the game page show it.
//
// Two depths of answer. [GameStatus.quick] is a couple of file checks, cheap
// enough to make for every game on every resume of the Home screen: it is a
// label on a card. [GameStatus.playable] is the full check SetupActivity makes
// before it hands over to Play -- the installed build matches this app, the
// player classes are dexed, and the game's files are still on the device --
// and it reads the current game only, like everything under it.

package dev.unitynative.launcher

import android.content.Context
import java.io.File
import java.io.IOException

enum class GameState {
    /** A finished build is installed. */
    READY,

    /** Nothing has been built yet. */
    NOT_PORTED,

    /** A port was started and did not finish. */
    INCOMPLETE,

    /** A port is running in this process right now. */
    PORTING,
}

/**
 * The game a port is running for, in this (the launcher's) process, or null.
 * Set by SetupActivity while it is busy, so that Home can say "Porting...".
 */
object PortState {
    @Volatile var running: String? = null
}

object GameStatus {

    /** The cheap answer, from files alone. See the header. */
    fun quick(context: Context, game: Game): GameState = of(
        porting = PortState.running == game.id,
        built = File(Games.internalDir(context, game), "pkg/.built").isFile,
        started = Games.externalDir(context, game)?.let { File(it, "build").isDirectory } == true,
    )

    internal fun of(porting: Boolean, built: Boolean, started: Boolean): GameState = when {
        porting -> GameState.PORTING
        built -> GameState.READY
        started -> GameState.INCOMPLETE
        else -> GameState.NOT_PORTED
    }

    /**
     * Whether the CURRENT game can be played as it is: the same question
     * SetupActivity.isBuilt answers before forwarding to Play, so the game
     * page offers Play exactly when the porting screen would have. Reads the
     * disk and the APK's assets; not on the main thread.
     */
    fun playable(context: Context): Boolean = try {
        val pkg = File(Games.internalDir(context), "pkg")
        val signature = BuildInstallation.signature(context.assets, UnityFetcher.buildKey(context))
        val installed = BuildInstallation.isReady(pkg, signature)
        val dex = UnityDex.isBuilt(context, UnityFetcher.rootFor(context))
        val files = DepotLocation.resolve(context)?.let(DepotLocation::usable) == true
        if (File(pkg, ".built").isFile && !(installed && dex && files)) {
            // Built once, and not playable now: worth a line, since the page
            // will offer a rebuild and the log is where "why" gets asked.
            LauncherLog.log(
                "status: ${Games.current.id} needs attention (build current: $installed, " +
                    "player classes: $dex, game files: $files)",
            )
        }
        installed && dex && files
    } catch (e: IOException) {
        LauncherLog.log("Could not check the installed build", e)
        false
    }
}
