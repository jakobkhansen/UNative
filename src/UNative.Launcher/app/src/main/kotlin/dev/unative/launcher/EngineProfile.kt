// EngineProfile — what changes in the pipeline from one Unity release line to
// another.
//
// Everything else about a build follows the game (game.json) or is the same
// for every engine. These are the differences that follow the ENGINE: where a
// file sits in its Android module, a define its libil2cpp needs, how much of
// its editor archive has to be read, which converter and class library it
// takes, which script compiles its libil2cpp. Keyed by major.minor, because
// that is the granularity at which Unity moves these things; a patch release
// of the same line builds the same way.
//
// The lines themselves are data: core/unity/engines/<line>.json, one per line, with
// a key for each field below that differs from its default (the defaults are
// what 6000.0, the first line, always did). A new line is a new file there, found by building a game made with it -- not by guessing -- and needs
// code only for what no field describes yet.

package dev.unative.launcher

import org.json.JSONObject
import java.io.IOException

data class EngineProfile(
    /** "6000.0", "2022.3", "2017.4". */
    val line: String,
    /**
     * Roughly how much of the Linux editor archive is read before every tree
     * in [editorWanted] has gone past. Only for the progress bar.
     */
    val editorApproxBytes: Long = 640L * 1024 * 1024,
    /**
     * The engine's built-in resources ("unity default resources"), relative
     * to the Android module's root -- and, below "Data/", where the player
     * looks for them in its own Data folder.
     */
    val engineResources: String = "Data/Resources/unity default resources",
    /**
     * Extra preprocessor definitions for libil2cpp, beyond the ones Unity's
     * build graph gives every engine (build-il2cpp.sh's DEF). Empty for 6000.0
     * so its flag signature, and with it every cached object, stays as it was.
     */
    val il2cppDefines: String = "",
    /**
     * Take from the game's Managed folder only what ScriptingAssemblies.json
     * lists as the project's own (type 16). A Windows or macOS player ships
     * class-library assemblies the unityaot profile has no copy of, and il2cpp
     * handed two class libraries at once dies without saying why.
     */
    val userAssembliesOnly: Boolean = false,
    /** The converter, relative to the editor root: il2cpp.dll, or 2017.4's il2cpp.exe. */
    val il2cppTool: String = "Editor/Data/il2cpp/build/deploy/il2cpp.dll",
    /**
     * The class library il2cpp converts against, relative to the editor root;
     * null for the depot's own Managed folder -- what a .NET 3.5 game of 2017.4
     * ships is byte for byte the profile it ran on (Mono/lib/mono/2.0).
     */
    val classLibrary: String? = "Editor/Data/MonoBleedingEdge/lib/mono/unityaot-linux",
    /** il2cpp's --dotnetprofile; must match [classLibrary]. */
    val dotnetProfile: String = "unityaot-linux",
    /** The trees of the editor archive the build reads; reading stops once all have gone past. */
    val editorWanted: List<String> = listOf("Editor/Data/il2cpp/", "Editor/Data/MonoBleedingEdge/lib/mono/unityaot-linux/"),
    /** What must exist once they have, and what a pinned engine's digests are of. */
    val editorRequired: List<String> = listOf(
        "Editor/Data/il2cpp/build/deploy/il2cpp.dll",
        "Editor/Data/il2cpp/libil2cpp/il2cpp-config.h",
        "Editor/Data/MonoBleedingEdge/lib/mono/unityaot-linux/mscorlib.dll",
    ),
    /** The script that compiles libil2cpp on the device, as an APK asset path. */
    val buildScript: String = "ondevice/build-il2cpp.sh",
    /** Whether that script links Unity's prebuilt baselib.a (Unity 2020.1 on). */
    val baselib: Boolean = true,
    /** Whether il2cpp takes --static-lib-il2-cpp (2017.4's has no such option). */
    val staticLibOption: Boolean = true,
    /**
     * Whether the staged assemblies get throwing stubs for every engine type
     * and member they use that the Android engine assemblies lack -- what
     * UnityLinker does in a real build, which this pipeline does not run
     * (bundle-surgery stub-missing). Only a line whose engine API the desktop
     * games outgrow needs it.
     */
    val stubMissingApi: Boolean = false,
    /**
     * The player of this line keeps Mono's configuration in Managed/etc (the
     * conversion writes it to data/etc), extracts its Managed folder into the
     * game's storage on first start, and has no record that tells it when
     * that copy is stale -- so a new image drops it.
     */
    val managedEtc: Boolean = false,
    /**
     * The player of this line cannot finish loading a texture whose pixels
     * stream from a .resS when the load runs off the main thread (a scene or
     * bundle load): its libunity has no pump for those uploads, and the load
     * waits for ever. Its own builds write the pixels inline, so the image and
     * the bundles get them inline too (bundle-surgery inline-textures).
     */
    val inlineStreamedTextures: Boolean = false,
    /** Fixes to the line's released libraries, applied to the installed copies ([EnginePatches]). */
    val enginePatches: List<EnginePatch> = emptyList(),
    /**
     * Shared IL patch modules (core/unity/il-patches/<name>) every game on this
     * line gets: fixes for the line's own player, applied inside the
     * conversion whatever the game's recipe says.
     */
    val ilPatches: List<String> = emptyList(),
) {
    /** Where [engineResources] goes in the player image, relative to its Data folder. */
    val engineResourcesInImage: String get() = engineResources.removePrefix("Data/")

    companion object {
        /** Where the lines are, in the APK's assets (staged from core/unity/engines). */
        const val ASSET_DIR = "core/engines"

        @Volatile private var known: Map<String, EngineProfile> = emptyMap()

        /** Loads the lines from the APK. Every process of the app does, at start. */
        fun init(assets: android.content.res.AssetManager) {
            if (known.isNotEmpty()) return
            load(assets.list(ASSET_DIR).orEmpty().filter { it.endsWith(".json") }.map { name ->
                assets.open("$ASSET_DIR/$name").bufferedReader().use { it.readText() }
            })
        }

        /** The lines from their JSON texts; what [init] and the JVM tests use. */
        fun load(texts: List<String>) {
            val profiles = texts.map(::parse)
            if (profiles.isEmpty()) throw IOException("no engine lines in $ASSET_DIR")
            known = profiles.associateBy { it.line }
        }

        /** One line's core/unity/engines/<line>.json. Unknown keys are refused: a typo is a build that fails much later. */
        fun parse(text: String): EngineProfile {
            val o = JSONObject(text)
            val line = o.getString("line")
            val unknown = o.keys().asSequence().toList() - FIELDS
            if (unknown.isNotEmpty()) throw IOException("engine $line: unknown key(s) $unknown")
            val d = EngineProfile(line)
            fun strings(key: String, default: List<String>) =
                o.optJSONArray(key)?.let { a -> (0 until a.length()).map { a.getString(it) } } ?: default
            return EngineProfile(
                line = line,
                editorApproxBytes = o.optLong("editorApproxBytes", d.editorApproxBytes),
                engineResources = o.optString("engineResources", d.engineResources),
                il2cppDefines = o.optString("il2cppDefines", d.il2cppDefines),
                userAssembliesOnly = o.optBoolean("userAssembliesOnly", d.userAssembliesOnly),
                il2cppTool = o.optString("il2cppTool", d.il2cppTool),
                classLibrary = if (o.has("classLibrary")) {
                    if (o.isNull("classLibrary")) null else o.getString("classLibrary")
                } else d.classLibrary,
                dotnetProfile = o.optString("dotnetProfile", d.dotnetProfile),
                editorWanted = strings("editorWanted", d.editorWanted),
                editorRequired = strings("editorRequired", d.editorRequired),
                buildScript = o.optString("buildScript", d.buildScript),
                baselib = o.optBoolean("baselib", d.baselib),
                staticLibOption = o.optBoolean("staticLibOption", d.staticLibOption),
                stubMissingApi = o.optBoolean("stubMissingApi", d.stubMissingApi),
                managedEtc = o.optBoolean("managedEtc", d.managedEtc),
                inlineStreamedTextures = o.optBoolean("inlineStreamedTextures", d.inlineStreamedTextures),
                enginePatches = o.optJSONArray("enginePatches")?.let { a ->
                    (0 until a.length()).map { EnginePatch.parse(line, a.getJSONObject(it)) }
                } ?: d.enginePatches,
                ilPatches = strings("ilPatches", d.ilPatches),
            )
        }

        private val FIELDS = setOf(
            "line", "editorApproxBytes", "engineResources", "il2cppDefines", "userAssembliesOnly",
            "il2cppTool", "classLibrary", "dotnetProfile", "editorWanted", "editorRequired",
            "buildScript", "baselib", "staticLibOption", "stubMissingApi", "managedEtc",
            "inlineStreamedTextures", "enginePatches", "ilPatches",
        )

        /** The line called [line] ("2022.3"), or null when there is no such file. */
        fun known(line: String): EngineProfile? = known[line]

        /**
         * The profile for Unity [version] ("2022.3.62f2"). A line this app has
         * not built with gets the nearest one at or below it -- 6000.1 builds
         * like 6000.0 until shown otherwise -- and anything older than every
         * known line gets the oldest.
         */
        fun of(version: String): EngineProfile {
            val lines = known
            if (lines.isEmpty()) throw IllegalStateException("no engine lines loaded; EngineProfile.init has not run")
            val line = lineOf(version)
            lines[line]?.let { return it }
            val key = key(line) ?: return lines.values.maxByOrNull { key(it.line) ?: 0 }!!
            return lines.values.filter { (key(it.line) ?: 0) <= key }.maxByOrNull { key(it.line) ?: 0 }
                ?: lines.values.minByOrNull { key(it.line) ?: 0 }!!
        }

        /** "2022.3.62f2" -> "2022.3". */
        fun lineOf(version: String): String = version.split('.').take(2).joinToString(".")

        private fun key(line: String): Long? {
            val parts = line.split('.')
            val major = parts.getOrNull(0)?.toLongOrNull() ?: return null
            val minor = parts.getOrNull(1)?.toLongOrNull() ?: 0
            return major * 1000 + minor
        }
    }
}
