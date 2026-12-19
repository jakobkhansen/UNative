// DlcOwnership — which of a game's DLC the signed-in Steam account owns.
//
// For games whose DLC has no depot of its own (game.json "stores.steam.dlc":
// true): the content is already in the game's depot, and the game unlocks each
// pack by asking the Steam API whether the account owns it. Here that API is
// this project's own Steam stub, which has no Steam to ask. So the launcher
// asks Steam while signed in and leaves the answer in the game's internal
// storage, $UNITYNATIVE_GAME_FILES/owned-dlc.txt, where the stub reads it.
//
// Only Steam can put a DLC on that list: it is the account's own licences
// matched against the app's DLC list, in a file nothing but this app can
// write -- internal storage on purpose, since anything under the external
// files directory can be edited by the user. It names the account it was
// checked for, is dropped before a launch under any other account, and is
// deleted on sign-out, so a device that is not signed in has no DLC.
//
// It is kept between launches, so DLC stays unlocked offline, and checked
// again before every launch that can reach Steam, so that a purchase or a
// refund takes effect on the next one.
//
// The log says how each check went -- done, cached, failed, or skipped when
// signed out -- and never what the account owns.

package dev.unitynative.launcher

import android.content.Context
import `in`.dragonbra.javasteam.enums.ELicenseFlags
import `in`.dragonbra.javasteam.steam.handlers.steamapps.License
import `in`.dragonbra.javasteam.steam.handlers.steamapps.PICSRequest
import `in`.dragonbra.javasteam.steam.handlers.steamapps.SteamApps
import `in`.dragonbra.javasteam.steam.steamclient.SteamClient
import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.util.EnumSet
import java.util.concurrent.TimeUnit

object DlcOwnership {

    /** Read by the Steam stub: keep the name and the format in step with it. */
    private const val FILE_NAME = "owned-dlc.txt"
    private const val ACCOUNT = "account="

    /** Short, because the player is waiting on it between Play and the game. */
    private const val LOGON_TIMEOUT_SECONDS = 10L

    /** A backstop only: each request also times out on its own once Steam goes quiet. */
    private const val PICS_TIMEOUT_SECONDS = 30L

    /**
     * Licences that do not, or do not yet, make the account the owner.
     *
     * Borrowed is Steam Families. Whether a family member's DLC can be used
     * depends on whose copy of the game is being played, which only the Steam
     * client knows, so those are left out rather than guessed at.
     */
    private val NOT_OWNED: EnumSet<ELicenseFlags> = EnumSet.of(
        ELicenseFlags.Pending,
        ELicenseFlags.Expired,
        ELicenseFlags.CancelledByUser,
        ELicenseFlags.CancelledByAdmin,
        ELicenseFlags.CancelledByFriendlyFraudLock,
        ELicenseFlags.NotActivated,
        ELicenseFlags.PendingRefund,
        ELicenseFlags.Borrowed,
    )

    /** Whether [game]'s DLC is unlocked by ownership: game.json "stores.steam.dlc". */
    fun isUsedBy(game: Game): Boolean =
        game.steam != null && game.raw.optJSONObject("stores")?.optJSONObject("steam")?.optBoolean("dlc", false) == true

    private fun file(context: Context, game: Game) = File(Games.internalDir(context, game), FILE_NAME)

    /**
     * Asks Steam which of [game]'s DLC the account owns and records the
     * answer. Network: not on the main thread.
     *
     * Never throws. When Steam cannot be asked, offline being the usual
     * reason, whatever was last recorded for this account stands.
     */
    fun refresh(context: Context, game: Game, credentials: TokenStore.Credentials) {
        if (!isUsedBy(game)) return
        val file = file(context, game)
        try {
            val appId = game.steamOrThrow.appId
            val owned = SteamSession().use { session ->
                session.logOn(credentials, timeoutSeconds = LOGON_TIMEOUT_SECONDS)
                val licenses = session.licensesOrNull(LOGON_TIMEOUT_SECONDS)
                    ?: throw IOException("no licence list from Steam")
                appsOwned(session.steamClient, licenses).intersect(dlcOf(session.steamClient, appId))
            }
            write(file, credentials.accountName, owned)
            LauncherLog.log("DLC licence check: done")
        } catch (t: Throwable) {
            val reason = t.message ?: t.javaClass.simpleName
            if (accountOf(file) == credentials.accountName) {
                LauncherLog.log("DLC licence check: using the cached result ($reason)")
            } else {
                LauncherLog.log("DLC licence check: failed ($reason); DLC stays locked")
            }
        }
    }

