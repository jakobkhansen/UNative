// CloudSync — high-level orchestrator for cloud-save sync operations, for
// every game: what differs between games is their save profile (SaveProfile,
// the "cloud" section of game.json), and where the saves go is the store
// (CloudStore: Steam Cloud or GOG's cloud, whichever account is signed in).
//
// Pull: analyzePull → pullItems. Compares each cloud entry's timestamp
// against the matching local file's mtime, buckets them into safe
// (cloud strictly newer or local-doesn't-exist) and conflicting (local
// strictly newer) sets. Caller is expected to feed pullItems either
// just the safe set (no-prompt path) or the union of safe + conflicts
// (after the user OK'd overwriting local progress with older cloud
// data). All-or-nothing — never some slots from cloud, others left
// local.
//
// Push: analyzePush → pushItems. Symmetric: safe (local newer or
// brand-new file) vs conflicting (cloud newer). Caller decides
// whether to include conflicts based on user confirmation.
//
// Where the saves are, on both sides:
//
//   local  <persistentDataPath>/<profile dir>/<filename>
//
//          On Android persistentDataPath IS the game's external files
//          directory (Games.externalDir) -- the launcher shares the package,
//          and so the directory, with the game. See SaveDir. Silksong reads
//          <persistentDataPath>/default (its DesktopPlatform falls back to
//          "default" when no online subsystem supplies a user id, which the
//          Android build never does); Cult of the Lamb <persistentDataPath>/saves.
//
//   cloud  whatever the store calls it -- Steam by the desktop path
//          (%WinAppDataLocalLow%Team Cherry/Hollow Knight Silksong/<accountId>/
//          userN.dat, %GameInstall%saves/slot_0.mp), GOG as saves/userN.dat.
//          The store maps between that and the file's name; this side only
//          ever sees basenames and the store's own paths, and reuses an
//          existing entry's path when uploading over it.
//
// Conflict model: per-direction last-write-wins by timestamp with a
// single "X is newer for N file(s) — overwrite?" prompt before any
// clobbering. Both directions are all-or-nothing once the analysis
// runs — the user either authorises the clobber and we apply the
// FULL set (safe + conflicts) or the operation aborts entirely.
//
// Deletions are only ever carried across when both sides are known to have
// agreed on the file before -- see [SyncState]. A cloud file this device has
// never had is somebody else's new save, not an orphan. The one exception is
// what the profile says the game rotates out itself ("prune": Silksong's
// userN.dat.bakM backups), which goes from the cloud whenever the device no
// longer has it.

package dev.unitynative.launcher

import android.content.Context
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.channelFlow
import kotlinx.coroutines.flow.flowOn
import kotlinx.coroutines.joinAll
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Semaphore
import kotlinx.coroutines.sync.withPermit
import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.util.concurrent.ConcurrentLinkedQueue
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicLong

object CloudSync {

    // Cloud transfers are latency-bound: every file is its own
    // begin/commit RPC pair plus a CDN round-trip, and Steam has no
    // multi-file transfer API. Running several at once is the only way
    // to cut the wall-clock cost. Bounded to stay well under Steam's
    // per-file TooManyPending lease and any global pending cap — 4
    // captures most of the win at low risk. Tune here if needed.
    private const val MAX_PARALLEL_TRANSFERS = 4

    /** In the game's internal storage. See [SyncState]. */
    private const val STATE_FILE = "cloud-sync-state.txt"

    private const val LOG_TAG = "UnityNative.Cloud"

    /** Phases emitted by [pullItems] and [pushItems]. */
    sealed class Event {
        data class EnumeratingFiles(val message: String) : Event()
        data class FilesListed(val files: List<CloudFile>) : Event()
        data class FileStarted(val filename: String, val index: Int, val total: Int) : Event()
        data class FileDone(val filename: String, val bytesWritten: Long) : Event()
        data class FileFailed(val filename: String, val error: String) : Event()
        data class Complete(val ok: Int, val failed: Int, val totalBytes: Long) : Event()
    }

