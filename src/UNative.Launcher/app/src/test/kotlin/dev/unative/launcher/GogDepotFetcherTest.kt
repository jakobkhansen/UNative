package dev.unative.launcher

import org.json.JSONObject
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.ByteArrayOutputStream
import java.io.IOException
import java.security.MessageDigest
import java.util.zip.Deflater
import java.util.zip.DeflaterOutputStream

class GogDepotFetcherTest {

    @Test fun theNewestPublicGeneration2BuildIsPicked() {
        val listing = JSONObject(
            """{"items": [
                {"build_id": "9", "generation": 2, "branch": "beta", "public": true, "version_name": "beta", "link": "https://x/beta"},
                {"build_id": "8", "generation": 2, "branch": null, "public": false, "version_name": "hidden", "link": "https://x/hidden"},
                {"build_id": "7", "generation": 1, "branch": null, "public": true, "version_name": "old", "link": "https://x/gen1"},
                {"build_id": "6", "generation": 2, "branch": null, "public": true, "version_name": "2.1.9", "link": "https://x/meta"}
            ]}""",
        )
        assertEquals(GogDepotFetcher.Build("6", "2.1.9", "https://x/meta"), GogDepotFetcher.pickBuild(listing))
        assertNull(GogDepotFetcher.pickBuild(JSONObject("""{"items": []}""")))
    }

    @Test fun onlyTheBaseGames64BitDepotsAreTaken() {
        // Shaped like Enter the Gungeon's Windows build: a DLC's depots, 32-
        // and 64-bit depots of the game, and GOG's own bookkeeping depots.
        val meta = JSONObject(
            """{"depots": [
                {"manifest": "dlc", "productId": "1459847591", "languages": ["en-US"], "size": 1},
                {"manifest": "win32", "productId": "1456912569", "languages": ["en-US"], "osBitness": ["32"], "size": 1},
                {"manifest": "win64", "productId": "1456912569", "languages": ["en-US"], "osBitness": ["64"], "size": 1},
                {"manifest": "info", "productId": "1456912569", "languages": ["en-US"], "osBitness": ["64"], "isGogDepot": true},
                {"manifest": "german", "productId": "1456912569", "languages": ["de-DE"], "size": 1},
                {"manifest": "common", "productId": "1456912569", "languages": ["*"], "size": 1}
            ]}""",
        )
        assertEquals(listOf("win64", "common"), GogDepotFetcher.pickDepots(meta, "1456912569").map { it.manifest })
    }

    @Test fun manifestsAreReadIntoSafeRelativePaths() {
        val m = GogDepotFetcher.parseManifest(
            JSONObject(
                """{"depot": {"items": [
                    {"type": "DepotFile", "path": "EtG_Data\\Managed\\Assembly-CSharp.dll",
                     "chunks": [{"md5": "a", "compressedMd5": "b", "size": 10, "compressedSize": 5},
                                {"md5": "c", "compressedMd5": "d", "size": 4, "compressedSize": 3}]},
                    {"type": "DepotFile", "path": "Game.app/Contents/Info.plist",
                     "chunks": [{"md5": "e", "compressedMd5": "f", "size": 7, "compressedSize": 6}],
                     "sfcRef": {"offset": 100, "size": 7}},
                    {"type": "DepotDirectory", "path": "EtG_Data\\Logs"}
                ], "smallFilesContainer": {"chunks": [{"md5": "g", "compressedMd5": "h", "size": 200, "compressedSize": 90}]}}}""",
            ),
            "1",
        )
        assertEquals(listOf("EtG_Data/Managed/Assembly-CSharp.dll", "Game.app/Contents/Info.plist"), m.files.map { it.path })
        assertEquals(14L, m.files[0].size)
        assertEquals(GogDepotFetcher.SfcRef(100, 7), m.files[1].sfcRef)
        assertEquals(listOf("EtG_Data/Logs"), m.directories)
        assertEquals("h", m.smallFiles!!.single().compressedMd5)
    }

