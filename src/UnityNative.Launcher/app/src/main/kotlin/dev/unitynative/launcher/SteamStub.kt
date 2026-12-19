// SteamStub — the steam-stub recipe step.
//
// A Steam build of a game loads the Steamworks API at startup, and there is no
// Steam client on the device to answer it. The APK carries an offline stub
// that does (DLC ownership it answers from $UNITYNATIVE_GAME_FILES/owned-dlc.txt),
// but under a name no game loads -- so a game that ships its own answer, or none,
// never picks it up from the APK's library directory by accident. This step
// installs it into the game's own pkg/lib under the name the game P/Invokes.

package dev.unitynative.launcher

import android.content.Context
import java.io.File
import java.io.IOException

object SteamStub {

    /** The stub as the APK ships it, in its native library directory. */
    const val APK_LIBRARY = "libunsteamstub.so"

    /** What Steamworks.NET's DllImport("steam_api") resolves to on Android. */
    const val GAME_LIBRARY = "libsteam_api.so"

    /**
     * Copies the stub to [install] (the game's pkg/lib/arm64) as
     * [GAME_LIBRARY], unless the same bytes are already there.
     */
    fun install(context: Context, install: File) {
        val source = File(context.applicationInfo.nativeLibraryDir, APK_LIBRARY)
        if (!source.isFile) throw IOException("the app has no Steam stub ($APK_LIBRARY)")
        val target = File(install, GAME_LIBRARY)
        if (target.isFile && target.length() == source.length() &&
            target.readBytes().contentEquals(source.readBytes())
        ) return
        if (!install.isDirectory && !install.mkdirs()) throw IOException("Cannot create $install")
        val tmp = File(install, "$GAME_LIBRARY.part")
        source.copyTo(tmp, overwrite = true)
        if (!tmp.renameTo(target)) throw IOException("Cannot install $target")
        target.setExecutable(true, true)
        // The stub answers GetAppID from steam_appid.txt, beside it or in
        // $UNITYNATIVE_GAME_FILES; the game's own Steam app, from game.json.
        Games.current.steam?.let { File(install, "steam_appid.txt").writeText("${it.appId}\n") }
        LauncherLog.log("installed the Steam stub as $GAME_LIBRARY (${target.length()} bytes)")
    }
}
