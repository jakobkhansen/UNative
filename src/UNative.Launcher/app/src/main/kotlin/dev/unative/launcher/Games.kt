// The games this launcher can port, and which one is being worked on.
//
// Each game is a folder in the repository, games/<name>/, with a game.json
// that describes it: its name, where its files come from, what its build
// needs. Gradle validates every one of them and stages them into the APK as
// assets/games/<id>/game.json, with the list of ids in assets/games/catalog.json
// (see stageGames in build.gradle.kts). Nothing about a particular game is
// meant to be written in Kotlin; it is read from there.
//
// One game is "current" per process. The launcher's screens, the builder and
// the game's own process all act on one game at a time, and much of the code
// below them reaches for the game's ids and directories from places that have
// no screen to ask. The selection is kept in preferences so a process started
// later -- the game -- sees the game that was chosen before it. The porter,
// where builds run, is the exception: it is told which game in its intent and
// pins it (see pin), because the screens go on selecting other games while it
// works. The .NET builder processes it starts are handed paths and need no
// game of their own.

package dev.unative.launcher

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.IOException

data class Game(
    val id: String,
    val name: String,
    val shortName: String,
    val developer: String,
    val hidden: Boolean,
    /**
     * The Unity data folder, relative to the depot root: "<Game>_Data" for a
     * Linux or Windows build, "<Game>.app/Contents/Resources/Data" for macOS.
     */
    val dataDir: String,
    /** Game Unity version -> engine to build with, when they differ. */
    val engineForGame: Map<String, String>,
    val steam: Steam?,
    val gog: Gog?,
    /** Steam Cloud's root for the game's saves, as the desktop client names it. */
    val steamCloudRoot: String?,
    /** The assembly the patches compile into, and the core modules it includes. */
    val patchAssembly: String,
    val coreModules: List<String>,
    val features: Set<String>,
    val recipe: List<String>,
    /**
     * The whole game.json. Subsystems with a section of their own (saves,
     * player, native bridges...) read it from here in their own file, so
     * that adding one does not mean growing this class.
     */
    val raw: JSONObject,
) {
    data class Steam(val appId: Int, val depotId: Int, val os: String, val branch: String)
    /**
     * A game sold on GOG. [os] set: its files are downloaded from GOG's
     * content system for that platform ("windows", "macos", "linux"), as
     * Galaxy does (GogDepotFetcher). [installerPrefix] set: its Linux offline
     * installer is downloaded or picked and unpacked (GogInstaller), the game
     * being the installer's files under that prefix. [os] wins when both are.
     */
    data class Gog(val productId: String, val installerPrefix: String?, val os: String?) {
        val usesDepots: Boolean get() = os != null
        val usesInstaller: Boolean get() = os == null && installerPrefix != null
    }

    fun has(feature: String): Boolean = feature in features

    /** The APK's copy of this game's folder. */
    val assetDir: String get() = "games/$id"

    val steamOrThrow: Steam
        get() = steam ?: throw IOException("$name is not available from Steam")

    val gogOrThrow: Gog
        get() = gog ?: throw IOException("$name is not available from GOG")

    companion object {
        /**
         * Reads a game.json. Strict about what the build needs, because a
         * mistake here surfaces as a build failing half an hour in.
         */
        fun parse(json: String, standardRecipe: List<String>): Game {
            val o = JSONObject(json)
            val schema = o.optInt("schema", 0)
            if (schema != 1) throw IOException("unsupported game.json schema $schema")
            val id = o.getString("id")
            require(ID.matches(id)) { "bad game id \"$id\"" }

            val stores = o.optJSONObject("stores")
            val steam = stores?.optJSONObject("steam")?.let {
                Steam(it.getInt("appId"), it.getInt("depotId"), it.getString("os"), it.optString("branch", "public"))
            }
            val gog = stores?.optJSONObject("gog")?.let {
                val prefix = it.optString("installerPrefix").takeIf { p -> p.isNotEmpty() }
                val os = it.optString("os").takeIf { p -> p.isNotEmpty() }
                if (prefix == null && os == null) {
                    throw IOException("$id: stores.gog needs \"os\" (download from GOG) or \"installerPrefix\" (its Linux installer)")
                }
                if (os != null && os !in GOG_OSES) throw IOException("$id: stores.gog.os must be one of $GOG_OSES")
                Gog(it.getString("productId"), prefix, os)
            }
            val patches = o.optJSONObject("patches")
            val recipe = when (val r = o.opt("recipe")) {
                "standard", null -> standardRecipe
                is JSONArray -> r.strings()
                else -> throw IOException("$id: recipe must be \"standard\" or a list of steps")
            }
            if (recipe.isEmpty()) throw IOException("$id: the recipe has no steps")

            return Game(
                id = id,
                name = o.getString("name"),
                shortName = o.optString("shortName", o.getString("name")),
                developer = o.optString("developer", ""),
                hidden = o.optBoolean("hidden", false),
                dataDir = o.getString("dataDir"),
                engineForGame = o.optJSONObject("unity")?.optJSONObject("engineForGame")?.let { m ->
                    m.keys().asSequence().associateWith { m.getString(it) }
                }.orEmpty(),
                steam = steam,
                gog = gog,
                steamCloudRoot = o.optJSONObject("cloud")?.optJSONObject("steam")?.optString("root")
                    ?.takeIf { it.isNotEmpty() },
                patchAssembly = patches?.optString("assembly")?.takeIf { it.isNotEmpty() } ?: "GamePatches",
                coreModules = patches?.optJSONArray("core")?.strings().orEmpty(),
                features = o.optJSONArray("features")?.strings().orEmpty().toSet(),
                recipe = recipe,
                raw = o,
            )
        }

        private val ID = Regex("[a-z0-9][a-z0-9-]*")

        private val GOG_OSES = setOf("windows", "macos", "linux")

        private fun JSONArray.strings(): List<String> = (0 until length()).map { getString(it) }
    }
}