    @Test fun pathsOutsideTheGameAreRefused() {
        for (bad in listOf("../evil", "a/../../evil", "/etc/passwd", "C:\\Windows\\x.dll", "a//b", "")) {
            assertThrows(bad, IOException::class.java) { GogDepotFetcher.safeRelative(bad) }
        }
        assertEquals("a/b c/d.dll", GogDepotFetcher.safeRelative("a\\b c\\d.dll"))
    }

    @Test fun chunkUrlsFillTheSecureLinkTemplate() {
        val endpoint = JSONObject(
            """{"endpoint_name": "fastly", "url_format": "{base_url}/token=nva={expires_at}~token={token}{path}",
                "parameters": {"base_url": "https://gog-cdn-fastly.gog.com", "path": "/content-system/v2/store/1456912569",
                               "token": "abc", "expires_at": 1700000000}}""",
        )
        assertEquals(
            "https://gog-cdn-fastly.gog.com/token=nva=1700000000~token=abc/content-system/v2/store/1456912569/" +
                "83/6e/836ed9fc5a2f8f7b5ca829bf1264d184",
            GogDepotFetcher.chunkUrl(endpoint, "836ed9fc5a2f8f7b5ca829bf1264d184"),
        )
        // Twice from the same endpoint: the path is added to, not accumulated.
        assertEquals(
            GogDepotFetcher.chunkUrl(endpoint, "836ed9fc5a2f8f7b5ca829bf1264d184"),
            GogDepotFetcher.chunkUrl(endpoint, "836ed9fc5a2f8f7b5ca829bf1264d184"),
        )
    }

    @Test fun chunksAreInflatedAndBothChecksumsChecked() {
        val plain = ByteArray(5000) { (it % 17).toByte() }
        val packed = zlib(plain)
        val chunk = GogDepotFetcher.Chunk(md5(plain), md5(packed), plain.size.toLong(), packed.size.toLong())
        assertArrayEquals(plain, GogDepotFetcher.unpackChunk(packed, chunk))

        val damaged = packed.copyOf().also { it[it.size / 2] = (it[it.size / 2] + 1).toByte() }
        assertThrows(IOException::class.java) { GogDepotFetcher.unpackChunk(damaged, chunk) }
        assertThrows(IOException::class.java) {
            GogDepotFetcher.unpackChunk(packed, chunk.copy(md5 = "00000000000000000000000000000000"))
        }
        assertThrows(IOException::class.java) { GogDepotFetcher.unpackChunk(packed, chunk.copy(size = 4999)) }
    }

    @Test fun metaIsReadCompressedOrPlain() {
        val json = """{"version": 2, "installDirectory": "Enter the Gungeon"}"""
        assertEquals("Enter the Gungeon", GogDepotFetcher.decodeJson(zlib(json.toByteArray())).getString("installDirectory"))
        assertEquals(2, GogDepotFetcher.decodeJson(json.toByteArray()).getInt("version"))
    }

    @Test fun gamesNameHowGogSellsThem() {
        fun gog(store: String) = Game.parse(
            """{"schema": 1, "id": "t", "name": "T", "dataDir": "T_Data", "stores": {"gog": $store}}""",
            TestGames.standardRecipe,
        ).gog!!
        assertTrue(gog("""{"productId": "1", "os": "macos"}""").usesDepots)
        assertEquals("osx", GogDepotFetcher.galaxyOs("macos"))
        assertTrue(gog("""{"productId": "1", "installerPrefix": "data/noarch/game/"}""").usesInstaller)
        assertThrows(IOException::class.java) { gog("""{"productId": "1"}""") }
        assertThrows(IOException::class.java) { gog("""{"productId": "1", "os": "android"}""") }
    }

    private fun zlib(bytes: ByteArray): ByteArray {
        val out = ByteArrayOutputStream()
        DeflaterOutputStream(out, Deflater(6)).use { it.write(bytes) }
        return out.toByteArray()
    }

    private fun md5(bytes: ByteArray): String =
        MessageDigest.getInstance("MD5").digest(bytes).joinToString("") { "%02x".format(it) }
}
