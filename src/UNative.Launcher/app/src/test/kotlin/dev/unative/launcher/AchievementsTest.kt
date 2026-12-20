package dev.unative.launcher

import `in`.dragonbra.javasteam.types.KeyValue
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.nio.file.Files

class AchievementsTest {

    private fun kv(name: String, value: String? = null, vararg children: KeyValue) =
        KeyValue(name, value).apply { this.children.addAll(children) }

    /** Block 1: FIRST (bit 0), SECRET (bit 1, hidden, progress on KILLS). KILLS an int, DIST a float, RATE an avgrate. */
    private val schema: Achievements.Schema by lazy {
        val root = kv(
            "1313140", null,
            kv(
                "stats", null,
                kv(
                    "1", null,
                    kv("type", "ACHIEVEMENTS"),
                    kv(
                        "bits", null,
                        kv(
                            "0", null, kv("name", "FIRST"), kv("bit", "0"),
                            kv(
                                "display", null,
                                kv("name", null, kv("english", "First"), kv("german", "Erste")),
                                kv("desc", null, kv("english", "Do it")),
                                kv("hidden", "0"), kv("icon", "a.jpg"), kv("icon_gray", "a_gray.jpg"),
                            ),
                        ),
                        kv(
                            "1", null, kv("name", "SECRET"), kv("bit", "1"),
                            kv("display", null, kv("name", "Secret"), kv("hidden", "1")),
                            kv(
                                "progress", null, kv("min_val", "0"), kv("max_val", "100"),
                                kv("value", null, kv("operation", "statvalue"), kv("operand1", "KILLS")),
                            ),
                        ),
                    ),
                ),
                kv("2", null, kv("type", "INT"), kv("name", "KILLS"), kv("default", "0")),
                kv("3", null, kv("type", "FLOAT"), kv("name", "DIST")),
                kv("4", null, kv("type", "AVGRATE"), kv("name", "RATE")),
            ),
        )
        Achievements.parseSchema(1313140, root)
    }

    @Test
    fun schemaParsesBlocksTextsAndStats() {
        val first = schema.def("FIRST")!!
        assertEquals(1, first.block)
        assertEquals(0, first.bit)
        assertEquals("Erste", Achievements.text(first.displayName, "german"))
        assertEquals("First", Achievements.text(first.displayName, "french"))
        assertEquals("a_gray.jpg", first.iconGray)
        assertFalse(first.hidden)

        val secret = schema.def("SECRET")!!
        assertEquals(1, secret.bit)
        assertTrue(secret.hidden)
        assertEquals(mapOf("english" to "Secret"), secret.displayName)
        assertEquals(Achievements.Progress("KILLS", 0.0, 100.0), secret.progress)

        assertEquals(listOf("KILLS", "DIST", "RATE"), schema.stats.map { it.name })
        assertEquals(Achievements.StatType.FLOAT, schema.stat("dist")!!.type)
    }

    @Test
    fun unlockedIsTheLiveBitAndATimeWithoutItIsAReset() {
        val steam = Achievements.steamState(
            schema, "alice",
            values = mapOf(1 to 0b01, 2 to 7, 3 to java.lang.Float.floatToRawIntBits(2.5f)),
            unlockTimes = mapOf(1 to listOf(100, 200)),
        )
        assertEquals(mapOf("FIRST" to 100L), steam.unlocked)
        assertEquals(mapOf("SECRET" to 200L), steam.resets)
        assertEquals(7.0, steam.stats["KILLS"]!!, 0.0)
        assertEquals(2.5, steam.stats["DIST"]!!, 0.0)
    }

    @Test
    fun pendingSkipsWhatSteamHasPreResetUnlocksUnknownNamesAndOtherAccounts() {
        val steam = Achievements.steamState(schema, "alice", mapOf(1 to 0b01), mapOf(1 to listOf(100, 200)))

        val before = Achievements.LocalState("alice", mapOf("FIRST" to 50L, "SECRET" to 150L, "GONE" to 1L), emptyMap())
        assertTrue(Achievements.pending(schema, steam, before).isEmpty())

        val again = before.copy(unlocked = mapOf("SECRET" to 250L))
        assertEquals(mapOf("SECRET" to 250L), Achievements.pending(schema, steam, again))
        assertEquals(mapOf("SECRET" to 250L), Achievements.pending(schema, steam, again.copy(account = null)))
        assertTrue(Achievements.pending(schema, steam, again.copy(account = "bob")).isEmpty())
    }

