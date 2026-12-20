package dev.unative.launcher

import org.json.JSONObject
import java.io.File

/** The repository's own games, for tests of code that reads Games.current. */
object TestGames {
    val repo: File by lazy {
        generateSequence(File(System.getProperty("user.dir")).absoluteFile) { it.parentFile }
            .firstOrNull { File(it, "games").isDirectory && File(it, "core/unity/recipes/standard.json").isFile }
            ?: error("no games/ above ${System.getProperty("user.dir")}")
    }

    val standardRecipe: List<String> by lazy {
        JSONObject(File(repo, "core/unity/recipes/standard.json").readText()).getJSONArray("steps")
            .let { a -> (0 until a.length()).map { a.getString(it) } }
    }

    fun dirs(): List<File> =
        File(repo, "games").listFiles { f -> File(f, "game.json").isFile }.orEmpty().sortedBy { it.name }

    fun load(dir: File): Game = Game.parse(File(dir, "game.json").readText(), standardRecipe)

    /** The engine lines from core/unity/engines, as the app loads them from its assets. */
    fun loadEngines() {
        EngineProfile.load(File(repo, "core/unity/engines").listFiles { f -> f.name.endsWith(".json") }!!.map { it.readText() })
    }

    fun useSilksong() {
        Games.initForTest(listOf(load(File(repo, "games/silksong"))))
    }
}