    /** Where the engine's lines go: the launcher's log, or a test's list. */
    internal interface Log {
        fun info(message: String)
        fun error(message: String, t: Throwable)
    }

    private val launcherLog = object : Log {
        override fun info(message: String) = LauncherLog.log(message)
        override fun error(message: String, t: Throwable) {
            LauncherLog.log(message)
            android.util.Log.e(LOG_TAG, message, t)
        }
    }

    /**
     * A single local-target save to download from the cloud, plus the
     * matching cloud metadata so the caller can show progress info or
     * decide which subset to apply.
     */
    data class PullItem(
        val cloudFile: CloudFile,
        val localFile: File,
        val cloudTimestampUnix: Long,
        val localMtimeUnix: Long,
    )

    /**
     * Result of [analyzePull]. Symmetric to [PushAnalysis]:
     *   - [toDownload]: cloud files that are strictly newer than the
     *     local copy (or that have no local counterpart yet). Safe to
     *     fetch without prompting.
     *   - [conflicts]: cloud files where LOCAL is newer than the cloud
     *     copy. A safe auto-pull skips these (so we don't clobber a
     *     fresh local save with an older cloud version); manual / UI
     *     callers can present them as overrides if they want.
     *   - [skipped]: cloud files whose timestamp matches local
     *     exactly, or that were deleted on this device since they last
     *     agreed. No-op — would only burn bandwidth or undo a deletion.
     */
    data class PullAnalysis(
        val toDownload: List<PullItem>,
        val conflicts: List<PullItem>,
        val skipped: List<String>,
    ) {
        val hasConflicts: Boolean get() = conflicts.isNotEmpty()
    }

    /**
     * A single local save that's a candidate for upload, paired with
     * the cloud destination path we'll write to. [cloudTimestampUnix]
     * is -1 if the cloud has no counterpart yet (i.e. a new file).
     */
    data class PushItem(
        val localFile: File,
        val cloudPath: String,
        val localMtimeUnix: Long,
        val cloudTimestampUnix: Long,
    )

    /**
     * Result of [analyzePush]:
     *   - [toUpload]: files where local mtime ≥ cloud (or cloud doesn't
     *     have it). These are safe to push without asking.
     *   - [conflicts]: files where cloud is NEWER than local. Pushing
     *     these would clobber a remote write the user hasn't seen. UI
     *     should prompt before including them.
     *   - [skipped]: local files where cloud already has the exact same
     *     timestamp (down to the second), or that another device has
     *     deleted from the cloud since the two last agreed. Not uploaded.
     */
    data class PushAnalysis(
        val toUpload: List<PushItem>,
        val conflicts: List<PushItem>,
        val skipped: List<String>,
        /**
         * Cloud entries to delete, AFTER any uploads succeed: the ones this
         * device had in sync and has deleted since (a save slot deleted in
         * the game here), and the ones the game rotates out itself and this
         * device no longer has (Silksong keeps creating userN.dat.bakM with
         * higher M and prunes the old ones; left in the cloud, every pull
         * would bring them back and the game would delete them again).
         *
         * Only those. A cloud file this device never agreed on is a save
         * made somewhere else -- a new slot on the PC, say -- and a push
         * from here must not take it with it. Pulling is how it arrives.
         * And nothing is ever deleted when no local files were visible at
         * all (external storage unavailable, save dir missing…), so a
         * transient read failure can never wipe the cloud save set. A
         * push runs even when this is the only non-empty bucket, so a
         * delete-only push still happens.
         */
        val toDelete: List<CloudFile>,
    ) {
        val hasConflicts: Boolean get() = conflicts.isNotEmpty()
        val all: List<PushItem> get() = toUpload + conflicts
    }

    private fun profile(): SaveProfile = SaveProfile.require(Games.current)

    private fun stateFile(context: Context): File = File(Games.internalDir(context), STATE_FILE)

