// Recomp -- building a game that runs natively, recompiled from its own machine code.
//
// A game.json with a "recomp" section names a program rather than a Unity data
// folder:
//
//   "recomp": { "exe": "data/Game.amd64", "cwd": "data" }
//
// paths relative to the depot root: the program, and the directory it starts
// in. Its recipe is acquire, toolchain, recomp-lift, recomp-build:
//
//   * recomp-lift: the user's own copy of the program is lifted to C++ by
//     tools/x86-recomp, a .NET tool run on the device's .NET like
//     bundle-surgery, with the runtime's replacement manifest and the port's
//     own (games/<name>/recomp/replace.txt, fields.txt);
//   * recomp-build: that C++, the runtime that stands in for the system the
//     program was written for (core/x86-recomp), the second screen
//     (core/dualscreen) and the port's own code (games/<name>/recomp/*.cpp)
//     are compiled with the device's toolchain into libgame.so
//     (tools/x86-recomp/ondevice/build-recomp.sh), installed in the game's pkg/
//     with recomp-launch.txt, which dev.unative.shell.NativeGameActivity reads.
//
// Nothing of the game's is in the APK: the lifted C++ is made on the device
// from the user's files and stays there.

package dev.unative.launcher

import android.content.Context
import android.content.res.AssetManager
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.channelFlow
import kotlinx.coroutines.flow.flowOn
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import java.io.File
import java.io.IOException
import java.security.MessageDigest

object Recomp {

    /** game.json "recomp": the program and where it starts, relative to the depot root. */
    data class Options(val exe: String, val cwd: String)

    data class Progress(val step: String, val fraction: Float, val detail: String = "")

    fun of(game: Game): Options? = game.raw.optJSONObject("recomp")?.let {
        val exe = it.getString("exe").trim('/')
        Options(exe, it.optString("cwd", exe.substringBeforeLast('/', "")).trim('/'))
    }

    fun isNative(game: Game): Boolean = of(game) != null

    /**
     * The system the game's program was written for: which of the runtime's
     * layers (core/x86-recomp/<platform>/) answers its imports, and whose
     * replacement manifest the lift reads. Every native game so far is a
     * Linux program.
     */
    fun platform(game: Game): String = "linux"

    /**
     * What a native game's build is keyed by in [BuildInstallation.signature],
     * in place of a Unity engine.
     */
    const val BUILD_KEY = "native"

    /** What the build installs in the game's pkg/, and what NativeGameActivity reads. */
    const val LIBRARY = "libgame.so"
    const val LAUNCH_FILE = "recomp-launch.txt"

    /**
     * The program's home directory, in the game's folder (Games.externalDir):
     * HOME when it runs, and so where it keeps its saves, as on the desktop.
     * SteamAutoCloud resolves its cloud saves there.
     */
    const val HOME = "home"

    /**
     * The file that makes a directory the game's data directory, relative to
     * the copy root [copyRoot] (dataDir's first segment): the program, when
     * it lives there. Null for a game that is not native.
     */
    fun markerIn(game: Game, copyRoot: String): String? {
        val exe = of(game)?.exe ?: return null
        return if (exe.startsWith("$copyRoot/")) exe.substring(copyRoot.length + 1) else exe
    }

    /** Where the lift and the compile work: the game's build directory, on external storage. */
    fun root(context: Context): File = File(Il2cppConverter.rootFor(context), "recomp")

    private fun genDir(root: File) = File(root, "gen")

    /** Where the recompiler, the runtime's sources and the build script are in the APK. */
    const val ASSET_DIR = "ondevice/recomp"
    private const val ASSETS = ASSET_DIR
    private const val LIFTER = "X86Recomp.dll"

    /**
     * Instructions per generated translation unit: small enough that the
     * device's cores share the compile and no one clang holds too much memory.
     */
    private const val CHUNK = 20000

    // ── recomp-lift ────────────────────────────────────────────────────────

