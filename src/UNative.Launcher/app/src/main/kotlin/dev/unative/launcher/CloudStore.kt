// CloudStore — one place saves can sync with, and which one that is.
//
// CloudSync decides WHAT to move -- which side is newer, what to prompt
// about, which orphans to prune -- and that does not depend on where the
// saves go. Where they go is this: a list of the cloud's save files, and
// download, upload and delete for one of them. Steam Cloud and GOG's cloud
// storage each implement it (SteamCloudStore here, GogCloudStore), and only
// they know their own paths, protocols and sign-ins.
//
// One account at a time. Cloud saves have to go to one place or the question
// "which copy is newest" has two answers, so signing in to Steam signs out of
// GOG and the other way round -- wherever the sign-in happens, setup included.
// See CloudAccount.

package dev.unative.launcher

import android.content.Context
import java.io.Closeable
import java.io.IOException

/** A save file in the cloud. [path] is the store's own name for it; [basename] is the file's name on the device. */
data class CloudFile(val path: String, val basename: String, val size: Long, val timestampUnix: Long)

interface CloudStore : Closeable {
    /** For the log: "Steam Cloud", "GOG cloud". */
    val label: String

    /**
     * Who the cloud belongs to, as CloudSync records it beside what this
     * device and that cloud last agreed on: "steam:<account>", "gog:<user>".
     * A different account's cloud is a different set of saves.
     */
    val account: String

    /** Where the game's saves are and which files sync: from game.json, or from the store. */
    val profile: SaveProfile

    /**
     * The save files directly in the game's save folder, and nothing below
     * it: the desktop game keeps backups in subfolders that the Android game
     * neither reads nor writes.
     */
    fun list(): List<CloudFile>

    /** Where a file that is not in the cloud yet goes. */
    fun pathFor(basename: String): String

    fun download(file: CloudFile): ByteArray

    fun upload(path: String, content: ByteArray, mtimeUnix: Long)

    fun delete(file: CloudFile)
}

/** The account cloud saves sync with. */
sealed class CloudAccount {
    /** What the sign-in button calls it: "Steam", "GOG". */
    abstract val label: String

    /** Signs in to the store. Network: not on the main thread. */
    abstract suspend fun open(context: Context): CloudStore

    /** Whether [game]'s saves can sync with this kind of account at all. See [SaveProfile]. */
    abstract fun syncs(game: Game): Boolean

    data class Steam(val credentials: TokenStore.Credentials) : CloudAccount() {
        override val label get() = "Steam"
        override suspend fun open(context: Context): CloudStore {
            val game = Games.current
            val profile = SaveProfile.of(game)
            return if (SaveProfile.isAuto(game)) {
                // A native game's saves are where its program keeps them on the OS of its depot.
                val nativeOs = if (Recomp.isNative(game)) game.steamOrThrow.os else null
                SteamCloudStore(credentials, game.steamOrThrow.appId, explicit = null, hints = profile, nativeOs = nativeOs)
            } else {
                SteamCloudStore(credentials, game.steamOrThrow.appId, explicit = profile, hints = null)
            }
        }

        /**
         * With a "cloud" section, as it says; without one, Steam's own
         * Auto-Cloud rules decide when the store is opened (SteamAutoCloud).
         */
        override fun syncs(game: Game) =
            game.steam != null && (SaveProfile.isAuto(game) || SaveProfile.of(game)?.steam != null)
    }

    object Gog : CloudAccount() {
        override val label get() = "GOG"
        override suspend fun open(context: Context): CloudStore {
            val game = Games.current
            val profile = SaveProfile.require(game)
            val layout = profile.gog ?: throw IOException("${game.name} has no GOG cloud saves")
            return GogCloudStore.open(context, profile, layout)
        }
        override fun syncs(game: Game) =
            game.gog != null && SaveProfile.of(game)?.let { it.gog != null && it.dir.isNotEmpty() } == true
    }

    companion object {
        /**
         * The signed-in account, if there is one.
         *
         * Steam first only for installs from before one-account-at-a-time,
         * which could be signed in to both; any sign-in since leaves one.
         */
        fun current(context: Context): CloudAccount? =
            TokenStore(context).read()?.let(::Steam) ?: if (GogAuth.isSignedIn(context)) Gog else null

        /** Keeps a new Steam sign-in, and drops GOG's. */
        fun signedInToSteam(context: Context, credentials: TokenStore.Credentials) {
            TokenStore(context).write(credentials)
            SteamConnection.reset()
            if (GogAuth.isSignedIn(context)) GogAuth.signOut(context)
            LauncherLog.log("Signed in to Steam")
        }

        /** After a GOG sign-in (GogAuth keeps it): drops Steam's. */
        fun signedInToGog(context: Context) {
            val steam = TokenStore(context)
            if (steam.read() != null) {
                steam.clear()
                SteamConnection.reset()
                DlcOwnership.forget(context)
                LauncherLog.log("Signed out of Steam: signed in to GOG instead")
            }
        }

        fun signOut(context: Context, account: CloudAccount) {
            when (account) {
                is Steam -> {
                    TokenStore(context).clear()
                    SteamConnection.reset()
                    // DLC is the signed-in account's: nobody signed in owns none.
                    DlcOwnership.forget(context)
                }
                Gog -> GogAuth.signOut(context)
            }
            LauncherLog.log("Signed out of ${account.label}")
        }

        /**
         * Whether [t] -- or what it wraps -- says the sign-in itself is gone,
         * rather than that something failed while using it: the cue to sign
         * out and ask for a new one instead of failing the same way forever.
         */
        fun isSignInLost(t: Throwable): Boolean =
            generateSequence(t) { it.cause }.take(8).any { it is GogAuth.SignInNeeded || it is SteamSession.SignInExpired }
    }
}