    /**
     * Mirror of [analyzePush] for the pull side. Logs in, enumerates,
     * compares each cloud file's timestamp against the matching local
     * file's mtime, and buckets them by direction:
     *
     *   cloud > local (or no local file) → toDownload
     *   local > cloud                    → conflicts
     *   timestamps equal                 → skipped
     *
     * A cloud file with no local copy is downloaded unless this device had
     * it, in sync, and has deleted it since -- which is a deleted save slot,
     * and bringing it back would undo the player's own choice.
     */
    suspend fun analyzePull(
        context: Context,
        account: CloudAccount,
    ): PullAnalysis = kotlinx.coroutines.withContext(Dispatchers.IO) {
        val profile = profile()
        val saveDir = SaveDir.of(context, profile)
        saveDir.mkdirs()

        account.open(context).use { store ->
            launcherLog.info("Pull analyze: enumerating ${store.label} files…")
            val state = SyncState.load(stateFile(context), store.account)
            val analysis = planPull(saveDir, saves(store.list(), profile, launcherLog), state, launcherLog)
            state.save(launcherLog)
            analysis
        }
    }

    /** The cloud's entries that are the game's saves, by the profile's "files". */
    internal fun saves(cloud: List<CloudFile>, profile: SaveProfile, log: Log): List<CloudFile> {
        val kept = cloud.filter { profile.matches(it.basename) }
        if (kept.size != cloud.size) log.info("Cloud: ignoring ${cloud.size - kept.size} entr(ies) that are not saves")
        return kept
    }

    internal fun planPull(saveDir: File, cloudFiles: List<CloudFile>, state: SyncState, log: Log): PullAnalysis {
        val toDownload = mutableListOf<PullItem>()
        val conflicts = mutableListOf<PullItem>()
        val skipped = mutableListOf<String>()

        for (cf in cloudFiles) {
            val basename = cf.basename
            val local = File(saveDir, basename)
            val localMtime = if (local.isFile) local.lastModified() / 1000L else -1L
            val item = PullItem(
                cloudFile = cf,
                localFile = local,
                cloudTimestampUnix = cf.timestampUnix,
                localMtimeUnix = localMtime,
            )
            when {
                localMtime < 0 && state.agreed(basename, cf.timestampUnix) -> {
                    skipped.add(basename)
                    log.info("  deleted here since the last sync: $basename (not downloaded)")
                }
                localMtime < 0 -> {
                    toDownload.add(item)
                    log.info("  to-download (new): $basename cloud=${cf.timestampUnix} size=${cf.size}")
                }
                cf.timestampUnix > localMtime -> {
                    toDownload.add(item)
                    log.info(
                        "  to-download (cloud-newer): $basename local=$localMtime cloud=${cf.timestampUnix} delta=${cf.timestampUnix - localMtime}s sizes=${local.length()}↔${cf.size}"
                    )
                }
                cf.timestampUnix == localMtime -> {
                    skipped.add(basename)
                    state.agree(basename, cf.timestampUnix)
                }
                else -> {
                    conflicts.add(item)
                    log.info(
                        "  local-newer: $basename local=$localMtime cloud=${cf.timestampUnix} delta=${localMtime - cf.timestampUnix}s"
                    )
                }
            }
        }

        log.info(
            "Pull analyze: ${toDownload.size} to download, ${conflicts.size} local-newer (skipped), " +
                "${skipped.size} unchanged"
        )
        return PullAnalysis(toDownload, conflicts, skipped)
    }

    /**
     * Downloads [items], writing each into the local save directory. Caller
     * is expected to feed this the [PullAnalysis.toDownload] list
     * (potentially augmented with [PullAnalysis.conflicts] for a "force
     * overwrite" path). Opens its own session — same rationale as
     * [pushItems].
     */
    fun pullItems(
        context: Context,
        account: CloudAccount,
        items: List<PullItem>,
    ): Flow<Event> = channelFlow {
        if (items.isEmpty()) {
            send(Event.Complete(0, 0, 0))
            return@channelFlow
        }
        account.open(context).use { store ->
            pull(store, stateFile(context), items, launcherLog) { send(it) }
        }
    }.flowOn(Dispatchers.IO)

