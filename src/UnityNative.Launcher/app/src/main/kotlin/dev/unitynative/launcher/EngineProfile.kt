// EngineProfile — what changes in the pipeline from one Unity release line to
// another.
//
// Everything else about a build follows the game (game.json) or is the same
// for every engine. These are the differences that follow the ENGINE: where a
// file sits in its Android module, a define its libil2cpp needs, how much of
// its editor archive has to be read. Keyed by major.minor, because that is
// the granularity at which Unity moves these things; a patch release of the
// same line builds the same way.
//
// 6000.0 is Silksong's line and was the only one before; 2022.3 is Cult of
// the Lamb's. A new line means a new entry here, found by building a game
// made with it -- not by guessing.

package dev.unitynative.launcher

data class EngineProfile(
    /** "6000.0", "2022.3". */
    val line: String,
    /**
     * Roughly how much of the Linux editor archive is read before il2cpp and
     * the unityaot class library have gone past. Only for the progress bar.
     */
    val editorApproxBytes: Long,
    /**
     * The engine's built-in resources ("unity default resources"), relative
     * to the Android module's root -- and, below "Data/", where the player
     * looks for them in its own Data folder.
     */
    val engineResources: String,
    /**
     * Extra preprocessor definitions for libil2cpp, beyond the ones Unity's
     * build graph gives every engine (build-il2cpp.sh's DEF). Empty for 6000.0
     * so its flag signature, and with it every cached object, stays as it was.
     */
    val il2cppDefines: String,
    /**
     * Take from the game's Managed folder only what ScriptingAssemblies.json
     * lists as the project's own (type 16). A Windows or macOS player ships
     * class-library assemblies the unityaot profile has no copy of, and il2cpp
     * handed two class libraries at once dies without saying why.
     */
    val userAssembliesOnly: Boolean,
) {
    /** Where [engineResources] goes in the player image, relative to its Data folder. */
    val engineResourcesInImage: String get() = engineResources.removePrefix("Data/")

    companion object {
        val UNITY_6000_0 = EngineProfile(
            line = "6000.0",
            editorApproxBytes = 640L * 1024 * 1024,
            engineResources = "Data/Resources/unity default resources",
            il2cppDefines = "",
            userAssembliesOnly = false,
        )

        val UNITY_2022_3 = EngineProfile(
            line = "2022.3",
            editorApproxBytes = 810L * 1024 * 1024,
            engineResources = "Data/unity default resources",
            // Carried over from the Cult of the Lamb port, whose libil2cpp
            // (this line's) was built and run with it: GNU strerror_r is the
            // one bionic declares.
            il2cppDefines = "-DIL2CPP_HAVE_GNU_STRERROR_R=1",
            userAssembliesOnly = true,
        )

        private val KNOWN = listOf(UNITY_6000_0, UNITY_2022_3).associateBy { it.line }

        /**
         * The profile for Unity [version] ("2022.3.62f2"). A line this app has
         * not built with gets the nearest one at or below it -- 6000.1 builds
         * like 6000.0 until shown otherwise -- and anything older than every
         * known line gets the oldest.
         */
        fun of(version: String): EngineProfile {
            val line = lineOf(version)
            KNOWN[line]?.let { return it }
            val key = key(line) ?: return UNITY_6000_0
            return KNOWN.values.filter { (key(it.line) ?: 0) <= key }.maxByOrNull { key(it.line) ?: 0 }
                ?: KNOWN.values.minByOrNull { key(it.line) ?: 0 }!!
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
