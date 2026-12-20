// The build steps a game's recipe can name.
//
// A game's game.json lists the steps its port runs, in order (or says
// "standard", for core/unity/recipes/standard.json). PortJob runs them; this is
// the list of what exists, kept in one place so the recipe is checked before
// a port starts rather than half an hour into it. build.gradle.kts carries the
// same list (knownSteps) to check game.json files on the PC.

package dev.unative.launcher

import java.io.IOException

object Recipe {
    /** The game's files: a Steam download, a GOG installer, or a folder copy. */
    const val ACQUIRE = "acquire"

    /** Unity's Android player and IL2CPP, the player's dex, the toolchain, the .NET runtime. */
    const val ENGINE = "engine"

    /**
     * The installed libunity.so with the gamepad's shoulder buttons, triggers
     * and Select no longer also pressing keyboard keys ([GamepadKeys]).
     */
    const val ENGINE_PATCH_GAMEPAD_KEYS = "engine-patch:gamepad-keys"

    /** Unity's Input System package, fetched as source and compiled for Android. */
    const val INPUT_SYSTEM = "unity-package:inputsystem"

    /** core/unity/safe-io, and the rewrite of the game's File.Replace calls to it. */
    const val SAFE_IO = "safe-io"

    /** The game's patches: core modules plus games/<name>/patches, as one assembly. */
    const val PATCHES = "patches"

    /** BepInEx plugins, woven in at build time (Mods, mod-weaver). */
    const val MODS = "mods"

    /**
     * The game's IL patches (game.json "ilPatches": shared modules from
     * core/unity/il-patches and the game's own il-patches/), applied by
     * bundle-surgery to the staged assemblies inside the conversion. Listed
     * before il2cpp, whose staging is where they run. The engine line's own
     * modules are applied with or without this step.
     */
    const val IL_PATCHES = "il-patches"

    /** IL -> C++. */
    const val IL2CPP = "il2cpp"

    /** C++ -> libil2cpp.so, on the device. */
    const val NATIVE = "native"

    /**
     * The depot's own FMOD (game.json "fmod.macho", a macOS Mach-O) behind an
     * Android library with the same exports, compiled on the device
     * ([FmodLibrary]). After il2cpp, because the exports are what the
     * converted game calls.
     */
    const val FMOD_BRIDGE = "fmod-bridge"

    /** The offline Steam API stub, installed under the name the game loads ([SteamStub]). */
    const val STEAM_STUB = "steam-stub"

    /** The game's own native libraries (game.json "nativeLibraries"), installed under their load names ([NativeLibraries]). */
    const val NATIVE_LIBS = "native-libs"

    /** The player image (data.apk) and its installation. */
    const val PLAYER_IMAGE = "player-image"

    /** Addressables content retargeted to Android in place. */
    const val CONTENT_RETARGET = "content-retarget"

    /** The native toolchain and the .NET runtime, for a game built with no Unity engine. */
    const val TOOLCHAIN = "toolchain"

    /** A native game's own program, lifted to C++ on the device ([Recomp.lift]). */
    const val RECOMP_LIFT = "recomp-lift"

    /** The lifted program, the runtime and the port's own code, compiled into libgame.so ([Recomp.build]). */
    const val RECOMP_BUILD = "recomp-build"

    val KNOWN = listOf(
        ACQUIRE, ENGINE, ENGINE_PATCH_GAMEPAD_KEYS, INPUT_SYSTEM, SAFE_IO, PATCHES, MODS, IL_PATCHES, IL2CPP, NATIVE,
        FMOD_BRIDGE, STEAM_STUB, NATIVE_LIBS, PLAYER_IMAGE, CONTENT_RETARGET, TOOLCHAIN, RECOMP_LIFT, RECOMP_BUILD,
    )

    /** Steps that happen before the build proper, shown as "supporting tools". */
    val TOOLS = setOf(ENGINE, ENGINE_PATCH_GAMEPAD_KEYS, INPUT_SYSTEM, TOOLCHAIN)

    /** A native game's recipe ([Recomp]): its files, the tools, the lift and the compile. */
    val NATIVE_RECIPE = listOf(ACQUIRE, TOOLCHAIN, RECOMP_LIFT, RECOMP_BUILD)

    /** Steps that must come after another one: step -> the step it follows. */
    private val AFTER = mapOf(
        ENGINE_PATCH_GAMEPAD_KEYS to ENGINE,
        FMOD_BRIDGE to IL2CPP,
        STEAM_STUB to ENGINE,
        NATIVE_LIBS to ENGINE,
    )