    internal suspend fun pull(
        store: CloudStore,
        stateFile: File,
        items: List<PullItem>,
        log: Log,
        emit: suspend (Event) -> Unit,
    ) = coroutineScope {
        val gate = Semaphore(MAX_PARALLEL_TRANSFERS)
        val ok = AtomicInteger(0)
        val failed = AtomicInteger(0)
        val totalBytes = AtomicLong(0L)
        val started = AtomicInteger(0)
        val pulled = ConcurrentLinkedQueue<PullItem>()

        // Fan out downloads, at most MAX_PARALLEL_TRANSFERS in flight.
        // Each file is independent and its failure is caught per-item,
        // so one bad download never cancels its siblings.
        items.map { item ->
            launch(Dispatchers.IO) {
                gate.withPermit {
                    emit(Event.FileStarted(item.cloudFile.basename, started.incrementAndGet(), items.size))
                    try {
                        val bytes = store.download(item.cloudFile)
                        writeAtomically(item.localFile, bytes)
                        // Match the cloud timestamp on disk so a subsequent
                        // analyzePull recognises this file as in-sync rather
                        // than re-downloading on the next start.
                        item.localFile.setLastModified(item.cloudTimestampUnix * 1000L)
                        totalBytes.addAndGet(bytes.size.toLong())
                        ok.incrementAndGet()
                        pulled.add(item)
                        log.info("  ↓ ${item.localFile.name}: ${bytes.size} bytes")
                        emit(Event.FileDone(item.localFile.name, bytes.size.toLong()))
                    } catch (t: Throwable) {
                        failed.incrementAndGet()
                        val msg = t.message ?: t.javaClass.simpleName
                        log.error("  ↓ ${item.localFile.name}: FAILED — $msg", t)
                        emit(Event.FileFailed(item.localFile.name, msg))
                    }
                }
            }
        }.joinAll()

        val state = SyncState.load(stateFile, store.account)
        for (item in pulled) state.agree(item.localFile.name, item.cloudTimestampUnix)
        state.save(log)

        log.info("Cloud pull done: ${ok.get()} ok, ${failed.get()} failed, ${totalBytes.get()} bytes")
        emit(Event.Complete(ok.get(), failed.get(), totalBytes.get()))
    }

    /**
     * Logs in, enumerates the cloud, walks the local save directory and
     * partitions every save file into upload / conflict / skip buckets.
     * Returns synchronously; no Flow, since the UI normally wants the full
     * picture before deciding whether to show a confirmation dialog. Throws
     * on log-on failure or store-side errors.
     */
    suspend fun analyzePush(
        context: Context,
        account: CloudAccount,
    ): PushAnalysis = kotlinx.coroutines.withContext(Dispatchers.IO) {
        val profile = profile()
        val saveDir = SaveDir.of(context, profile)
        val locals = collectLocalSaveFiles(saveDir, profile)
        launcherLog.info("Push analyze: found ${locals.size} local save file(s) in ${saveDir.absolutePath}")

        account.open(context).use { store ->
            launcherLog.info("Push analyze: enumerating ${store.label} files…")
            val state = SyncState.load(stateFile(context), store.account)
            val cloud = saves(store.list(), profile, launcherLog)
            val analysis = planPush(locals, cloud, state, profile, store::pathFor, launcherLog)
            state.save(launcherLog)
            analysis
        }
    }

