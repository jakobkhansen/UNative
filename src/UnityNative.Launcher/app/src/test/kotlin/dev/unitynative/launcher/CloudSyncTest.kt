package dev.unitynative.launcher

import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.io.IOException

/** The sync engine every game shares, against a cloud kept in memory. */
class CloudSyncTest {
    @get:Rule val temp = TemporaryFolder()

    private lateinit var saves: File
    private lateinit var stateFile: File
    private val silksong = SaveProfile("default", listOf("*"), listOf("*.bak*"), emptyList(), emptyList(), null, null)
    private val cotl = SaveProfile("saves", listOf("*.json", "*.mp"), emptyList(), emptyList(), emptyList(), null, null)

    private val quiet = object : CloudSync.Log {
        override fun info(message: String) = Unit
        override fun error(message: String, t: Throwable) = Unit
    }

    /** A cloud folder: name -> (bytes, timestamp). */
    private open class FakeStore(override val account: String = "steam:someone") : CloudStore {
        val files = sortedMapOf<String, Pair<ByteArray, Long>>()
        /** Uploads Steam accepts and then does not keep. */
        val dropped = mutableSetOf<String>()
        override val label = "fake cloud"
        override val profile = SaveProfile("saves", listOf("*"), emptyList(), emptyList(), emptyList(), null, null)
        override fun list() = synchronized(files) {
            files.map { (name, v) -> CloudFile("root/$name", name, v.first.size.toLong(), v.second) }
        }
        override fun pathFor(basename: String) = "root/$basename"
        override fun download(file: CloudFile) = synchronized(files) { files.getValue(file.basename).first }
        override fun upload(path: String, content: ByteArray, mtimeUnix: Long) {
            val name = path.removePrefix("root/")
            if (name !in dropped) synchronized(files) { files[name] = content to mtimeUnix }
        }
        override fun delete(file: CloudFile) {
            synchronized(files) { files.remove(file.basename) }
        }
        override fun close() = Unit
        fun put(name: String, text: String, stamp: Long) {
            files[name] = text.toByteArray() to stamp
        }
    }

    @Before fun setUp() {
        saves = temp.newFolder("saves")
        stateFile = File(temp.root, "internal/cloud-sync-state.txt")
    }

    private fun local(name: String, text: String, stamp: Long) =
        File(saves, name).apply { writeText(text); setLastModified(stamp * 1000L) }

    private fun state(account: String = "steam:someone") = CloudSync.SyncState.load(stateFile, account)

    private fun analyzePush(store: FakeStore, profile: SaveProfile): CloudSync.PushAnalysis {
        val state = state(store.account)
        return CloudSync.planPush(
            CloudSync.collectLocalSaveFiles(saves, profile),
            CloudSync.saves(store.list(), profile, quiet), state, profile, store::pathFor, quiet,
        ).also { state.save(quiet) }
    }

    private fun analyzePull(store: FakeStore, profile: SaveProfile): CloudSync.PullAnalysis {
        val state = state(store.account)
        return CloudSync.planPull(saves, CloudSync.saves(store.list(), profile, quiet), state, quiet)
            .also { state.save(quiet) }
    }

    private fun push(store: FakeStore, a: CloudSync.PushAnalysis): List<CloudSync.Event> {
        val events = java.util.Collections.synchronizedList(mutableListOf<CloudSync.Event>())
        runBlocking { CloudSync.push(store, stateFile, a.all, a.toDelete, quiet) { events += it } }
        return events
    }

    private fun pull(store: FakeStore, a: CloudSync.PullAnalysis): List<CloudSync.Event> {
        val events = java.util.Collections.synchronizedList(mutableListOf<CloudSync.Event>())
        runBlocking { CloudSync.pull(store, stateFile, a.toDownload + a.conflicts, quiet) { events += it } }
        return events
    }

    @Test fun aCloudSaveThisDeviceNeverHadIsDownloadedAndNeverDeletedByAPush() {
        val store = FakeStore().apply { put("slot_1.mp", "from the PC", 200) }
        local("slot_0.mp", "mine", 100)

        val push = analyzePush(store, cotl)
        assertTrue(push.toDelete.isEmpty())
        assertEquals(listOf("slot_0.mp"), push.toUpload.map { it.localFile.name })

        val pullA = analyzePull(store, cotl)
        assertEquals(listOf("slot_1.mp"), pullA.toDownload.map { it.cloudFile.basename })
    }

    @Test fun aSaveDeletedHereAfterASyncIsDeletedFromTheCloudAndNotBroughtBack() {
        val store = FakeStore().apply { put("slot_0.mp", "a", 100); put("slot_1.mp", "b", 100) }
        local("slot_0.mp", "a", 100)
        local("slot_1.mp", "b", 100)
        // Agreed on both, at 100.
        analyzePull(store, cotl)

        File(saves, "slot_1.mp").delete()
        val pullA = analyzePull(store, cotl)
        assertTrue(pullA.toDownload.isEmpty())
        assertEquals(listOf("slot_1.mp"), pullA.skipped.filter { it == "slot_1.mp" })

        val pushA = analyzePush(store, cotl)
        assertEquals(listOf("slot_1.mp"), pushA.toDelete.map { it.basename })
        push(store, pushA)
        assertFalse("slot_1.mp" in store.files)
        assertFalse(state().agreed("slot_1.mp", 100))
    }