/**
 * Steam Cloud, through the shared Steam session (SteamConnection), borrowed
 * for the length of one operation -- the lifetime CloudSync always gave it.
 *
 * Steam names a save by its desktop path, e.g.
 *   %WinAppDataLocalLow%Team Cherry/Hollow Knight Silksong/<accountId>/user1.dat
 *   %GameInstall%saves/slot_0.mp
 * where the device has only the file's name, so the save folder's prefix is
 * worked out here ([SteamCloudLayout]) and the rest of the app sees basenames.
 */
class SteamCloudStore(
    private val credentials: TokenStore.Credentials,
    private val appId: Int,
    /** The game's "cloud" section with its Steam layout, or null to read Steam's Auto-Cloud rules. */
    explicit: SaveProfile?,
    /** With [explicit] null: the "cloud" section's hints, if it has one. */
    private val hints: SaveProfile? = null,
    /** For a game whose program runs natively: the desktop OS it was built for. See [SteamAutoCloud.profile]. */
    private val nativeOs: String? = null,
) : CloudStore {

    private val lease = SteamConnection.acquire(credentials)
    private val session get() = lease.session
    private val cloud: SteamCloudClient
    override val profile: SaveProfile
    private val layout: SaveProfile.Steam

    init {
        try {
            cloud = SteamCloudClient(session)
            profile = explicit ?: autoProfile()
            layout = profile.steam ?: throw IOException("no Steam Cloud saves")
        } catch (t: Throwable) {
            lease.close()
            throw t
        }
    }

    private fun autoProfile(): SaveProfile {
        val (rules, overrides) = SteamAutoCloud.rules(session.steamClient, appId)
        LauncherLog.log(
            "Cloud: Steam Auto-Cloud for $appId: " +
                rules.joinToString().ifEmpty { "no rules" } +
                if (overrides.isEmpty()) "" else "; overrides ${overrides.joinToString()}",
        )
        val profile = SteamAutoCloud.profile(rules, overrides, hints, nativeOs).getOrThrow()
        val base = if (nativeOs != null) "the game's folder" else "persistentDataPath"
        LauncherLog.log("Cloud: saves in $base/${profile.dir}, files ${profile.files}, cloud ${profile.steam?.root}")
        return profile
    }

    override val label get() = "Steam Cloud"

    override val account get() = "steam:${credentials.accountName}"

    /** Derived from the first listing, and kept for uploads of new files. */
    private var prefix: String? = null

    override fun list(): List<CloudFile> {
        val all = cloud.enumerateFiles(appId)
        // Where the game's files are, folder by folder: what a cloud profile
        // for a new game is written from (games/README.md), and the first
        // thing to look at when one does not match. The dates say which of
        // several spellings of one folder the desktops still write.
        val day = java.text.SimpleDateFormat("yyyy-MM-dd", java.util.Locale.ROOT)
            .apply { timeZone = java.util.TimeZone.getTimeZone("UTC") }
        all.groupBy { it.filename.substringBeforeLast('/', "") }.forEach { (folder, files) ->
            LauncherLog.log(
                "Cloud: Steam holds ${files.size} file(s) in \"$folder\": " +
                    files.take(6).joinToString { "${it.filename.substringAfterLast('/')} (${day.format(it.timestampUnix * 1000L)})" } +
                    if (files.size > 6) ", ..." else "",
            )
        }
        val p = SteamCloudLayout.prefix(all.map { it.filename }, layout, accountId())
        prefix = p
        val root = all.filter { SteamCloudLayout.isInFolder(it.filename, p, layout) }
        if (root.size != all.size) {
            LauncherLog.log(
                "Cloud: ignoring ${all.size - root.size} cloud entr(ies) outside $p " +
                    "(Restore_Points etc. — desktop-only backups)",
            )
        }
        return root.map { CloudFile(it.filename, SteamCloudLayout.basename(it.filename), it.size, it.timestampUnix) }
    }

    override fun pathFor(basename: String): String =
        (prefix ?: SteamCloudLayout.prefix(cloud.enumerateFiles(appId).map { it.filename }, layout, accountId())
            .also { prefix = it }) + basename

    override fun download(file: CloudFile): ByteArray = cloud.downloadFile(appId, file.path)

    override fun upload(path: String, content: ByteArray, mtimeUnix: Long) {
        cloud.uploadFile(appId = appId, cloudPath = path, rawContent = content, timestampUnix = mtimeUnix)
    }

    override fun delete(file: CloudFile) {
        cloud.deleteFile(appId, file.path)
    }

    override fun close() = lease.close()

    /** The signed-in account's 32-bit id, which `{accountId}` stands for. */
    private fun accountId(): Long {
        val id = session.steamClient.steamID?.accountID ?: 0L
        if (id == 0L) throw RuntimeException("Steam did not report an account id for this sign-in")
        LauncherLog.redact(id.toString(), "<steam account id>")
        LauncherLog.redact((SteamCloudLayout.STEAM_ID64_BASE + id).toString(), "<steam id64>")
        return id
    }
}