    internal fun planPush(
        locals: List<File>,
        cloudFiles: List<CloudFile>,
        state: SyncState,
        profile: SaveProfile,
        pathFor: (String) -> String,
        log: Log,
    ): PushAnalysis {
        // The store lists only the save folder, so basenames are unique 1:1.
        val cloudByBasename = cloudFiles.associateBy { it.basename }

        val toUpload = mutableListOf<PushItem>()
        val conflicts = mutableListOf<PushItem>()
        val skipped = mutableListOf<String>()

        val localBasenames = locals.map { it.name }.toSet()
        val missingHere = cloudFiles.filter { it.basename !in localBasenames }
        // CRITICAL safety: only ever delete when we actually saw local
        // files. An empty `locals` (external storage unmounted, app data
        // wiped before a sync, the save dir not yet created…) would
        // otherwise make every cloud entry look deleted here.
        val toDelete = if (locals.isEmpty()) {
            emptyList()
        } else {
            missingHere.filter { state.agreed(it.basename, it.timestampUnix) || profile.prunes(it.basename) }
        }
        val cloudOnly = missingHere.size - toDelete.size
        if (cloudOnly > 0) {
            log.info("Push analyze: $cloudOnly cloud save(s) not on this device yet; pull to get them")
        }

        for (local in locals) {
            val basename = local.name
            val mtimeSec = local.lastModified() / 1000L
            val cloud = cloudByBasename[basename]
            if (cloud == null) {
                if (state.deletedElsewhere(basename, mtimeSec)) {
                    skipped.add(basename)
                    log.info("  deleted from the cloud elsewhere and unchanged here: $basename (not uploaded)")
                    continue
                }
                // New file — push it.
                toUpload.add(
                    PushItem(
                        localFile = local,
                        cloudPath = pathFor(basename),
                        localMtimeUnix = mtimeSec,
                        cloudTimestampUnix = -1,
                    )
                )
                continue
            }
            val item = PushItem(
                localFile = local,
                cloudPath = cloud.path,
                localMtimeUnix = mtimeSec,
                cloudTimestampUnix = cloud.timestampUnix,
            )
            when {
                mtimeSec == cloud.timestampUnix -> {
                    skipped.add(basename)
                    state.agree(basename, cloud.timestampUnix)
                }
                mtimeSec > cloud.timestampUnix -> toUpload.add(item)
                else -> conflicts.add(item)
            }
        }

        log.info(
            "Push analyze: ${toUpload.size} to upload, ${conflicts.size} conflict(s), " +
                "${skipped.size} unchanged, ${toDelete.size} to delete from the cloud"
        )
        return PushAnalysis(toUpload, conflicts, skipped, toDelete)
    }

    /**
     * Performs the actual upload of [items] (which the caller built
     * from [PushAnalysis], optionally including conflicts the user
     * confirmed). Opens its own session — analyze + push are
     * independent operations; the small extra login cost is worth not
     * having to thread a signed-in store across UI boundaries.
     */
    fun pushItems(
        context: Context,
        account: CloudAccount,
        items: List<PushItem>,
        toDelete: List<CloudFile> = emptyList(),
    ): Flow<Event> = channelFlow {
        if (items.isEmpty() && toDelete.isEmpty()) {
            send(Event.Complete(0, 0, 0))
            return@channelFlow
        }
        account.open(context).use { store ->
            push(store, stateFile(context), items, toDelete, launcherLog) { send(it) }
        }
    }.flowOn(Dispatchers.IO)

