// The build steps a game's recipe can name.
//
// A game's game.json lists the steps its port runs, in order (or says
// "standard", for core/recipes/standard.json). SetupActivity runs them; this is
// the list of what exists, kept in one place so the recipe is checked before
// a port starts rather than half an hour into it. build.gradle.kts carries the
// same list (knownSteps) to check game.json files on the PC.

package dev.unitynative.launcher

import java.io.IOException

object Recipe {
    /** The game's files: a Steam download, a GOG installer, or a folder copy. */
    const val ACQUIRE = "acquire"

    /** Unity's Android player and IL2CPP, the player's dex, the toolchain, the .NET runtime. */
    const val ENGINE = "engine"

    /** Unity's Input System package, fetched as source and compiled for Android. */
    const val INPUT_SYSTEM = "unity-package:inputsystem"

    /** core/safe-io, and the rewrite of the game's File.Replace calls to it. */
    const val SAFE_IO = "safe-io"

    /** The game's patches: core modules plus games/<name>/patches, as one assembly. */
    const val PATCHES = "patches"

    /** BepInEx plugins, woven in at build time (Mods, mod-weaver). */
    const val MODS = "mods"

    /** IL -> C++. */
    const val IL2CPP = "il2cpp"

    /** C++ -> libil2cpp.so, on the device. */
    const val NATIVE = "native"

    /** The player image (data.apk) and its installation. */
    const val PLAYER_IMAGE = "player-image"

    /** Addressables content retargeted to Android in place. */
    const val CONTENT_RETARGET = "content-retarget"

    val KNOWN = listOf(
        ACQUIRE, ENGINE, INPUT_SYSTEM, SAFE_IO, PATCHES, MODS, IL2CPP, NATIVE, PLAYER_IMAGE, CONTENT_RETARGET,
    )

    /** Steps that happen before the build proper, shown as "supporting tools". */
    val TOOLS = setOf(ENGINE, INPUT_SYSTEM)

    /**
     * [game]'s steps, checked. Every port needs the game's files, an engine,
     * a conversion, a native build and an image to run, in that order, so a
     * recipe without them is a mistake, not a choice.
     */
    fun of(game: Game): List<String> {
        val steps = game.recipe
        val unknown = steps.filter { it !in KNOWN }
        if (unknown.isNotEmpty()) throw IOException("${game.id}: unknown recipe step(s) $unknown")
        if (steps.toSet().size != steps.size) throw IOException("${game.id}: a recipe step is listed twice")
        val required = listOf(ACQUIRE, ENGINE, IL2CPP, NATIVE, PLAYER_IMAGE)
        val missing = required.filter { it !in steps }
        if (missing.isNotEmpty()) throw IOException("${game.id}: the recipe has no $missing")
        if (required.map(steps::indexOf) != required.map(steps::indexOf).sorted()) {
            throw IOException("${game.id}: $required must run in that order")
        }
        return steps
    }
}