    /**
     * Lifts the game's program to C++ in [root]/gen. Skipped when the program,
     * the lifter and the manifests are what the last lift was made from.
     */
    fun lift(context: Context, game: Game, depot: File, root: File): Flow<Progress> = channelFlow {
        val options = of(game) ?: throw IOException("${game.id} is not a native game")
        val exe = programIn(depot, game)
        root.mkdirs()
        send(Progress("Preparing the recompiler", -1f))
        val tools = File(root, "tools")
        val lifter = File(stageDir(context.assets, "$ASSETS/x86-recomp", File(tools, "x86-recomp")), LIFTER)
        if (!lifter.isFile) throw IOException("the recompiler is not in the APK")
        val manifests = File(tools, "manifests").apply { mkdirs() }
        val coreReplace = stageFile(context.assets, "$ASSETS/runtime/${platform(game)}/replace.txt", File(manifests, "core-replace.txt"))
        val gameReplace = stageFileIfPresent(context.assets, "${game.assetDir}/recomp/replace.txt", File(manifests, "replace.txt"))
        val gameFields = stageFileIfPresent(context.assets, "${game.assetDir}/recomp/fields.txt", File(manifests, "fields.txt"))

        val gen = genDir(root)
        val stamp = File(gen, ".lifted")
        val key = listOf(
            "${exe.length()}:${exe.lastModified()}", digest(lifter), digest(coreReplace),
            gameReplace?.let(::digest).orEmpty(), gameFields?.let(::digest).orEmpty(), "chunk:$CHUNK",
        ).joinToString("|")
        if (runCatching { stamp.readText() }.getOrNull() == key && File(gen, "table.cpp").isFile) {
            LauncherLog.log("recomp: ${options.exe} is lifted already")
            send(Progress("Translated", 1f))
            return@channelFlow
        }
        stamp.delete()
        gen.mkdirs()
        val args = buildList {
            add("lift"); add(exe.absolutePath)
            add("--out"); add(gen.absolutePath)
            add("--chunk"); add(CHUNK.toString())
            add("--replace"); add(coreReplace.absolutePath)
            gameReplace?.let { add("--replace"); add(it.absolutePath) }
            gameFields?.let { add("--fields"); add(it.absolutePath) }
        }
        send(Progress("Translating the game's code", -1f, options.exe.substringAfterLast('/')))
        val started = System.currentTimeMillis()
        val result = MonoRuntime.exec(context, lifter, args, cwd = lifter.parentFile) { line ->
            LauncherLog.detail("x86-recomp", line)
        }
        val seconds = (System.currentTimeMillis() - started) / 1000
        if (!result.ok) {
            val said = result.output.lines().map { it.trim() }.filter { it.isNotEmpty() }
            for (line in said.takeLast(12)) LauncherLog.log("x86-recomp: $line")
            throw IOException("translating the game's code failed after ${seconds}s: ${said.lastOrNull()?.take(300) ?: "exit ${result.code}"}")
        }
        result.output.lines().filter { it.startsWith("decoded") || it.startsWith("wrote") }
            .forEach { LauncherLog.log("x86-recomp: ${it.trim()}") }
        BuildInstallation.writeAtomic(stamp, key)
        LauncherLog.log("recomp: lifted ${options.exe} in ${seconds}s")
        send(Progress("Translated", 1f, "${seconds}s"))
    }.flowOn(Dispatchers.IO)

    // ── recomp-build ───────────────────────────────────────────────────────

