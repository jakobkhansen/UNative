// AchievementSync — brings a game's achievements on the device and on Steam
// into step. See Achievements for the files.
//
// One sync, for one game: sign in, read the account's stats (which carry the
// schema), send whatever this device has unlocked that Steam has not, read
// them again so steam.json is what Steam now holds, then fetch any icons and
// the global percentages that are missing or old. One at a time per process.
//
// When it runs:
//   * the achievements list opening (always), and the game's page opening when
//     what is on disk is more than a few minutes old;
//   * coming back from the game (the unlocks of the session just played);
//   * AchievementSyncJob, whenever unlocks wait and the device has a network:
//     a sync that could not reach Steam schedules it, as does the home screen
//     finding anything waiting.
//
// Sessions sign in with a login ID of their own (LOGIN_ID): Steam lets one
// session per login ID and IP hold an account, and a sync must not replace a
// download's or a cloud sync's session that runs at the same time.

package dev.unative.launcher

import android.content.Context
import `in`.dragonbra.javasteam.enums.EResult
import `in`.dragonbra.javasteam.steam.handlers.steamuserstats.SteamUserStats
import `in`.dragonbra.javasteam.steam.handlers.steamuserstats.callback.UserStatsCallback
import `in`.dragonbra.javasteam.types.SteamID
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import okhttp3.Request
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.util.concurrent.TimeUnit

object AchievementSync {

    /** "UNAC". Any value other than the default works; it only has to be this sync's own. */
    private const val LOGIN_ID = 0x554E4143

    /** A page opening refreshes what is older than this. */
    private const val FRESH_MS = 10 * 60_000L

    private const val GLOBAL_FRESH_MS = 24 * 60 * 60_000L
    private const val TIMEOUT_SECONDS = 30L

    sealed class Outcome {
        data class Synced(val sent: Int) : Outcome()
        object Fresh : Outcome()
        object NotSignedIn : Outcome()
        object NotOnSteam : Outcome()
        data class Failed(val reason: String) : Outcome()
    }

