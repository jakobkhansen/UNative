package dev.unitynative.launcher

import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.io.IOException

class GamesTest {
    @get:Rule val temp = TemporaryFolder()

    @Test fun everyGameInTheRepositoryIsValid() {
        val dirs = TestGames.dirs()
        assertTrue("no games found", dirs.isNotEmpty())
        val ids = HashSet<String>()
        for (dir in dirs) {
            val game = TestGames.load(dir)
            assertTrue("${dir.name}: duplicate id ${game.id}", ids.add(game.id))
            Recipe.of(game)
            for (module in game.coreModules) {
                assertTrue("${game.id}: no core module $module", File(TestGames.repo, "core/patches/$module").isDirectory)
            }
            val icon = JSONObject(File(dir, "game.json").readText()).optString("icon")
            if (icon.isNotEmpty()) assertTrue("${game.id}: no $icon", File(dir, icon).isFile)
        }
    }

    @Test fun standardRecipeIsUsedWhenAsked() {
        val game = Game.parse(json("\"standard\""), TestGames.standardRecipe)
        assertEquals(TestGames.standardRecipe, game.recipe)
        assertEquals(game.recipe, Recipe.of(game))
    }

    @Test fun unknownOrMisorderedStepsAreRefused() {
        val unknown = Game.parse(json("""["acquire", "engine", "il2cpp", "native", "player-image", "teleport"]"""), emptyList())
        assertThrows(IOException::class.java) { Recipe.of(unknown) }
        val backwards = Game.parse(json("""["acquire", "engine", "native", "il2cpp", "player-image"]"""), emptyList())
        assertThrows(IOException::class.java) { Recipe.of(backwards) }
        val incomplete = Game.parse(json("""["acquire", "engine", "il2cpp"]"""), emptyList())
        assertThrows(IOException::class.java) { Recipe.of(incomplete) }
    }

    @Test fun gradleChecksTheSameStepsTheLauncherRuns() {
        val gradle = File(TestGames.repo, "src/UnityNative.Launcher/app/build.gradle.kts").readText()
        val block = Regex("""val knownSteps = setOf\(([^)]*)\)""").find(gradle)?.groupValues?.get(1)
            ?: error("knownSteps not found in build.gradle.kts")
        val steps = Regex("\"([^\"]+)\"").findAll(block).map { it.groupValues[1] }.toSet()
        assertEquals(Recipe.KNOWN.toSet(), steps)
    }

    @Test fun entryPointsOfEveryPartAreMerged() {
        val a = temp.newFolder("a").also {
            File(it, "entrypoints.json").writeText("""{"entryPoints": [{"className": "A", "methodName": "M", "loadTypes": 0}]}""")
        }
        val none = temp.newFolder("none")
        val b = temp.newFolder("b").also {
            File(it, "entrypoints.json").writeText(
                """{"_comment": ["x"], "entryPoints": [{"nameSpace": "N", "className": "B", "methodName": "M", "loadTypes": 2}]}""",
            )
        }
        val out = File(temp.root, "merged.json")
        PackageCompiler.mergeEntryPoints(listOf(a, none, b), out)
        val rows = JSONObject(out.readText()).getJSONArray("entryPoints")
        assertEquals(listOf("A", "B"), (0 until rows.length()).map { rows.getJSONObject(it).getString("className") })
        assertEquals("N", rows.getJSONObject(1).getString("nameSpace"))
    }

    @Test fun contentRootsFitTheCatalogsField() {
        val pkg = "com.jakobkhansen.unitynative"
        assertEquals("/data/data/$pkg/files/a/silksong", PlayerImage.contentRoot(pkg, "silksong"))
        val long = PlayerImage.contentRoot(pkg, "a-game-with-a-very-long-id")
        assertTrue(long.toByteArray().size <= PlayerImage.CATALOG_PATH_BYTES)
        assertEquals(long, PlayerImage.contentRoot(pkg, "a-game-with-a-very-long-id"))
        assertTrue(long != PlayerImage.contentRoot(pkg, "a-game-with-a-very-long-id2"))
        for (dir in TestGames.dirs()) {
            val root = PlayerImage.contentRoot(pkg, TestGames.load(dir).id)
            assertTrue(root, root.toByteArray().size <= PlayerImage.CATALOG_PATH_BYTES)
        }
    }

    private fun json(recipe: String) = """{"schema": 1, "id": "test", "name": "Test", "dataDir": "Test_Data", "recipe": $recipe}"""
}
