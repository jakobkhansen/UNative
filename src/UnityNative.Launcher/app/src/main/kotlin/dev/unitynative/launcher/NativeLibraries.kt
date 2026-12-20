// NativeLibraries — the native-libs recipe step.
//
// A game can bring native libraries of its own: games/<name>/native/<target>/,
// built by the app's CMake (src/main/cpp/CMakeLists.txt adds every such
// directory) and carried in the APK as lib<target>.so -- a name no game loads,
// since the APK's library directory is on every game's path. The game lists
// the ones it uses in its game.json:
//
//   "nativeLibraries": [ { "name": "<target>", "installAs": "libX.so" } ]
//
// and this step installs each into the game's own pkg/lib/<abi> under the
// name the game's code loads (a P/Invoke's DllImport resolves "X" to libX.so).
//
// game.json is part of the installation's signature, so bumping a "version"
// key in an entry is how a changed library reaches installed games.

package dev.unitynative.launcher

import android.content.Context
import java.io.File
import java.io.IOException

object NativeLibraries {

    data class Library(
        /** The CMake target, and lib<name>.so in the APK. */
        val name: String,
        /** What it is installed as. */
        val installAs: String,
    ) {
        val apkLibrary: String get() = "lib$name.so"
    }

    /** [game]'s "nativeLibraries", checked. */
    fun of(game: Game): List<Library> {
        val a = game.raw.optJSONArray("nativeLibraries") ?: return emptyList()
        return (0 until a.length()).map { i ->
            val o = a.optJSONObject(i)
            val name = o?.optString("name").orEmpty()
            val installAs = o?.optString("installAs").orEmpty()
            if (!NAME.matches(name) || !installAs.endsWith(".so") || installAs.contains('/')) {
                throw IOException("${game.id}: nativeLibraries entries are {\"name\": <target>, \"installAs\": \"libX.so\"}")
            }
            Library(name, installAs)
        }
    }

    private val NAME = Regex("[A-Za-z0-9_]+")

    /** Copies each of [game]'s libraries into [install], unless the same bytes are already there. */
    fun install(context: Context, game: Game, install: File) {
        for (lib in of(game)) {
            val source = File(context.applicationInfo.nativeLibraryDir, lib.apkLibrary)
            if (!source.isFile) throw IOException("the app carries no ${lib.apkLibrary} for ${game.id}")
            val target = File(install, lib.installAs)
            if (target.isFile && target.length() == source.length() &&
                target.readBytes().contentEquals(source.readBytes())
            ) continue
            if (!install.isDirectory && !install.mkdirs()) throw IOException("Cannot create $install")
            val tmp = File(install, "${lib.installAs}.part")
            source.copyTo(tmp, overwrite = true)
            if (!tmp.renameTo(target)) throw IOException("Cannot install $target")
            target.setExecutable(true, true)
            LauncherLog.log("installed ${lib.apkLibrary} as ${lib.installAs} (${target.length()} bytes)")
        }
    }
}