    internal suspend fun push(
        store: CloudStore,
        stateFile: File,
        items: List<PushItem>,
        toDelete: List<CloudFile>,
        log: Log,
        emit: suspend (Event) -> Unit,
    ) = coroutineScope {
        val gate = Semaphore(MAX_PARALLEL_TRANSFERS)
        val ok = AtomicInteger(0)
        val failed = AtomicInteger(0)
        val totalBytes = AtomicLong(0L)
        val started = AtomicInteger(0)
        val succeeded = ConcurrentLinkedQueue<PushItem>()
        val deleted = ConcurrentLinkedQueue<String>()

        // Fan out uploads, at most MAX_PARALLEL_TRANSFERS in flight.
        // Per-file errors are caught so one failure never cancels the
        // rest; TooManyPending is a per-file lease, so distinct files
        // uploading concurrently are safe.
        items.map { item ->
            launch(Dispatchers.IO) {
                gate.withPermit {
                    emit(Event.FileStarted(item.localFile.name, started.incrementAndGet(), items.size))
                    try {
                        val content = item.localFile.readBytes()
                        store.upload(item.cloudPath, content, item.localMtimeUnix)
                        totalBytes.addAndGet(content.size.toLong())
                        ok.incrementAndGet()
                        succeeded.add(item)
                        log.info(
                            "  ↑ ${item.localFile.name}: ${content.size} bytes -> ${item.cloudPath} (ts=${item.localMtimeUnix})"
                        )
                        emit(Event.FileDone(item.localFile.name, content.size.toLong()))
                    } catch (t: Throwable) {
                        failed.incrementAndGet()
                        val msg = t.message ?: t.javaClass.simpleName
                        log.error("  ↑ ${item.localFile.name}: FAILED — $msg", t)
                        emit(Event.FileFailed(item.localFile.name, msg))
                    }
                }
            }
        }.joinAll()

        // Deletions, AFTER all uploads finish so a partial failure never
        // loses data, and non-fatal: a delete that fails is simply offered
        // again by the next push. Parallelised with the same bound.
        toDelete.map { gone ->
            launch(Dispatchers.IO) {
                gate.withPermit {
                    try {
                        store.delete(gone)
                        deleted.add(gone.basename)
                        log.info("  ✗ deleted from ${store.label}: ${gone.basename}")
                    } catch (t: Throwable) {
                        val msg = t.message ?: t.javaClass.simpleName
                        log.error("  ✗ delete failed for ${gone.basename}: $msg", t)
                    }
                }
            }
        }.joinAll()

        // Re-align local mtimes with whatever the cloud ended up storing for
        // each file. Steam dedupes uploads by SHA-1 of the raw bytes: if the
        // file we just uploaded has the same content as the existing cloud
        // copy, the upload succeeds but the cloud's timestamp is NOT updated
        // — and we'd then perpetually re-detect "local-newer" for that file
        // (the game touches mtime even when the bytes don't change — common
        // for Silksong's `shared.dat`, rewritten with identical bytes on
        // every launch). One re-enumeration after the push lets us snap
        // local mtime to the cloud's authoritative timestamp, breaking the
        // loop.
        //
        // It also proves the upload landed: Steam has accepted an upload and
        // then not stored it (a path outside the game's cloud folder), and
        // counting those as "ok" hid that from the user on every push. Only a
        // file seen there counts as agreed on.
        val state = SyncState.load(stateFile, store.account)
        if (succeeded.isNotEmpty()) {
            try {
                val after = store.list().associateBy { it.path }
                for (item in succeeded) {
                    val cur = after[item.cloudPath]
                    if (cur == null) {
                        ok.decrementAndGet()
                        failed.incrementAndGet()
                        log.info("  ↑ ${item.localFile.name}: FAILED — not on ${store.label} after upload (${item.cloudPath})")
                        continue
                    }
                    item.localFile.setLastModified(cur.timestampUnix * 1000L)
                    state.agree(item.localFile.name, cur.timestampUnix)
                }
            } catch (t: Throwable) {
                log.info("  (post-push verification skipped: ${t.message ?: t.javaClass.simpleName})")
            }
        }
        for (name in deleted) state.forget(name)
        state.save(log)

        log.info("Cloud push done: ${ok.get()} ok, ${failed.get()} failed, ${totalBytes.get()} bytes, ${deleted.size} deleted")
        emit(Event.Complete(ok.get(), failed.get(), totalBytes.get()))
    }

    /**
     * Writes a pulled save through a temporary name.
     *
     * A game reads its saves whole on start-up and treats one it cannot
     * parse as corrupt, falling back to its backups -- so a download that is
     * interrupted half-way must never be left under the real name. The
     * temporary is a dot-file: no save profile syncs those, and SaveDir
     * clears any an interruption leaves.
     */
    internal fun writeAtomically(target: File, bytes: ByteArray) {
        val dir = target.parentFile ?: throw IOException("nowhere to put ${target.name}")
        if (!dir.isDirectory && !dir.mkdirs()) throw IOException("could not create $dir")
        val tmp = File(dir, ".${target.name}.part")
        try {
            tmp.writeBytes(bytes)
            Files.move(tmp.toPath(), target.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE)
        } catch (t: Throwable) {
            tmp.delete()
            throw IOException("could not replace ${target.name}: ${t.message ?: t.javaClass.simpleName}", t)
        }
    }

