// SaveProfile — where a game keeps its saves, and how they go to the cloud.
//
// Read from the "cloud" section of the game's game.json (documented in
// games/README.md). One sync engine serves every game (CloudSync); what
// differs between games is only this:
//
//   * the save folder, relative to the game's persistentDataPath (which on
//     Android is the game's external files directory, Games.externalDir;
//     a game that runs natively has its program's home there, Recomp.HOME,
//     and keeps its saves below it);
//   * which files in it are saves ("files"), and which of those the game
//     rotates out on its own, so that a copy the device no longer has is
//     removed from the cloud even if the two sides never agreed on it
//     ("prune");
//   * temporaries a failed save of the game's leaves behind ("strandedTemps"),
//     and folders whose files the game has to own to write ("adopt") -- see
//     SaveDir;
//   * the store layouts: where Steam Cloud and GOG's cloud keep the files.
//
// Nothing about a particular game is written here; a game without a "cloud"
// section has no cloud saves and no save folder to prepare.

package dev.unative.launcher

import org.json.JSONArray
import org.json.JSONObject
import java.io.IOException

data class SaveProfile(
    /** The save folder, relative to persistentDataPath. */
    val dir: String,
    /** Globs (`*`, `?`, case-insensitive) naming the files that sync. Dot-files never do. */
    val files: List<String>,
    /** Saves the game rotates out itself: deleted from the cloud whenever the device no longer has them. */
    val prune: List<String>,
    /** Temporaries of the game's own that a failed save leaves in [dir]: deleted before every launch. */
    val strandedTemps: List<String>,
    /** Folders under persistentDataPath whose files are taken over by the app before a launch. */
    val adopt: List<String>,
    val steam: Steam?,
    val gog: Gog?,
) {
    /**
     * Steam Cloud's names for the saves: `<root><folder>/<file>`.
     *
     * With [root], the layout is known: the saves go to exactly that folder,
     * and an account with nothing there yet gets it. Without one, the root is
     * read off the entries already in a folder called [folder] -- for games
     * whose Steam Auto-Cloud root Steam spells per platform -- and
     * [fallbackRoot] is used only when there are none. `{accountId}` in
     * [folder] is the signed-in account's 32-bit id, `{steamId64}` its 64-bit SteamID.
     */
    data class Steam(val root: String?, val folder: String, val fallbackRoot: String?)

    /** GOG's cloud: the location its remote config names for the saves. */
    data class Gog(val location: String)

    /** Whether a file by this name in the save folder is a save that syncs. */
    fun syncs(name: String): Boolean = !name.startsWith(".") && matches(name)

    /** Whether a cloud entry by this name is one of the saves. */
    fun matches(name: String): Boolean = files.any { glob(it, name) }

    /** Whether the game rotates this file out on its own. See [prune]. */
    fun prunes(name: String): Boolean = prune.any { glob(it, name) }

    fun isStrandedTemp(name: String): Boolean = strandedTemps.any { glob(it, name) }

    companion object {
        /** The current game's profile, or null when it has no cloud saves. */
        fun of(game: Game): SaveProfile? = game.raw.optJSONObject("cloud")?.let(::parse)

        /**
         * Steam's own Auto-Cloud rules say where the saves are (SteamAutoCloud,
         * read when the store is opened): no "cloud" section, or one without a
         * "steam" layout, whose fields are then hints -- "dir" where the
         * Android game keeps them when that differs from what the rules imply,
         * and prune/strandedTemps/adopt/gog as for an explicit profile.
         * `"cloud": false` turns cloud saves off.
         */
        fun isAuto(game: Game): Boolean {
            if (!game.raw.has("cloud")) return true
            return game.raw.optJSONObject("cloud")?.has("steam") == false
        }

        fun require(game: Game): SaveProfile =
            of(game) ?: throw IOException("${game.name} has no cloud saves")

        fun parse(o: JSONObject): SaveProfile {
            val dir = o.optString("dir")
            // Without a Steam layout the section is hints, and dir may be
            // left to Steam's rules.
            val hints = !o.has("steam")
            if ((dir.isEmpty() && !hints) || dir.startsWith("/") || ".." in dir.split('/')) {
                throw IOException("cloud.dir must be a folder below persistentDataPath")
            }
            return SaveProfile(
                dir = dir,
                files = o.optJSONArray("files")?.strings() ?: if (hints) emptyList() else listOf("*"),
                prune = o.optJSONArray("prune")?.strings().orEmpty(),
                strandedTemps = o.optJSONArray("strandedTemps")?.strings().orEmpty(),
                adopt = o.optJSONArray("adopt")?.strings().orEmpty(),
                steam = o.optJSONObject("steam")?.let { s ->
                    val root = s.optString("root").takeIf { it.isNotEmpty() }
                    val fallback = s.optString("fallbackRoot").takeIf { it.isNotEmpty() }
                    val folder = s.optString("folder").trim('/')
                    if (root == null && (fallback == null || folder.isEmpty())) {
                        throw IOException("cloud.steam needs a root, or a folder and a fallbackRoot")
                    }
                    Steam(root, folder, fallback)
                },
                gog = o.optJSONObject("gog")?.let { Gog(it.optString("location", "saves").trim('/')) },
            )
        }

        /** `*` and `?` over a whole file name, ignoring case. */
        internal fun glob(pattern: String, name: String): Boolean {
            val regex = buildString {
                for (c in pattern) when (c) {
                    '*' -> append(".*")
                    '?' -> append('.')
                    else -> append(Regex.escape(c.toString()))
                }
            }
            return Regex(regex, RegexOption.IGNORE_CASE).matches(name)
        }

        private fun JSONArray.strings(): List<String> = (0 until length()).map { getString(it) }
    }
}
