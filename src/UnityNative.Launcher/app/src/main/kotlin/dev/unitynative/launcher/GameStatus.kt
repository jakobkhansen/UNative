// Where each game stands, as the Home list and the game page show it.
//
// Two depths of answer. [GameStatus.quick] is a couple of file checks: whether
// anything was built at all. [GameStatus.playable] is the full check
// SetupActivity makes before it hands over to Play -- the installed build
// matches this app, the player classes are dexed, and the game's files are
// still on the device. [GameStatus.of] combines them, and is what a label
// saying "Ready to play" must come from: a build made by an older version of
// this app has its marker but is not playable, and the quick answer alone
// promised Play for a game that then asked to be rebuilt. The full check hashes
// the app's on-device tools (cached per process), so it runs off the main thread.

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

    /** Built, but not playable as it is: by an older version of this app, or its files moved. */
    UPDATE_NEEDED,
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

    /** The full answer: [quick], with READY only when [playable]. Not on the main thread. */
    fun of(context: Context, game: Game): GameState {
        val quick = quick(context, game)
        return if (quick != GameState.READY || playable(context, game)) quick else GameState.UPDATE_NEEDED
    }

    /**
     * Whether [game] can be played as it is: the same question
     * SetupActivity.isBuilt answers before forwarding to Play, so the game
     * page offers Play exactly when the porting screen would have. Reads the
     * disk and the APK's assets; not on the main thread.
     */
    fun playable(context: Context, game: Game = Games.current): Boolean = try {
        val pkg = File(Games.internalDir(context, game), "pkg")
        val signature = BuildInstallation.signature(context.assets, UnityFetcher.buildKey(context, game), game)
        val installed = BuildInstallation.isReady(pkg, signature, game)
        val dex = UnityDex.isBuilt(context, UnityFetcher.rootFor(context, game), game)
        val files = DepotLocation.resolve(context, game)?.let { DepotLocation.usable(it, game) } == true
        if (File(pkg, ".built").isFile && !(installed && dex && files)) {
            // Built once, and not playable now: worth a line, since the page
            // will offer a rebuild and the log is where "why" gets asked.
            LauncherLog.log(
                "status: ${game.id} needs attention (build current: $installed, " +
                    "player classes: $dex, game files: $files)",
            )
        }
        installed && dex && files
    } catch (e: IOException) {
        LauncherLog.log("Could not check the installed build", e)
        false
    }
}