    @Test
    fun pendingStatsOnlyRiseAndSkipAvgratesAndValuesSteamRefused() {
        val steam = Achievements.steamState(schema, "alice", mapOf(2 to 7), emptyMap(), rejected = mapOf("DIST" to 9.0))
        val local = Achievements.LocalState("alice", emptyMap(), mapOf("KILLS" to 7.0, "DIST" to 9.0, "RATE" to 3.0))
        assertTrue(Achievements.pendingStats(schema, steam, local).isEmpty())
        assertTrue(Achievements.pendingStats(schema, steam, local.copy(stats = mapOf("KILLS" to 5.0))).isEmpty())

        val moved = local.copy(stats = mapOf("kills" to 12.0, "DIST" to 10.0))
        assertEquals(mapOf("KILLS" to 12.0, "DIST" to 10.0), Achievements.pendingStats(schema, steam, moved).mapKeys { it.key.name })
    }

    @Test
    fun gameFileStartsTheGameFromSteamAndThisDevice() {
        val steam = Achievements.steamState(schema, "alice", mapOf(1 to 0, 2 to 7), mapOf(1 to listOf(100, 0)))
        val local = Achievements.LocalState("alice", mapOf("FIRST" to 50L, "SECRET" to 300L), mapOf("KILLS" to 9.0))
        val lines = Achievements.gameFile(1313140, 4, "alice", schema, steam, local).lines()

        assertEquals(listOf("unative-steam\t1", "app\t1313140", "pack\t4", "account\talice", "schema\t1"), lines.take(5))
        // FIRST was reset on Steam (time 100, bit clear) after this device's unlock at 50.
        assertEquals("a\tFIRST\t0\t0\t0\tFirst\tDo it\t\t\t", lines[5])
        assertEquals("a\tSECRET\t1\t300\t1\tSecret\t\tKILLS\t0\t100", lines[6])
        assertTrue("s\tKILLS\ti\t9" in lines)
        assertTrue("s\tRATE\ta\t0" in lines)

        val unknown = Achievements.gameFile(1, 8, null, null, null, Achievements.LocalState(null, mapOf("A\tB" to 7L), emptyMap()))
        assertTrue("schema\t0" in unknown.lines())
        assertTrue("a\tA B\t1\t7\t0\t\t" in unknown.lines())
    }

    @Test
    fun storeSendsWholeBlocksWithTheNewBitsAndEncodesStats() {
        val values = Achievements.storeValues(
            schema,
            live = mapOf(1 to 0b01),
            unlocks = listOf("SECRET"),
            stats = mapOf(schema.stat("KILLS")!! to 12.0, schema.stat("DIST")!! to 1.5),
        )
        assertEquals(0b11, values[1])
        assertEquals(12, values[2])
        assertEquals(java.lang.Float.floatToRawIntBits(1.5f), values[3])
    }

    @Test
    fun prepareKeepsEachAccountsUnlocksApartAndClaimsUnownedOnes() {
        val dir = Files.createTempDirectory("achievements").toFile()
        try {
            val local = File(dir, "local.json")
            local.writeText(JSONObject().put("account", "alice").put("unlocked", JSONObject().put("FIRST", 5)).toString())

            Achievements.prepare(dir, "bob")
            assertNull(Achievements.readLocal(dir))

            Achievements.prepare(dir, "alice")
            assertEquals(mapOf("FIRST" to 5L), Achievements.readLocal(dir)!!.unlocked)

            local.writeText(JSONObject().put("unlocked", JSONObject().put("SECRET", 9)).toString())
            Achievements.prepare(dir, null)
            assertNull(Achievements.readLocal(dir)!!.account)
            Achievements.prepare(dir, "bob")
            assertEquals("bob", Achievements.readLocal(dir)!!.account)
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test
    fun cachedFilesReadBackAsWritten() {
        val dir = Files.createTempDirectory("achievements").toFile()
        try {
            Achievements.writeSchema(dir, schema)
            assertEquals(schema, Achievements.readSchema(dir))
            val steam = Achievements.steamState(schema, "alice", mapOf(1 to 0b10, 2 to 3), mapOf(1 to listOf(0, 300)), now = 42)
            Achievements.writeSteam(dir, steam)
            assertEquals(steam, Achievements.readSteam(dir))
            assertNull(Achievements.steamFor(dir, "bob"))
        } finally {
            dir.deleteRecursively()
        }
    }
}