object Games {
    private const val PREFS = "games"
    private const val KEY_CURRENT = "current"

    @Volatile private var all: List<Game> = emptyList()
    @Volatile private var selected: Game? = null

    /** Loads the catalog from the APK. Once per process, before anything else needs a game. */
    fun init(context: Context) {
        if (all.isNotEmpty()) return
        val assets = context.assets
        val standard = JSONObject(assets.open("core/recipes/standard.json").bufferedReader().use { it.readText() })
            .getJSONArray("steps").let { a -> (0 until a.length()).map { a.getString(it) } }
        val ids = JSONArray(assets.open("games/catalog.json").bufferedReader().use { it.readText() })
        all = (0 until ids.length()).map { i ->
            val id = ids.getString(i)
            Game.parse(assets.open("games/$id/game.json").bufferedReader().use { it.readText() }, standard)
        }
        val saved = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getString(KEY_CURRENT, null)
        selected = all.firstOrNull { it.id == saved } ?: visible().firstOrNull() ?: all.firstOrNull()
    }

    /** For the JVM tests, which have no APK to read the catalog from. */
    internal fun initForTest(games: List<Game>) {
        all = games
        selected = games.firstOrNull()
    }

    fun all(): List<Game> = all

    /** The games to offer on the main screen. */
    fun visible(): List<Game> = all.filter { !it.hidden }

    fun get(id: String): Game? = all.firstOrNull { it.id == id }

    val current: Game
        get() = selected ?: throw IllegalStateException("no game is selected; Games.init has not run")

    /**
     * Makes [id] the game this process -- and every process started after
     * this -- works on. commit() rather than apply(): a builder started right
     * after this has to find it on disk.
     *
     * Not in a process [pin] has fixed to one game: there, a change of game
     * would be a build half made from one game and half from another.
     */
    fun select(context: Context, id: String) {
        val game = get(id) ?: throw IllegalArgumentException("no game \"$id\"")
        if (pinned) {
            LauncherLog.log("games: not selecting $id in a process pinned to ${selected?.id}")
            return
        }
        selected = game
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putString(KEY_CURRENT, id).commit()
    }

    /**
     * Fixes this process to [id], in memory only.
     *
     * For the porter (BuildService), which builds the game named in its
     * intent whatever the screens select meanwhile: the selection in
     * preferences is the screens', and a user who opens another game's page
     * mid-build changes it. Nothing is written, so the screens' selection is
     * left as they made it.
     */
    fun pin(id: String): Game {
        val game = get(id) ?: throw IllegalArgumentException("no game \"$id\"")
        selected = game
        pinned = true
        return game
    }

    @Volatile private var pinned = false

    /** Internal storage for the current game: anything exec()'d or mapped by the game. */
    fun internalDir(context: Context, game: Game = current): File =
        File(context.filesDir, "games/${game.id}").apply { mkdirs() }

    /**
     * External app storage for the current game: its files, its build, its
     * saves. Null when the volume is not mounted, as getExternalFilesDir is.
     */
    fun externalDir(context: Context, game: Game = current): File? =
        context.getExternalFilesDir(null)?.let { File(it, "games/${game.id}").apply { mkdirs() } }
}