/**
 * Where a game's saves are in Steam Cloud, worked out from what is there.
 * Pure, for the tests; [SteamCloudStore] is the only caller.
 */
internal object SteamCloudLayout {

    /** An individual account's 64-bit SteamID is this plus its 32-bit account id. */
    const val STEAM_ID64_BASE = 76561197960265728L

    /**
     * The cloud-path prefix (everything up to and including the last '/') of
     * the save folder.
     *
     * With a known root -- Silksong's `<root><accountId>/`, the folder the
     * desktop game itself writes -- that wins whenever the cloud is empty or
     * already holds something under it. An empty cloud used to fall back to
     * the bare root with no account folder, and Steam silently dropped every
     * upload there -- a first push from Android never reached the cloud.
     * Otherwise the entry with the FEWEST path segments is sniffed: Silksong
     * on desktop scatters historical backups across `Restore_Points1/`,
     * `Restore_Points2/` etc., and the prefix wanted is the one those folders
     * live UNDER, not one of the subfolders.
     *
     * Without one -- Cult of the Lamb's Auto-Cloud, whose root token Steam
     * spells per platform -- the root is read off the entries already in the
     * save folder, anchored on the folder's name rather than on the shortest
     * path: a guess that is wrong would upload saves to a path no desktop
     * client ever looks at. The most common spelling wins if there is more
     * than one, and the fallback root is used only when there are none.
     */
    fun prefix(names: List<String>, layout: SaveProfile.Steam, accountId: Long): String {
        val folder = layout.folder.replace("{accountId}", accountId.toString())
            .replace("{steamId64}", (STEAM_ID64_BASE + accountId).toString())
        val sub = if (folder.isEmpty()) "" else "$folder/"
        if (layout.root != null) {
            val canonical = layout.root + sub
            if (names.isEmpty() || names.any { it.startsWith(canonical) }) return canonical
            val shortest = names.minBy { f -> f.count { it == '/' } }
            val lastSlash = shortest.lastIndexOf('/')
            return if (lastSlash >= 0) shortest.substring(0, lastSlash + 1) else canonical
        }
        return names
            .mapNotNull { raw ->
                val name = normalise(raw)
                val slash = name.lastIndexOf('/')
                if (slash < 0) return@mapNotNull null
                val parent = name.substring(0, slash).substringAfterLast('/').substringAfterLast('%')
                if (parent.equals(folder.substringAfterLast('/'), ignoreCase = true)) name.substring(0, slash + 1) else null
            }
            .groupingBy { it }
            .eachCount()
            .maxByOrNull { it.value }
            ?.key
            ?: (layout.fallbackRoot.orEmpty() + sub)
    }

    /**
     * Whether a cloud entry is directly in the save folder at [prefix].
     *
     * Drops things like
     *   `%WinAppDataLocalLow%/…/85122579/Restore_Points1/user2.dat.bak4`
     * which are Silksong desktop's "Steam Cloud Conflict UI" historical
     * snapshots; the Android game neither reads nor writes them, and keeping
     * them caused basename collisions with the root entries that broke
     * push/pull symmetry.
     *
     * With a known root, an entry that does not share the prefix passes too
     * when it has no folder at all -- matching it by basename is the best
     * that can be done, and it is what Silksong has always done. Without one,
     * only entries under the prefix count.
     */
    fun isInFolder(raw: String, prefix: String, layout: SaveProfile.Steam): Boolean {
        if (layout.root != null) return !raw.removePrefix(prefix).contains('/')
        val name = normalise(raw)
        if (!name.startsWith(prefix, ignoreCase = true)) return false
        val rest = name.substring(prefix.length)
        return rest.isNotEmpty() && !rest.contains('/')
    }

    /**
     * The file's name on the device: everything after the last '/'. Steam
     * sometimes prepends "user://", and legacy Windows-format entries use
     * backslashes.
     */
    fun basename(raw: String): String {
        val normalised = normalise(raw)
        val lastSlash = normalised.lastIndexOf('/')
        return if (lastSlash >= 0) normalised.substring(lastSlash + 1) else normalised
    }

    private fun normalise(raw: String): String = raw.removePrefix("user://").replace('\\', '/')
}