    /**
     * Compiles the lifted program, the runtime and the port's own code into
     * libgame.so, and installs it in [pkg] with the launch file.
     */
    fun build(context: Context, game: Game, toolchain: File, root: File, pkg: File, depot: File): Flow<Progress> = channelFlow {
        val gen = genDir(root)
        if (!File(gen, "table.cpp").isFile || !File(gen, ".lifted").isFile) {
            throw IOException("nothing to compile: the game's code has not been translated")
        }
        send(Progress("Preparing the build", -1f))
        // Copied out of the APK on every build, so that updating the app
        // updates the runtime -- but a file only when it changed, so that its
        // time stamp, which the compile goes by, moves only then.
        val src = File(root, "src")
        val runtime = stageDir(context.assets, "$ASSETS/runtime", File(src, "runtime"))
        val dualscreen = stageDir(context.assets, "$ASSETS/dualscreen", File(src, "dualscreen"))
        // Beside runtime/: the runtime includes it as ../../steam (see build-recomp.sh).
        val steam = stageDir(context.assets, "$ASSETS/steam", File(src, "steam"))
        val port = stageDir(context.assets, "${game.assetDir}/recomp", File(src, "game"))
        val script = stageFile(context.assets, "$ASSETS/build-recomp.sh", File(root, "build-recomp.sh"))

        val obj = File(root, "obj")
        val phase = java.util.concurrent.atomic.AtomicReference("Compiling")
        val total = java.util.concurrent.atomic.AtomicInteger(0)
        val prefix = java.util.concurrent.atomic.AtomicReference<String?>(null)
        // Progress from objects landing on disk, as NativeBuild counts them.
        val ticker = launch(Dispatchers.IO) {
            var last = -1
            while (isActive) {
                val p = prefix.get()
                val n = if (p == null) 0 else obj.list()?.count { it.startsWith(p) && it.endsWith(".o") } ?: 0
                if (n != last) {
                    last = n
                    val t = total.get()
                    trySend(Progress(phase.get(), if (t > 0) (n.toFloat() / t).coerceIn(0f, 1f) else -1f, "$n of $t"))
                }
                delay(1000)
            }
        }
        val started = System.currentTimeMillis()
        val log = File(root, "compile.log")
        val result = try {
            log.bufferedWriter().use { sink ->
                Toolchain.exec(
                    listOf("/system/bin/sh", script.absolutePath),
                    cwd = root,
                    env = Toolchain.environment(toolchain) + mapOf(
                        "ROOT" to root.absolutePath,
                        "USR" to File(toolchain, "usr").absolutePath,
                        "SYSROOT" to ToolchainFetcher.sysroot(toolchain).absolutePath,
                        "GEN" to gen.absolutePath,
                        "RUNTIME" to runtime.absolutePath,
                        "PLATFORM" to platform(game),
                        "DUALSCREEN" to dualscreen.absolutePath,
                        "STEAM" to steam.absolutePath,
                        "GAMESRC" to port.absolutePath,
                    ),
                ) { line ->
                    sink.write(line); sink.write("\n"); sink.flush()
                    LauncherLog.detail("build-recomp", line)
                    if (line.startsWith("### PHASE")) {
                        val text = line.removePrefix("###").trim()
                        val named = when {
                            text.startsWith("PHASE A") -> "Compiling the game" to ""
                            text.startsWith("PHASE B") -> "Linking the game" to null
                            else -> null
                        } ?: return@exec
                        Regex("\\((\\d+) TUs\\)").find(text)?.groupValues?.get(1)?.toIntOrNull()?.let { total.set(it) }
                        phase.set(named.first)
                        prefix.set(named.second)
                        if (named.second == null) trySend(Progress(named.first, -1f))
                    }
                }
            }
        } finally {
            ticker.cancel()
        }
        val seconds = (System.currentTimeMillis() - started) / 1000
        val built = File(root, LIBRARY)
        if (!result.ok || built.length() <= 0) {
            val errLog = File(root, "err.log")
            runCatching {
                val lines = errLog.readLines()
                lines.filter { it.startsWith("### unit failed") }.take(20)
                    .forEach { LauncherLog.log("build-recomp: $it") }
                lines.filter { it.contains("error:") }.take(10)
                    .forEach { LauncherLog.log("build-recomp: ${it.take(400)}") }
                lines.takeLast(200).forEach { LauncherLog.detail("err.log", it) }
            }
            val why = result.output.lineSequence().firstOrNull { it.contains("error:") || it.startsWith("### unit failed") }
                ?: result.output.trim().lines().lastOrNull() ?: "exit ${result.code}"
            throw IOException("the compile failed after ${seconds}s: ${why.trim().take(300)}")
        }
        LauncherLog.log("$LIBRARY: ${built.length()} bytes in ${seconds}s")

        send(Progress("Installing the game", -1f, "${built.length() / 1024 / 1024} MB"))
        // Onto internal storage: Android will not map code from external.
        val lib = File(pkg, "lib/arm64/$LIBRARY")
        lib.parentFile?.mkdirs()
        val tmp = File(lib.parentFile, "$LIBRARY.part")
        built.inputStream().use { i -> tmp.outputStream().use { o -> i.copyTo(o, 1 shl 20) } }
        if (!tmp.renameTo(lib)) {
            tmp.delete()
            throw IOException("could not install $LIBRARY")
        }
        writeLaunch(context, game, depot, pkg)
        send(Progress("Compiled", 1f, "${built.length() / 1024 / 1024} MB in ${seconds}s"))
    }.flowOn(Dispatchers.IO)

