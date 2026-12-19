// FmodLibrary — the fmod-bridge recipe step.
//
// A game whose depot is a macOS build ships FMOD as a Mach-O, and FMOD's
// Android build is not the depot's to give. So the game's own copy is used:
// libfmodbridge.so (in the APK) loads the Mach-O at runtime and answers
// FMOD's exports from it, with AAudio for the output. What the converted game
// actually links against is libfmodstudio.so, a forwarding library with
// exactly the exports the game's assemblies P/Invoke -- and which those are is
// the game's to say, so the library is generated and compiled here, on the
// device, from the assemblies bundle-surgery reads them out of. Nothing
// derived from the depot is ever in the APK.
//
// game.json: "fmod": { "macho": "<path of the arm64 FMOD Mach-O, relative to the depot root>" }

package dev.unitynative.launcher

import android.content.Context
import java.io.File
import java.io.IOException

object FmodLibrary {

    /** Part of the installation signature of games that use it. */
    const val VERSION = 1

    /** Where the forwarding library is installed, in the game's pkg/lib. */
    const val LIBRARY = "libfmodstudio.so"

    private const val ASSET_DIR = "ondevice/fmod"
    private val SOURCES = listOf("export_table.c", "exports.S")

    /** game.json fmod.macho, or null when the game has no FMOD to bridge. */
    fun machO(game: Game): String? =
        game.raw.optJSONObject("fmod")?.optString("macho")?.takeIf { it.isNotEmpty() }

    /**
     * Where the Mach-O is staged for the game's process: internal storage,
     * because it is mapped executable, at the path the bridge reads --
     * $UNITYNATIVE_GAME_FILES/fmod/fmodstudio.
     */
    fun target(context: Context, game: Game = Games.current): File =
        File(Games.internalDir(context, game), "fmod/fmodstudio")

    /**
     * The depot's Mach-O, found through [PlayerImage.depotFile], which knows
     * where the depot root is for a download, a hand-copied folder and a
     * renamed .app bundle alike.
     */
    fun find(depot: File, game: Game = Games.current): File? {
        val rel = machO(game) ?: return null
        return PlayerImage.depotFile(depot, rel)?.takeIf { it.isFile && isMachO(it) }
    }

    /** Copies the depot's Mach-O to [target], unless the same bytes are already there. */
    fun stage(context: Context, depot: File) {
        val target = target(context)
        val source = find(depot)
            ?: throw IOException("The game's files have no FMOD library at ${machO(Games.current)}")
        if (target.isFile && target.length() == source.length() &&
            target.readBytes().contentEquals(source.readBytes())
        ) return
        target.parentFile?.mkdirs()
        val tmp = File(target.parentFile, "${target.name}.part")
        source.copyTo(tmp, overwrite = true)
        if (!tmp.renameTo(target)) throw IOException("cannot install $target")
        LauncherLog.log("FMOD: using $source (${source.length()} bytes)")
    }

    /**
     * Generates the export list from the staged assemblies, compiles the
     * forwarding library with the on-device toolchain and installs it into
     * [install] (the game's pkg/lib/arm64).
     */
    suspend fun build(context: Context, toolchain: File, root: File, install: File) {
        if (!target(context).isFile) {
            throw IOException("The FMOD library has not been staged from the game's files")
        }
        val work = File(root, "fmod-exports")
        if (!work.isDirectory && !work.mkdirs()) throw IOException("Cannot create $work")
        for (name in SOURCES) {
            context.assets.open("$ASSET_DIR/$name").use { input ->
                File(work, name).outputStream().use { input.copyTo(it) }
            }
        }
        val generated = File(work, "fmod_exports.inc")
        val surgery = PlayerImage.stageSurgery(root, context.assets)
        PlayerImage.run(surgery, context, listOf(
            "native-exports", Il2cppConverter.asmDir(root).absolutePath, "fmodstudio", generated.absolutePath,
        )) { line ->
            if (line.isNotBlank()) LauncherLog.log("FMOD: ${line.trim()}")
        }
        val output = File(work, LIBRARY)
        val command = listOf(File(toolchain, "usr/bin/clang").absolutePath) +
            Toolchain.targetFlags(toolchain, 26) + listOf(
                "-shared", "-fPIC", "-O2", "-fvisibility=hidden", "-Wl,-z,defs",
                "-Wl,-z,max-page-size=16384", "-Wl,-soname,$LIBRARY",
                File(work, "export_table.c").absolutePath, File(work, "exports.S").absolutePath,
                "-L${context.applicationInfo.nativeLibraryDir}", "-lfmodbridge", "-llog",
                "-o", output.absolutePath,
            )
        val result = Toolchain.exec(command, cwd = work, env = Toolchain.environment(toolchain))
        if (!result.ok || output.length() == 0L) {
            throw IOException("Cannot build the FMOD forwarding library: ${result.output.takeLast(2000)}")
        }
        if (!install.isDirectory && !install.mkdirs()) throw IOException("Cannot create $install")
        val destination = File(install, LIBRARY)
        val temporary = File(install, "$LIBRARY.part")
        output.copyTo(temporary, overwrite = true)
        if (!temporary.renameTo(destination)) throw IOException("Cannot install $destination")
        destination.setExecutable(true, true)
        LauncherLog.log("FMOD: installed the forwarding library (${destination.length()} bytes)")
    }

    private fun isMachO(file: File): Boolean {
        val head = ByteArray(4)
        val n = file.inputStream().use { it.read(head) }
        if (n != 4) return false
        val magic = ((head[0].toInt() and 0xff) shl 24) or ((head[1].toInt() and 0xff) shl 16) or
            ((head[2].toInt() and 0xff) shl 8) or (head[3].toInt() and 0xff)
        return magic == 0xcafebabe.toInt() || magic == 0xcafebabf.toInt() || magic == 0xcffaedfe.toInt()
    }
}