    /**
     * Local save files we consider candidates for push: every plain file
     * directly inside the save directory that the profile's "files" name.
     * Silksong's is every file: it scatters its writes across `user1.dat`,
     * `user1.dat.bak1`, `user1_1.0.30000.dat`, `shared.dat`,
     * `restoreData2.dat`, …, and an extension allow-list once lost pushes of
     * `.bak*` files. Cult of the Lamb's is what its Auto-Cloud config syncs:
     * `*.json` and `*.mp`.
     *
     * Dot-files never: Android filesystems occasionally deposit `.nomedia`
     * and similar artefacts, and a pull's own temporary has no business in
     * the cloud either.
     */
    internal fun collectLocalSaveFiles(saveDir: File, profile: SaveProfile): List<File> {
        if (!saveDir.isDirectory) return emptyList()
        val children = saveDir.listFiles() ?: return emptyList()
        return children
            .filter { it.isFile && profile.syncs(it.name) }
            .sortedBy { it.name }
    }

    /**
     * The files this device and the cloud last agreed on, and when.
     *
     * A file missing on one side means nothing on its own: it is either new
     * on the other side, or deleted on this one, and only a record of what
     * both had before can tell those apart. Getting it wrong in one direction
     * resurrects a deleted save slot; in the other it deletes somebody's new
     * save from the cloud because this device had not pulled it yet. So a
     * deletion is carried across only when the vanished file was in sync
     * here, at the timestamp the other side still has.
     *
     * Kept per game and per account (CloudStore.account), in the launcher's
     * own storage: a different account's cloud is a different set of saves,
     * and the record is only about this device. The file is
     * `account=<account>`, then `<file>=<cloud timestamp>` per line.
     */
    internal class SyncState private constructor(
        private val file: File,
        private val account: String,
        private val agreed: MutableMap<String, Long>,
    ) {
        fun agreed(name: String, cloudTimestamp: Long): Boolean = synchronized(agreed) { agreed[name] == cloudTimestamp }

        /** In sync once, since deleted from the cloud, and not changed here since. */
        fun deletedElsewhere(name: String, localMtime: Long): Boolean =
            synchronized(agreed) { agreed[name]?.let { localMtime <= it } == true }

        fun agree(name: String, cloudTimestamp: Long) {
            synchronized(agreed) { agreed[name] = cloudTimestamp }
        }

        fun forget(name: String) {
            synchronized(agreed) { agreed.remove(name) }
        }

        fun save(log: Log) {
            val text = buildString {
                append("account=").append(account).append('\n')
                synchronized(agreed) {
                    for ((name, stamp) in agreed.toSortedMap()) append(name).append('=').append(stamp).append('\n')
                }
            }
            try {
                file.parentFile?.mkdirs()
                val tmp = File(file.parentFile, "${file.name}.part")
                tmp.writeText(text)
                Files.move(tmp.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE)
            } catch (t: Throwable) {
                log.error("could not record the cloud sync state: ${t.message ?: t.javaClass.simpleName}", t)
            }
        }

        companion object {
            fun load(file: File, account: String): SyncState {
                val agreed = mutableMapOf<String, Long>()
                val lines = runCatching { file.readLines() }.getOrDefault(emptyList())
                if (lines.firstOrNull() == "account=$account") {
                    for (line in lines.drop(1)) {
                        val at = line.lastIndexOf('=')
                        if (at <= 0) continue
                        line.substring(at + 1).toLongOrNull()?.let { agreed[line.substring(0, at)] = it }
                    }
                }
                return SyncState(file, account, agreed)
            }
        }
    }
}