    /**
     * Where the program is and where it runs, for NativeGameActivity:
     * written by the build and again before every launch, so that a depot
     * that has moved is followed.
     */
    fun writeLaunch(context: Context, game: Game, depot: File, pkg: File) {
        val options = of(game) ?: return
        val home = File(Games.externalDir(context, game) ?: throw IOException("no external storage"), HOME)
        val text = "exe=${programIn(depot, game).absolutePath}\n" +
            "cwd=${depotPath(depot, game, options.cwd).absolutePath}\n" +
            "home=${home.absolutePath}\n"
        BuildInstallation.writeAtomic(File(pkg, LAUNCH_FILE), text)
    }

    /** The game's program in [depot], wherever its copy root was found. */
    fun programIn(depot: File, game: Game): File {
        val options = of(game) ?: throw IOException("${game.id} is not a native game")
        val exe = depotPath(depot, game, options.exe)
        if (!exe.isFile) throw IOException("the game's program, ${options.exe}, is not in its files")
        return exe
    }

    private fun depotPath(depot: File, game: Game, relative: String): File =
        PlayerImage.depotFile(depot, relative)?.takeIf { game == Games.current } ?: File(depot, relative)

    // ── staging out of the APK ─────────────────────────────────────────────

    /** Copies an asset directory tree to [to], writing only files that changed; returns [to]. */
    private fun stageDir(assets: AssetManager, path: String, to: File): File {
        to.mkdirs()
        val names = assets.list(path).orEmpty()
        val wanted = names.toSet()
        for (name in names) {
            val child = "$path/$name"
            if (assets.list(child).orEmpty().isNotEmpty()) stageDir(assets, child, File(to, name))
            else stageFile(assets, child, File(to, name))
        }
        // What the APK no longer has goes, so a removed source is not compiled.
        to.listFiles().orEmpty().filter { it.name !in wanted }.forEach { it.deleteRecursively() }
        return to
    }

    private fun stageFile(assets: AssetManager, path: String, to: File): File {
        val bytes = assets.open(path).use { it.readBytes() }
        if (!to.isFile || !to.readBytes().contentEquals(bytes)) {
            to.parentFile?.mkdirs()
            to.writeBytes(bytes)
        }
        return to
    }

    private fun stageFileIfPresent(assets: AssetManager, path: String, to: File): File? {
        val dir = path.substringBeforeLast('/')
        if (path.substringAfterLast('/') !in assets.list(dir).orEmpty()) {
            to.delete()
            return null
        }
        return stageFile(assets, path, to)
    }

    private fun digest(file: File): String {
        val md = MessageDigest.getInstance("SHA-256")
        file.inputStream().use { input ->
            val buf = ByteArray(1 shl 16)
            while (true) {
                val n = input.read(buf)
                if (n < 0) break
                md.update(buf, 0, n)
            }
        }
        return md.digest().joinToString("") { "%02x".format(it) }.take(16)
    }
}