    @Test fun aSaveDeletedFromTheCloudElsewhereIsNotUploadedAgainUnlessChangedHere() {
        val store = FakeStore().apply { put("slot_0.mp", "a", 100) }
        local("slot_0.mp", "a", 100)
        analyzePull(store, cotl)
        store.files.remove("slot_0.mp")

        assertTrue(analyzePush(store, cotl).toUpload.isEmpty())
        local("slot_0.mp", "played on", 150)
        assertEquals(listOf("slot_0.mp"), analyzePush(store, cotl).toUpload.map { it.localFile.name })
    }

    @Test fun rotatedOutBackupsArePrunedEvenIfNeverInSyncButOtherSavesAreNot() {
        val store = FakeStore().apply {
            put("user1.dat.bak1", "old backup", 50)
            put("user2.dat", "a slot made on the PC", 60)
        }
        local("user1.dat", "slot", 100)
        val a = analyzePush(store, silksong)
        assertEquals(listOf("user1.dat.bak1"), a.toDelete.map { it.basename })
    }

    @Test fun nothingIsDeletedWhenNoLocalSavesAreVisible() {
        val store = FakeStore().apply { put("user1.dat.bak1", "x", 50); put("user1.dat", "y", 50) }
        local("user1.dat", "y", 50)
        analyzePull(store, silksong)
        File(saves, "user1.dat").delete()
        assertTrue(analyzePush(store, silksong).toDelete.isEmpty())
    }

    @Test fun onlyTheProfilesFilesSync() {
        val store = FakeStore().apply { put("slot_0.mp", "a", 100); put("Player.log", "x", 100) }
        local("settings.json", "s", 100)
        local("notes.txt", "n", 100)
        local(".nomedia", "", 100)
        assertEquals(listOf("slot_0.mp"), analyzePull(store, cotl).toDownload.map { it.cloudFile.basename })
        val push = analyzePush(store, cotl)
        assertEquals(listOf("settings.json"), push.toUpload.map { it.localFile.name })
        assertTrue(push.toDelete.isEmpty())
    }

    @Test fun anUploadTheCloudDidNotKeepFailsAndIsNotAgreedOn() {
        val store = FakeStore().apply { dropped += "user1.dat" }
        local("user1.dat", "slot", 100)
        local("shared.dat", "shared", 100)
        val events = push(store, analyzePush(store, silksong))
        assertEquals(CloudSync.Event.Complete(1, 1, 10), events.last())
        assertTrue(state().agreed("shared.dat", 100))
        assertFalse(state().agreed("user1.dat", 100))
    }

    @Test fun aPushSnapsLocalTimesToWhatTheCloudKept() {
        val store = object : FakeStore() {
            // Steam keeps the old timestamp for bytes it already has.
            override fun upload(path: String, content: ByteArray, mtimeUnix: Long) = super.upload(path, content, 90)
        }
        local("shared.dat", "same", 100)
        push(store, analyzePush(store, silksong))
        assertEquals(90_000L, File(saves, "shared.dat").lastModified())
        assertTrue(state().agreed("shared.dat", 90))
    }

    @Test fun aPullWritesWholeFilesAtTheCloudsTimeAndLeavesNoTemporaries() {
        val store = FakeStore().apply { put("slot_0.mp", "cloud copy", 300) }
        local("slot_0.mp", "older", 100)
        val events = pull(store, analyzePull(store, cotl))
        assertEquals(CloudSync.Event.Complete(1, 0, 10), events.last())
        assertEquals("cloud copy", File(saves, "slot_0.mp").readText())
        assertEquals(300_000L, File(saves, "slot_0.mp").lastModified())
        assertEquals(listOf("slot_0.mp"), saves.list()!!.toList())
        assertTrue(state().agreed("slot_0.mp", 300))
    }

    @Test fun aFailedDownloadLeavesTheLocalSaveAsItWas() {
        val store = object : FakeStore() {
            override fun download(file: CloudFile): ByteArray = throw IOException("connection lost")
        }.apply { put("slot_0.mp", "cloud copy", 300) }
        local("slot_0.mp", "mine", 100)
        val events = pull(store, analyzePull(store, cotl))
        assertEquals(CloudSync.Event.Complete(0, 1, 0), events.last())
        assertEquals("mine", File(saves, "slot_0.mp").readText())
    }

    @Test fun whatWasAgreedIsKeptPerAccount() {
        state("steam:someone").apply { agree("slot_0.mp", 100) }.save(quiet)
        assertTrue(state("steam:someone").agreed("slot_0.mp", 100))
        assertFalse(state("steam:someone else").agreed("slot_0.mp", 100))
        assertFalse(state("gog:someone").agreed("slot_0.mp", 100))
    }

    @Test fun atomicWritesReplaceAnExistingFile() {
        val target = File(saves, "user1.dat").apply { writeText("old") }
        CloudSync.writeAtomically(target, "new".toByteArray())
        assertArrayEquals("new".toByteArray(), target.readBytes())
        assertEquals(listOf("user1.dat"), saves.list()!!.toList())
    }
}
