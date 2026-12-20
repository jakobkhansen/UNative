package dev.unative.launcher

import android.content.res.AssetManager
import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.security.MessageDigest

/** Readiness belongs to the whole installation, not to an individual cached build step. */
object BuildInstallation {
    private fun marker(pkg: File) = File(pkg, ".built")

    private val signatures = java.util.concurrent.ConcurrentHashMap<String, String>()

    /**
     * [engine] is [UnityFetcher.buildKey]: which engine the game is built
     * with follows the game's files, so it is asked for each time rather than
     * fixed per screen. The assets cannot change under a running process, so
     * the walk over them is done once per engine.
     */
    fun signature(assets: AssetManager, engine: String, game: Game = Games.current): String = signatures.getOrPut("${game.id}|$engine") {
        val md = MessageDigest.getInstance("SHA-256")
        // The engine is not among the assets -- it is downloaded on the device
        // -- but a game built against one engine cannot run on another, so a
        // change of engine must count as a different build.
        md.update(engine.toByteArray(Charsets.UTF_8))
        fun walk(path: String) {
            val names = assets.list(path).orEmpty().sorted()
            if (names.isEmpty()) {
                AssetDigest.update(md, assets, path)
            } else {
                for (name in names) walk("$path/$name")
            }
        }
        // What this game's build is made with, and nothing else, so that a
        // change made for one game -- or one engine line -- does not send
        // every other game back to be rebuilt:
        //   * the tools (ondevice/: bundle-surgery with the shared IL patch
        //     modules, the build scripts, ...), which every build runs -- for
        //     a native game, only the recompiler, runtime and build script
        //     under ondevice/recomp, which no Unity game's build uses;
        //   * the recipes, and this game's engine line with the files it
        //     names (its own build script, say), not the other lines;
        //   * the shared C# patch modules this game compiles in, not the rest;
        //   * this game's own folder (game.json, patches, IL patches).
        if (engine == Recomp.BUILD_KEY) {
            walk(Recomp.ASSET_DIR)
        } else {
            for (name in assets.list("ondevice").orEmpty().sorted()) {
                if ("ondevice/$name" != Recomp.ASSET_DIR) walk("ondevice/$name")
            }
        }
        walk("core/recipes")
        val line = engine.takeIf { it != "unknown" && it != Recomp.BUILD_KEY }?.let(EngineProfile::lineOf)
        val lineFile = line?.let { "${EngineProfile.ASSET_DIR}/$it.json" }
        if (engine == Recomp.BUILD_KEY) {
            // A native game is built with no Unity engine line.
        } else if (lineFile != null && assets.list(EngineProfile.ASSET_DIR).orEmpty().contains("$line.json")) {
            walk(lineFile)
            EngineProfile.known(line)?.let { p -> p.buildScript.takeIf { it.startsWith("core/") }?.let(::walk) }
        } else {
            walk(EngineProfile.ASSET_DIR)
        }
        for (module in game.coreModules) walk("core/patches/$module")
        walk(game.assetDir)
        // 3: the content link moved to files/a/<key> (PlayerImage.contentRoot),
        // and a catalog repointed for the old layout points at nothing.
        // Recipe.versions is empty for a game that uses none of the
        // transformations it versions, so such a game's signature is unchanged.
        "3|" + md.digest().joinToString("") { "%02x".format(it) }.take(16) + Recipe.versions(game)
    }

    /**
     * Libraries a game's recipe installs beside libil2cpp.so, which it cannot
     * start without.
     */
    internal fun requiredLibraries(game: Game): List<String> = buildList {
        if (Recipe.FMOD_BRIDGE in game.recipe) add(FmodLibrary.LIBRARY)
        if (Recipe.STEAM_STUB in game.recipe) add(SteamStub.GAME_LIBRARY)
    }

    private fun haveOutputs(pkg: File, game: Game = Games.current): Boolean {
        // A native game is its library and the launch file beside it.
        if (Recomp.isNative(game)) {
            return File(pkg, "lib/arm64/${Recomp.LIBRARY}").length() > 0 && File(pkg, Recomp.LAUNCH_FILE).isFile
        }
        val data = File(pkg, "data.apk")
        val engine = File(pkg, "lib/arm64/libil2cpp.so")
        return data.isFile && data.length() > 0 && engine.isFile && engine.length() > 0 &&
            requiredLibraries(game).all { File(pkg, "lib/arm64/$it").length() > 0 }
    }

    fun isReady(pkg: File, signature: String, game: Game = Games.current): Boolean {
        val marker = marker(pkg)
        if (!haveOutputs(pkg, game) || !marker.isFile) return false
        return try {
            marker.readText() == signature
        } catch (e: IOException) {
            LauncherLog.log("Could not read the installed build marker", e)
            false
        }
    }

    /** Must succeed before a build can change any installed artifact. */
    fun invalidate(pkg: File) {
        val marker = marker(pkg)
        if (marker.exists() && !marker.delete()) {
            throw IOException("Could not invalidate the installed build marker")
        }
    }

    /** Called after the engine, image, content and installed mod records all succeed. */
    fun complete(pkg: File, signature: String) {
        if (!haveOutputs(pkg)) throw IOException("The installed engine or player image is missing")
        writeAtomic(marker(pkg), signature)
    }

    internal fun writeAtomic(file: File, text: String) {
        val parent = file.parentFile
        if (parent != null && !parent.isDirectory && !parent.mkdirs()) {
            throw IOException("Could not create $parent")
        }
        val tmp = File(parent, "${file.name}.part")
        FileOutputStream(tmp).use { output ->
            output.write(text.toByteArray(Charsets.UTF_8))
            output.fd.sync()
        }
        Files.move(
            tmp.toPath(), file.toPath(),
            StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING,
        )
    }
}
