package dev.unative.launcher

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
                assertTrue("${game.id}: no core module $module", File(TestGames.repo, "core/unity/patches/$module").isDirectory)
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
        val gradle = File(TestGames.repo, "src/UNative.Launcher/app/build.gradle.kts").readText()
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
        val pkg = "com.jakobkhansen.unative"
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

    @Test fun newStepsAreCheckedForOrderAndTheirFields() {
        val base = listOf("acquire", "engine", "il2cpp", "native", "player-image")
        fun game(steps: List<String>, extra: String = "") = Game.parse(
            """{"schema": 1, "id": "test", "name": "Test", "dataDir": "Test_Data", $extra
               "recipe": ${steps.joinToString(",", "[", "]") { "\"$it\"" }}}""",
            emptyList(),
        )
        val fields = """"ilPatches": {"game": true}, "fmod": {"macho": "Test.app/fmodstudio"},"""
        val good = listOf("acquire", "engine", "engine-patch:gamepad-keys", "il-patches", "il2cpp", "native",
            "fmod-bridge", "steam-stub", "player-image")
        assertEquals(good, Recipe.of(game(good, fields)))
        // Out of order.
        assertThrows(IOException::class.java) {
            Recipe.of(game(listOf("acquire", "engine", "il2cpp", "il-patches", "native", "player-image"), fields))
        }
        assertThrows(IOException::class.java) {
            Recipe.of(game(listOf("acquire", "engine-patch:gamepad-keys", "engine", "il2cpp", "native", "player-image")))
        }
        assertThrows(IOException::class.java) {
            Recipe.of(game(listOf("acquire", "engine", "fmod-bridge", "il2cpp", "native", "player-image"), fields))
        }
        // A step without the game.json field it needs.
        assertThrows(IOException::class.java) { Recipe.of(game(base.take(2) + "il-patches" + base.drop(2))) }
        assertThrows(IOException::class.java) { Recipe.of(game(base.take(3) + "fmod-bridge" + base.drop(3))) }
    }

    @Test fun aNativeGameHasARecipeOfItsOwn() {
        fun game(steps: List<String>, recomp: Boolean) = Game.parse(
            """{"schema": 1, "id": "n", "name": "N", "dataDir": "data",
               ${if (recomp) "\"recomp\": {\"exe\": \"data/N.amd64\"}," else ""}
               "recipe": ${steps.joinToString(",", "[", "]") { "\"$it\"" }}}""",
            emptyList(),
        )
        assertEquals(Recipe.NATIVE_RECIPE, Recipe.of(game(Recipe.NATIVE_RECIPE, recomp = true)))
        assertEquals(Recomp.Options("data/N.amd64", "data"), Recomp.of(game(Recipe.NATIVE_RECIPE, recomp = true)))
        // Unity's steps are not a native game's, a native game's are not a Unity game's, and the order holds.
        assertThrows(IOException::class.java) {
            Recipe.of(game(listOf("acquire", "engine", "il2cpp", "native", "player-image"), recomp = true))
        }
        assertThrows(IOException::class.java) { Recipe.of(game(Recipe.NATIVE_RECIPE, recomp = false)) }
        assertThrows(IOException::class.java) { Recipe.of(game(Recipe.NATIVE_RECIPE.reversed(), recomp = true)) }
    }

    @Test fun silksongBuildsAsItAlwaysHas() {
        val silksong = TestGames.load(File(TestGames.repo, "games/silksong"))
        assertEquals(PlayerOptions(), PlayerOptions.of(silksong))
        assertEquals("21", PlayerOptions.of(silksong).graphicsApisArg)
        // Nothing appended to its installation signature, so an app update
        // that only adds these does not make it build again.
        assertEquals("", Recipe.versions(silksong))
    }

    @Test fun playerOptionsAreRead() {
        fun options(player: String) = PlayerOptions.of(
            Game.parse("""{"schema": 1, "id": "t", "name": "T", "dataDir": "T_Data", "player": $player}""", TestGames.standardRecipe),
        )
        val metal = options("""{"graphicsApis": [21, 11], "hdrMode": 2, "shaders": "metal"}""")
        assertEquals(listOf(21, 11), metal.graphicsApis)
        assertEquals("21,11", metal.graphicsApisArg)
        assertEquals(2, metal.hdrMode)
        assertTrue(metal.metalShaders)
        assertEquals(PlayerOptions(), options("{}"))
        assertThrows(IOException::class.java) { options("""{"shaders": "d3d11"}""") }
        assertThrows(IOException::class.java) { options("""{"graphicsApis": []}""") }
    }

    @Test fun engineProfilesFollowTheUnityLine() {
        TestGames.loadEngines()
        val l6000 = EngineProfile.known("6000.0")!!
        val l2022 = EngineProfile.known("2022.3")!!
        val l2017 = EngineProfile.known("2017.4")!!
        assertEquals(l2022, EngineProfile.of("2022.3.62f2"))
        assertEquals(l6000, EngineProfile.of("6000.0.61f1"))
        assertEquals(l6000, EngineProfile.of("6000.0.50f1-uum-100966-branch1"))
        // A newer line builds like the nearest one below it until shown otherwise.
        assertEquals(l6000, EngineProfile.of("6000.2.1f1"))
        assertEquals(l2022, EngineProfile.of("2023.1.0f1"))
        assertEquals(l2017, EngineProfile.of("2017.4.27f1"))
        // What 6000.0 and 2022.3 were before the lines became data.
        assertEquals(EngineProfile("6000.0"), l6000)
        assertEquals(EngineProfile("2022.3", editorApproxBytes = 810L * 1024 * 1024,
            engineResources = "Data/unity default resources",
            il2cppDefines = "-DIL2CPP_HAVE_GNU_STRERROR_R=1", userAssembliesOnly = true), l2022)
        assertEquals("Resources/unity default resources", l6000.engineResourcesInImage)
        assertEquals("unity default resources", l2022.engineResourcesInImage)
        // A script a line names must be one the APK stages (assets/core/ from core/unity/).
        for (line in listOf(l6000, l2022, l2017)) {
            val script = line.buildScript
            val inRepo = script.replaceFirst("core/", "core/unity/")
            assertTrue(script, script == "ondevice/build-il2cpp.sh" || File(TestGames.repo, inRepo).isFile)
        }
        assertThrows(IOException::class.java) { EngineProfile.parse("""{"line": "1.0", "baselibb": false}""") }
    }

    @Test fun aJsonCatalogIsRepointedLocationByLocation() {
        val src = temp.newFile("catalog.json").apply {
            writeText(
                """{"m_InternalIds":["{UnityEngine.AddressableAssets.Addressables.RuntimePath}\\StandaloneOSX\\a_b.bundle",""" +
                    """"Assets/Keep.prefab","{UnityEngine.AddressableAssets.Addressables.RuntimePath}/x/c.bundle"]}""",
            )
        }
        val out = File(temp.root, "out.json")
        assertEquals(2, PlayerImage.repointCatalog(src, out, "/data/data/p/files/a/g/"))
        assertEquals(
            """{"m_InternalIds":["/data/data/p/files/a/g/StandaloneOSX/a_b.bundle",""" +
                """"Assets/Keep.prefab","/data/data/p/files/a/g/x/c.bundle"]}""",
            out.readText(),
        )
    }

    private fun json(recipe: String) = """{"schema": 1, "id": "test", "name": "Test", "dataDir": "Test_Data", "recipe": $recipe}"""
}