    private val lock = Mutex()
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)

    private val _updates = MutableStateFlow(0)
    /** Bumped whenever a sync has rewritten a game's files: screens reload on it. */
    val updates: StateFlow<Int> = _updates

    private val _running = MutableStateFlow<Set<String>>(emptySet())
    /** The ids of the games being synced now. */
    val running: StateFlow<Set<String>> = _running

    /** The Steam account achievements belong to, if one is signed in. */
    fun account(context: Context): TokenStore.Credentials? = TokenStore(context).read()

    /** Starts [sync] in the background. */
    fun start(context: Context, game: Game, reason: String, force: Boolean) {
        val app = context.applicationContext
        scope.launch { sync(app, game, reason, force) }
    }

    /**
     * Syncs [game]. Unless [force], does nothing when Steam's state on disk is
     * recent and nothing waits to be sent. Never throws.
     */
    suspend fun sync(context: Context, game: Game, reason: String, force: Boolean): Outcome {
        val appId = game.steam?.appId ?: return Outcome.NotOnSteam
        val credentials = account(context) ?: return Outcome.NotSignedIn
        val dir = Achievements.dir(context, game)
        return lock.withLock {
            if (!force && isFresh(dir, credentials.accountName)) return@withLock Outcome.Fresh
            _running.update { it + game.id }
            try {
                val outcome = withContext(Dispatchers.IO) { syncNow(dir, appId, credentials) }
                LauncherLog.log("achievements: ${game.id} synced ($reason): ${outcome.sent} sent")
                outcome
            } catch (t: Throwable) {
                val why = t.message ?: t.javaClass.simpleName
                LauncherLog.log("achievements: ${game.id} could not sync ($reason): $why")
                if (isWaiting(dir, credentials.accountName)) AchievementSyncJob.schedule(context)
                Outcome.Failed(why)
            } finally {
                _running.update { it - game.id }
                _updates.update { it + 1 }
            }
        }
    }

    /**
     * Every game with unlocks waiting, synced. For AchievementSyncJob: true
     * when one of them could not reach Steam, so it should run again.
     */
    suspend fun syncWaiting(context: Context): Boolean {
        val account = account(context)?.accountName ?: return false
        var failed = false
        for (game in Games.all().filter { it.steam != null }) {
            if (!isWaiting(Achievements.dir(context, game), account)) continue
            if (sync(context, game, "waiting unlocks", force = true) is Outcome.Failed) failed = true
        }
        return failed
    }

    /** Whether any game has unlocks waiting for the signed-in account. Disk only. */
    fun anyWaiting(context: Context): Boolean {
        val account = account(context)?.accountName ?: return false
        return Games.all().any { it.steam != null && isWaiting(Achievements.dir(context, it), account) }
    }

    /**
     * Whether this device has unlocks for [account] that Steam has not
     * confirmed: pending against Steam's state, or any at all when Steam's
     * state was never fetched for the account.
     */
    fun isWaiting(dir: File, account: String): Boolean {
        val local = Achievements.readLocal(dir) ?: return false
        if (local.account != null && local.account != account) return false
        val schema = Achievements.readSchema(dir)
        val steam = Achievements.steamFor(dir, account)
        if (schema == null || steam == null) return local.unlocked.isNotEmpty() || local.stats.isNotEmpty()
        return Achievements.pending(schema, steam, local).isNotEmpty() ||
            Achievements.pendingStats(schema, steam, local).isNotEmpty()
    }

    private fun isFresh(dir: File, account: String): Boolean {
        val steam = Achievements.steamFor(dir, account) ?: return false
        return System.currentTimeMillis() - steam.fetchedAt < FRESH_MS && !isWaiting(dir, account)
    }

    private fun syncNow(dir: File, appId: Int, credentials: TokenStore.Credentials): Outcome.Synced {
        val account = credentials.accountName
        val schema: Achievements.Schema
        var sent = 0
        SteamSession().use { session ->
            // Before connecting; see SteamUserStatsStore.
            val store = SteamUserStatsStore().also(session.steamClient::addHandler)
            session.logOn(credentials, loginId = LOGIN_ID)
            val client = session.steamClient
            val me = client.steamID ?: throw IOException("no Steam ID after signing in")
            val reader = client.getHandler(SteamUserStats::class.java) ?: throw IOException("no SteamUserStats handler")

            var stats = fetch(reader, appId, me)
            schema = Achievements.parseSchema(appId, stats.schemaKeyValues)
            Achievements.writeSchema(dir, schema)
            val rejected = Achievements.steamFor(dir, account)?.rejected.orEmpty()
            var steam = stateOf(schema, account, stats, rejected)

            val local = Achievements.readLocal(dir)
            val unlocks = Achievements.pending(schema, steam, local)
            val values = Achievements.pendingStats(schema, steam, local)
            if (unlocks.isNotEmpty() || values.isNotEmpty()) {
                val live = stats.stats.associate { it.statId to it.statValue }
                val toStore = Achievements.storeValues(schema, live, unlocks.keys, values)
                val reply = store.store(appId, me, stats.crcStats, toStore).toFuture().get(TIMEOUT_SECONDS, TimeUnit.SECONDS)
                if (reply.result != EResult.OK) throw IOException("Steam did not store the stats: ${reply.result}")
                if (reply.failedValidation.isNotEmpty()) {
                    LauncherLog.log("achievements: Steam kept its own value for ${reply.failedValidation.size} stat(s)")
                }
                // A refused stat value is not offered again; a refused block is,
                // since an unlock may yet go through on a later try.
                val refused = values.filterKeys { it.id in reply.failedValidation }.mapKeys { it.key.name }
                stats = fetch(reader, appId, me)
                steam = stateOf(schema, account, stats, rejected + refused)
                sent = unlocks.keys.count { it in steam.unlocked }
            }
            Achievements.writeSteam(dir, steam)
        }
        runCatching { fetchIcons(dir, schema) }.onFailure { LauncherLog.log("achievements: icons: ${it.message}") }
        if (Achievements.globalAge(dir) > GLOBAL_FRESH_MS) {
            runCatching { fetchGlobal(dir, appId) }.onFailure { LauncherLog.log("achievements: global percentages: ${it.message}") }
        }
        return Outcome.Synced(sent)
    }

    private fun fetch(reader: SteamUserStats, appId: Int, me: SteamID): UserStatsCallback {
        val stats = reader.getUserStats(appId, me).toFuture().get(TIMEOUT_SECONDS, TimeUnit.SECONDS)
        if (stats.result != EResult.OK) throw IOException("Steam did not send the stats: ${stats.result}")
        return stats
    }

    private fun stateOf(
        schema: Achievements.Schema,
        account: String,
        stats: UserStatsCallback,
        rejected: Map<String, Double>,
    ) = Achievements.steamState(
        schema,
        account,
        values = stats.stats.associate { it.statId to it.statValue },
        unlockTimes = stats.achievementBlocks.associate { it.achievementId to it.unlockTime },
        rejected = rejected,
    )

    /** Icon file names are CDN hashes; anything else is not used as a path. */
    private val ICON_NAME = Regex("[A-Za-z0-9_.-]+")

    private fun fetchIcons(dir: File, schema: Achievements.Schema) {
        val icons = Achievements.iconDir(dir).apply { mkdirs() }
        val wanted = schema.achievements.flatMap { listOfNotNull(it.icon, it.iconGray) }
            .filter { ICON_NAME.matches(it) && !it.startsWith(".") }.toSet()
        var fetched = 0
        for (name in wanted) {
            val file = File(icons, name)
            if (file.isFile && file.length() > 0) continue
            val request = Request.Builder().url(Achievements.iconUrl(schema.appId, name)).build()
            SteamHttp.client.newCall(request).execute().use { r ->
                if (!r.isSuccessful) return@use
                val part = File(icons, "$name.part")
                r.body?.byteStream()?.use { input -> part.outputStream().use { input.copyTo(it) } } ?: return@use
                if (part.renameTo(file)) fetched++
            }
        }
        if (fetched > 0) LauncherLog.log("achievements: fetched $fetched icon(s)")
    }

    private fun fetchGlobal(dir: File, appId: Int) {
        val url = "https://api.steampowered.com/ISteamUserStats/GetGlobalAchievementPercentagesForApp/v0002/?gameid=$appId&format=json"
        SteamHttp.client.newCall(Request.Builder().url(url).build()).execute().use { r ->
            if (!r.isSuccessful) throw IOException("HTTP ${r.code}")
            val list = JSONObject(r.body?.string().orEmpty()).getJSONObject("achievementpercentages").getJSONArray("achievements")
            val percents = (0 until list.length()).mapNotNull { i ->
                val o = list.getJSONObject(i)
                val p = o.opt("percent")?.toString()?.toDoubleOrNull() ?: return@mapNotNull null
                o.getString("name") to p
            }.toMap()
            Achievements.writeGlobal(dir, percents)
        }
    }
}