    /**
     * Before every launch: the list only stands for the Steam account signed
     * in now ([credentials], null when there is none). Signed out, or signed
     * in as someone else, the game gets no DLC. Never throws, no network.
     */
    fun prepare(context: Context, game: Game, credentials: TokenStore.Credentials?) {
        if (!isUsedBy(game)) return
        try {
            val file = file(context, game)
            if (credentials == null) {
                LauncherLog.log("DLC licence check: skipped, not signed in to Steam")
                delete(file)
            } else if (file.exists() && accountOf(file) != credentials.accountName) {
                // Only after a failed check for this account, which refresh has logged.
                delete(file)
            }
        } catch (t: Throwable) {
            LauncherLog.log("DLC licence check: could not prepare", t)
        }
    }

    /** On sign-out: every game's list. */
    fun forget(context: Context) {
        for (game in Games.all().filter(::isUsedBy)) delete(file(context, game))
    }

    private fun delete(file: File) {
        if (file.exists() && !file.delete()) LauncherLog.log("Could not delete the cached DLC licence result")
    }

    /** The app's DLC, from its PICS info. */
    internal fun dlcOf(client: SteamClient, appId: Int): Set<Int> {
        val apps = steamApps(client)
        val tokens = apps.picsGetAccessTokens(appId).toFuture().get(PICS_TIMEOUT_SECONDS, TimeUnit.SECONDS)
        val request = PICSRequest(appId, tokens.appTokens[appId] ?: 0L)
        val info = apps.picsGetProductInfo(listOf(request), emptyList<PICSRequest>())
            .toFuture().get(PICS_TIMEOUT_SECONDS, TimeUnit.SECONDS)
        if (!info.complete) throw IOException("incomplete app info from Steam")
        val app = info.results.firstNotNullOfOrNull { it.apps[appId] }
            ?: throw IOException("no app info for $appId from Steam")
        val dlc = parseIds(app.keyValues["extended"]["listofdlc"].value)
        // A malformed answer rather than "no DLC": the game has DLC, and
        // recording none would lock it until the next check.
        if (dlc.isEmpty()) throw IOException("no DLC list in the app info for $appId")
        return dlc
    }

    /** Every app that the account's own, current licences grant. */
    internal fun appsOwned(client: SteamClient, licenses: List<License>): Set<Int> {
        val requests = licenses
            .filter(::isOwned)
            .distinctBy { it.packageID }
            .map { PICSRequest(it.packageID, it.accessToken) }
        if (requests.isEmpty()) return emptySet()
        val info = steamApps(client).picsGetProductInfo(emptyList<PICSRequest>(), requests)
            .toFuture().get(PICS_TIMEOUT_SECONDS, TimeUnit.SECONDS)
        if (!info.complete) throw IOException("incomplete package info from Steam")
        return info.results
            .flatMap { it.packages.values }
            .flatMapTo(HashSet()) { pkg -> pkg.keyValues["appids"].children.map { it.asInteger() } }
    }

    internal fun isOwned(license: License): Boolean = license.licenseFlags.none { it in NOT_OWNED }

    private fun steamApps(client: SteamClient): SteamApps =
        client.getHandler(SteamApps::class.java) ?: throw IllegalStateException("SteamApps handler missing")

    /** PICS writes `listofdlc` as comma-separated app ids. */
    internal fun parseIds(list: String?): Set<Int> =
        list.orEmpty().split(',').mapNotNullTo(HashSet()) { it.trim().toIntOrNull()?.takeIf { id -> id > 0 } }

    /** `account=<name>`, then one owned app id per line. The stub reads only the ids. */
    internal fun write(file: File, account: String, owned: Set<Int>) {
        // A line break would let the name end in a line the stub reads as an id.
        require(account.none { it == '\n' || it == '\r' }) { "account name spans lines" }
        file.parentFile?.mkdirs()
        val part = File(file.path + ".part")
        part.writeText(buildString {
            append(ACCOUNT).append(account).append('\n')
            for (id in owned.sorted()) append(id).append('\n')
        })
        Files.move(part.toPath(), file.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING)
    }

    internal fun accountOf(file: File): String? = try {
        file.useLines { lines -> lines.firstOrNull { it.startsWith(ACCOUNT) }?.removePrefix(ACCOUNT) }
    } catch (_: IOException) {
        null
    }
}