    /** Steps that must come before another one: step -> the step it precedes. */
    private val BEFORE = mapOf(
        IL_PATCHES to IL2CPP,
    )

    /**
     * [game]'s steps, checked. Every port needs the game's files, an engine,
     * a conversion, a native build and an image to run, in that order, so a
     * recipe without them is a mistake, not a choice. A step that needs a
     * game.json field of its own needs the field too.
     */
    fun of(game: Game): List<String> {
        val steps = game.recipe
        val unknown = steps.filter { it !in KNOWN }
        if (unknown.isNotEmpty()) throw IOException("${game.id}: unknown recipe step(s) $unknown")
        if (steps.toSet().size != steps.size) throw IOException("${game.id}: a recipe step is listed twice")
        // A game that runs natively has a recipe of its own, and none of Unity's steps.
        if (Recomp.isNative(game)) {
            if (steps != NATIVE_RECIPE) throw IOException("${game.id}: a native game's recipe is $NATIVE_RECIPE")
            return steps
        }
        val native = steps.filter { it in NATIVE_RECIPE && it != ACQUIRE }
        if (native.isNotEmpty()) throw IOException("${game.id}: $native need a \"recomp\" section in game.json")
        val required = listOf(ACQUIRE, ENGINE, IL2CPP, NATIVE, PLAYER_IMAGE)
        val missing = required.filter { it !in steps }
        if (missing.isNotEmpty()) throw IOException("${game.id}: the recipe has no $missing")
        if (required.map(steps::indexOf) != required.map(steps::indexOf).sorted()) {
            throw IOException("${game.id}: $required must run in that order")
        }
        for ((step, first) in AFTER) {
            if (step in steps && steps.indexOf(step) < steps.indexOf(first)) {
                throw IOException("${game.id}: $step must come after $first")
            }
        }
        for ((step, then) in BEFORE) {
            if (step in steps && steps.indexOf(step) > steps.indexOf(then)) {
                throw IOException("${game.id}: $step must come before $then")
            }
        }
        if (IL_PATCHES in steps && ilPatches(game).isEmpty) {
            throw IOException("${game.id}: the recipe has $IL_PATCHES but game.json has no \"ilPatches\"")
        }
        if (FMOD_BRIDGE in steps && FmodLibrary.machO(game) == null) {
            throw IOException("${game.id}: the recipe has $FMOD_BRIDGE but game.json has no \"fmod\": {\"macho\"}")
        }
        if (NATIVE_LIBS in steps && NativeLibraries.of(game).isEmpty()) {
            throw IOException("${game.id}: the recipe has $NATIVE_LIBS but game.json has no \"nativeLibraries\"")
        }
        PlayerOptions.of(game)
        return steps
    }

    /**
     * IL patches for one conversion: shared modules by name (core/unity/il-patches)
     * and whether the game's own patches (games/<name>/il-patches, staged as
     * games/<id>/il-patches/IlPatches.dll) apply too.
     */
    data class IlPatches(val gameId: String, val modules: List<String>, val game: Boolean) {
        val isEmpty: Boolean get() = modules.isEmpty() && !game

        /** These, after the engine line's own modules. */
        fun withEngine(engineModules: List<String>): IlPatches =
            copy(modules = (engineModules + modules).distinct())
    }

    /** game.json "ilPatches": {"core": [modules], "game": true if games/<name>/il-patches exists}. */
    fun ilPatches(game: Game): IlPatches {
        val o = game.raw.optJSONObject("ilPatches") ?: return IlPatches(game.id, emptyList(), false)
        val core = o.optJSONArray("core")?.let { a -> (0 until a.length()).map { a.getString(it) } }.orEmpty()
        return IlPatches(game.id, core, o.optBoolean("game", false))
    }

    /**
     * What a game's installation depends on beyond the APK's assets and the
     * engine: the versions of the pipeline's own transformations that this
     * game's recipe and player options use. Part of
     * [BuildInstallation.signature], so that changing one makes the games
     * that use it build again -- and only them. Empty for a game that uses
     * none, which keeps its signature exactly what it was.
     */
    fun versions(game: Game): String = buildString {
        if (ENGINE_PATCH_GAMEPAD_KEYS in game.recipe) append("|gamepad-keys:").append(GamepadKeys.VERSION)
        if (FMOD_BRIDGE in game.recipe) append("|fmod:").append(FmodLibrary.VERSION)
        val player = PlayerOptions.of(game)
        if (player.metalShaders) append("|image:").append(PlayerImage.METAL_PIPELINE_VERSION)
    }
}
