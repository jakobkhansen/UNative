// GameProcess — which game the game's process is running, and stopping it
// when the next launch is for another.
//
// Every game runs in the app's default process (the launcher is in
// :launcher), and a process can host only one: the engine, its libraries and
// the dexed player classes are fixed the moment it starts, and they are the
// game's own (see UnityDex.inject, GameActivity). So launching game B while
// game A's process is still alive in the background would hand B's intent to
// A's engine. GameActivity records "<pid> <game id>" in files/game-process.txt
// (the app's own files dir, not a game's) when it starts; before a launch the
// launcher reads it, and when that process is still alive and is another
// game's -- or was started before the build it would run was replaced -- it is
// killed, and the launch waits until it has gone.

package dev.unitynative.launcher

import android.app.ActivityManager
import android.content.Context
import java.io.File

object GameProcess {

    data class Record(val pid: Int, val gameId: String)

    fun recordFile(context: Context): File = File(context.filesDir, "game-process.txt")

    /** "<pid> <game id>", or null for anything else. */
    internal fun parse(text: String): Record? {
        val parts = text.trim().split(Regex("\\s+"))
        if (parts.size != 2) return null
        val pid = parts[0].toIntOrNull()?.takeIf { it > 0 } ?: return null
        return Record(pid, parts[1])
    }

    /** The game process's pid, when it is alive: the process named exactly as the package. */
    private fun alivePid(context: Context): Int? {
        val am = context.getSystemService(Context.ACTIVITY_SERVICE) as? ActivityManager ?: return null
        return am.runningAppProcesses.orEmpty()
            .firstOrNull { it.processName == context.packageName }?.pid
    }

    /**
     * Whether the running game process has to go before [game] is launched:
     * it is alive and is another game's, or it started before [game]'s
     * installed build was last completed ([builtMarker]).
     */
    fun mustStop(context: Context, game: Game, builtMarker: File): Int? {
        val pid = alivePid(context) ?: return null
        val file = recordFile(context)
        val record = runCatching { parse(file.readText()) }.getOrNull()
        return when {
            // Alive but unaccounted for: not knowing which game it is, it
            // cannot be assumed to be this one.
            record == null || record.pid != pid -> pid
            record.gameId != game.id -> pid
            builtMarker.isFile && builtMarker.lastModified() > file.lastModified() -> pid
            else -> null
        }
    }

    /** Kills [pid] and waits, up to [timeoutMs], for it to be gone. Off the main thread. */
    fun stop(context: Context, pid: Int, timeoutMs: Long = 5_000): Boolean {
        LauncherLog.log("game process $pid is another game's or an older build's; stopping it")
        android.os.Process.killProcess(pid)
        val until = System.currentTimeMillis() + timeoutMs
        while (System.currentTimeMillis() < until) {
            if (alivePid(context) != pid) return true
            Thread.sleep(100)
        }
        LauncherLog.log("game process $pid did not stop within ${timeoutMs}ms")
        return alivePid(context) != pid
    }
}
