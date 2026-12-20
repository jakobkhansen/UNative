package dev.unative.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

/** Finding a game's files in a depot, by its game.json "dataDir" and "stores.steam.os". */
class DepotLayoutTest {
    @get:Rule val temp = TemporaryFolder()

    private fun use(name: String) = Games.initForTest(listOf(TestGames.load(File(TestGames.repo, "games/$name"))))

    private fun file(root: File, path: String) = File(root, path).apply { parentFile!!.mkdirs(); writeText(path) }

    private val bundle = "Cult Of The Lamb.app"
    private val fmod = "Contents/PlugIns/fmodstudio.bundle/Contents/MacOS/fmodstudio"

    /** A macOS depot of Cult of the Lamb, at [root]. */
    private fun macDepot(root: File): File {
        file(root, "$bundle/Contents/Resources/Data/globalgamemanagers")
        file(root, "$bundle/Contents/Resources/Data/StreamingAssets/aa/catalog.json")
        file(root, "$bundle/Contents/Frameworks/UnityPlayer.dylib")
        file(root, "$bundle/$fmod")
        return root
    }

    @Test fun aMacBundleIsFoundWhereverItWasPutAndItsDataInsideIt() {
        use("cultofthelamb")
        val wrapped = macDepot(temp.newFolder("Downloads", "depot_1313142"))
        val picked = File(temp.root, "Downloads")
        val app = File(wrapped, bundle)
        for (depot in listOf(wrapped, picked, app)) {
            assertEquals(depot.path, File(app, "Contents/Resources/Data"), PlayerImage.depotData(depot))
            assertEquals(app, PlayerImage.copyRoot(depot))
            assertNull(PlayerImage.foreignBuild(depot))
        }
        assertEquals(File(app, fmod), PlayerImage.depotFile(picked, "$bundle/$fmod"))
        assertEquals("Contents/Resources/Data/globalgamemanagers", PlayerImage.lastFileInCopyRoot())
    }

    @Test fun aRenamedBundleStillCountsAndIsCopiedUnderTheGamesName() {
        use("cultofthelamb")
        val depot = temp.newFolder("depot")
        file(depot, "CotL.app/Contents/Resources/Data/globalgamemanagers")
        assertEquals(File(depot, "CotL.app"), PlayerImage.copyRoot(depot))
        assertEquals(bundle, PlayerImage.copyRootName())
    }

    @Test fun aBundleMissingItsDataIsAnUnfinishedCopy() {
        use("cultofthelamb")
        val depot = temp.newFolder("depot")
        file(depot, "$bundle/Contents/Resources/Data/level0")
        assertNull(PlayerImage.depotData(depot))
        assertTrue(PlayerImage.depotProblem(depot), PlayerImage.depotProblem(depot).startsWith("\"$bundle\" is there"))
    }

    @Test fun theWindowsBuildOfAMacPortIsTheWrongOne() {
        use("cultofthelamb")
        val depot = temp.newFolder("win")
        file(depot, "UnityPlayer.dll")
        file(depot, "Cult Of The Lamb_Data/globalgamemanagers")
        assertEquals(PlayerImage.ForeignBuild("windows", "Windows", 1313141), PlayerImage.foreignBuild(depot))
        assertEquals(
            "that is the Windows version of Cult of the Lamb (depot 1313141). " +
                "This port is built from the macOS version, depot 1313142",
            PlayerImage.wrongBuildProblem(depot),
        )
        assertNull(PlayerImage.depotData(depot))
    }

    @Test fun silksongStillWantsItsLinuxBuildAndSaysSoAsBefore() {
        use("silksong")
        val linux = temp.newFolder("linux")
        file(linux, "UnityPlayer.so")
        file(linux, "Hollow Knight Silksong_Data/globalgamemanagers")
        assertNull(PlayerImage.foreignBuild(linux))
        assertEquals(File(linux, "Hollow Knight Silksong_Data"), PlayerImage.depotData(linux))
        assertEquals(PlayerImage.depotData(linux), PlayerImage.copyRoot(linux))
        assertEquals("globalgamemanagers", PlayerImage.lastFileInCopyRoot())

        val mac = temp.newFolder("mac")
        file(mac, "Hollow Knight Silksong.app/Contents/Resources/Data/globalgamemanagers")
        assertEquals(PlayerImage.ForeignBuild("macos", "macOS", 1030302), PlayerImage.foreignBuild(mac))
        assertEquals(
            "that is the macOS version of Silksong (depot 1030302). This port is built from the Linux version, depot 1030303",
            PlayerImage.wrongBuildProblem(mac),
        )
    }

    @Test fun aNativeGameIsFoundByItsProgram() {
        use("ftl")
        val depot = temp.newFolder("Downloads", "ftl-linux")
        file(depot, "FTL")
        file(depot, "data/ftl.dat")
        // The data folder without the program is not the game yet: a copy that has not finished.
        assertNull(PlayerImage.depotData(depot))
        file(depot, "data/FTL.amd64")
        val picked = File(temp.root, "Downloads")
        for (d in listOf(depot, picked)) {
            assertEquals(File(depot, "data"), PlayerImage.depotData(d))
            assertNull(PlayerImage.foreignBuild(d))
        }
        assertEquals("FTL.amd64", PlayerImage.lastFileInCopyRoot())
        assertEquals(File(depot, "data/FTL.amd64"), Recomp.programIn(picked, Games.current))
    }

    @Test fun aWholeBundleIsCopiedWithItsDataLast() {
        use("cultofthelamb")
        val app = File(macDepot(temp.newFolder("picked")), bundle)
        val dest = File(temp.root, "app/depot/$bundle")
        val order = mutableListOf<String>()
        DepotCopy.copyTree(app, dest, last = PlayerImage.lastFileInCopyRoot(), copy = { from, to ->
            order += from.relativeTo(app).invariantSeparatorsPath
            DepotCopy.copyFile(from, to)
        })
        assertEquals("Contents/Resources/Data/globalgamemanagers", order.last())
        assertTrue(File(dest, fmod).isFile)
        assertEquals(File(dest, "Contents/Resources/Data"), PlayerImage.depotData(File(temp.root, "app/depot")))
    }
}
