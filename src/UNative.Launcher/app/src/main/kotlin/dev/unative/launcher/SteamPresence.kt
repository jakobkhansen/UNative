// SteamPresence -- "Playing <game>" on the account's Steam profile while a
// game runs, as the Steam client shows it on a PC, with the hours counted.
//
// GameLauncher starts SteamPresenceService as it starts a Steam game (signed
// in to Steam, with SettingsStore.steamPresence on). The service runs in the
// :launcher process under a notification -- the game is in another process,
// and the launcher's would otherwise be frozen in the background -- and holds
// the shared Steam session (SteamConnection) for as long as the game runs. On
// it, the account goes online (SteamFriends) and reports the game
// (SteamApps.notifyGamesPlayed, the message the Steam client sends).
//
// The game's process says whether the game runs: GameActivity and
// NativeGameActivity record "<pid> <game id>" (GameProcess), and the activity
// manager says whether that process is alive and on screen. [PresenceWatch]
// turns what it says into show, hide or stop:
//   * shown while the game is on screen;
//   * hidden once it has been off screen for HIDE_AFTER_MS -- a native game
//     outlives its activity, and a game sent to the background is not being
//     played -- and shown again if it comes back;
//   * stopped when the process ends, when it has been off screen for
//     STOP_AFTER_MS, or when no game has come up within START_GRACE_MS.
// When it stops, the game is cleared and the session returned; the cloud
// upload and the achievement sync that follow a game use it before it closes.
//
// While another session of the account is playing (the PC), nothing is
// reported: Steam would end that session's game for ours.

package dev.unative.launcher

import android.app.ActivityManager
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.Service
import android.content.Context
import android.content.Intent
import android.os.IBinder
import android.os.SystemClock
import `in`.dragonbra.javasteam.enums.EOSType
import `in`.dragonbra.javasteam.enums.EPersonaState
import `in`.dragonbra.javasteam.steam.handlers.steamapps.GamePlayedInfo
import `in`.dragonbra.javasteam.steam.handlers.steamapps.SteamApps
import `in`.dragonbra.javasteam.steam.handlers.steamfriends.SteamFriends
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.cancelAndJoin
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/** What to do about the Steam status, from what the game's process is doing. Pure, for the tests. */
internal class PresenceWatch(private val startedAt: Long) {

    enum class Seen { ABSENT, HIDDEN, VISIBLE }
    enum class Want { SHOW, HIDE, STOP }

    private var alive = false
    private var lastVisible = -1L

    fun next(now: Long, seen: Seen): Want = when (seen) {
        Seen.VISIBLE -> {
            alive = true
            lastVisible = now
            Want.SHOW
        }
        Seen.ABSENT -> when {
            alive -> Want.STOP
            now - startedAt >= START_GRACE_MS -> Want.STOP
            else -> Want.HIDE
        }
        Seen.HIDDEN -> {
            alive = true
            val hiddenFor = now - lastVisible
            when {
                lastVisible < 0 -> if (now - startedAt >= START_GRACE_MS) Want.STOP else Want.HIDE
                hiddenFor >= STOP_AFTER_MS -> Want.STOP
                hiddenFor >= HIDE_AFTER_MS -> Want.HIDE
                else -> Want.SHOW
            }
        }
    }

    companion object {
        /** Between Play and the game's activity: a first start can take a while. */
        const val START_GRACE_MS = 90_000L
        /** Off screen this long is not playing; less is a glance at the shade or the recents. */
        const val HIDE_AFTER_MS = 15_000L
        const val STOP_AFTER_MS = 5 * 60_000L
    }
}

class SteamPresenceService : Service() {

    companion object {
        private const val CHANNEL = "steam-presence"
        /** BuildService has 1001 and 1002. */
        private const val NOTIFY_ID = 1101
        private const val EXTRA_GAME_ID = "dev.unative.launcher.extra.PRESENCE_GAME_ID"
        private const val POLL_MS = 5_000L
        /** After a sign-in that failed: offline is the usual reason, and a minute is soon enough. */
        private const val RETRY_MS = 60_000L
        /** How long to wait for Steam to say whether another session is playing. */
        private const val PLAYING_STATE_MS = 3_000L

        /** Shows [game] on the account's Steam profile while it runs; see the header. Never throws. */
        fun start(context: Context, game: Game) {
            try {
                if (game.steam == null || !SettingsStore(context).steamPresence) return
                if (TokenStore(context).read() == null) return
                context.startForegroundService(
                    Intent(context, SteamPresenceService::class.java).putExtra(EXTRA_GAME_ID, game.id),
                )
            } catch (t: Throwable) {
                LauncherLog.log("Steam status: could not start", t)
            }
        }
    }

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private var job: Job? = null

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val game = intent?.getStringExtra(EXTRA_GAME_ID)?.let(Games::get)
        if (game == null) {
            if (job?.isActive != true) stopSelf(startId)
            return START_NOT_STICKY
        }
        startForeground(NOTIFY_ID, notification(game))
        // One game at a time: the one before is cleared first.
        val previous = job
        job = scope.launch {
            previous?.cancelAndJoin()
            try {
                watch(game)
            } catch (t: Throwable) {
                if (t !is kotlinx.coroutines.CancellationException) LauncherLog.log("Steam status: ${t.message ?: t}")
            } finally {
                // Only the latest start's id ends the service.
                stopSelf(startId)
            }
        }
        return START_NOT_STICKY
    }

    override fun onDestroy() {
        scope.cancel()
        super.onDestroy()
    }

    private suspend fun watch(game: Game) {
        val appId = game.steamOrThrow.appId
        val credentials = TokenStore(this).read() ?: return
        val watch = PresenceWatch(SystemClock.elapsedRealtime())
        var lease: SteamConnection.Lease? = null
        var shown = false
        var retryAt = 0L
        var blockedLogged = false
        LauncherLog.log("Steam status: watching ${game.id}")
        try {
            while (true) {
                val now = SystemClock.elapsedRealtime()
                val want = watch.next(now, seen(game))
                if (want == PresenceWatch.Want.STOP) break

                // A session Steam has dropped is replaced, and the game reported again.
                val held = lease
                if (held != null && !held.session.isLoggedOn) {
                    LauncherLog.log("Steam status: the session was lost; signing in again")
                    held.close()
                    lease = null
                    shown = false
                }

                if (want == PresenceWatch.Want.SHOW && !shown && now >= retryAt) {
                    val l = lease ?: try {
                        SteamConnection.acquire(credentials)
                    } catch (e: SteamSession.SignInExpired) {
                        LauncherLog.log("Steam status: ${e.message}")
                        return
                    } catch (t: Throwable) {
                        LauncherLog.log("Steam status: could not reach Steam (${t.message ?: t}); trying again in ${RETRY_MS / 1000}s")
                        retryAt = now + RETRY_MS
                        null
                    }
                    lease = l
                    if (l != null) {
                        val elsewhere = l.session.playingElsewhere(PLAYING_STATE_MS)
                        if (elsewhere != null) {
                            if (!blockedLogged) LauncherLog.log("Steam status: the account is playing $elsewhere elsewhere; not reporting ${game.id}")
                            blockedLogged = true
                        } else {
                            report(l.session, appId)
                            shown = true
                            blockedLogged = false
                            LauncherLog.log("Steam status: playing ${game.id}")
                        }
                    }
                } else if (want == PresenceWatch.Want.HIDE && shown) {
                    lease?.let { clear(it.session) }
                    shown = false
                    LauncherLog.log("Steam status: ${game.id} is in the background; cleared")
                }
                delay(POLL_MS)
            }
        } finally {
            withContext(NonCancellable) {
                lease?.let { l ->
                    if (shown) runCatching { clear(l.session) }
                    l.close()
                }
            }
            LauncherLog.log("Steam status: stopped watching ${game.id}")
        }
    }

    /** What the game's process is doing: GameProcess's record, against the activity manager. */
    private fun seen(game: Game): PresenceWatch.Seen {
        val am = getSystemService(ActivityManager::class.java) ?: return PresenceWatch.Seen.ABSENT
        val process = am.runningAppProcesses.orEmpty().firstOrNull { it.processName == packageName }
            ?: return PresenceWatch.Seen.ABSENT
        val record = runCatching { GameProcess.parse(GameProcess.recordFile(this).readText()) }.getOrNull()
        if (record == null || record.pid != process.pid || record.gameId != game.id) return PresenceWatch.Seen.ABSENT
        return if (process.importance <= ActivityManager.RunningAppProcessInfo.IMPORTANCE_VISIBLE) {
            PresenceWatch.Seen.VISIBLE
        } else {
            PresenceWatch.Seen.HIDDEN
        }
    }

    private fun report(session: SteamSession, appId: Int) {
        val client = session.steamClient
        // Friends see a game only on an account that is online.
        client.getHandler(SteamFriends::class.java)?.setPersonaState(EPersonaState.Online)
        val owner = client.steamID?.accountID?.toInt() ?: 0
        val game = GamePlayedInfo(gameId = appId.toLong(), processId = 0, ownerId = owner, gameBuildId = 0)
        apps(session).notifyGamesPlayed(listOf(game), EOSType.AndroidUnknown)
    }

    private fun clear(session: SteamSession) {
        apps(session).notifyGamesPlayed(emptyList(), EOSType.AndroidUnknown)
    }

    private fun apps(session: SteamSession): SteamApps =
        session.steamClient.getHandler(SteamApps::class.java) ?: throw IllegalStateException("SteamApps handler missing")

    private fun notification(game: Game): Notification {
        val nm = getSystemService(NotificationManager::class.java)
        if (nm != null && nm.getNotificationChannel(CHANNEL) == null) {
            nm.createNotificationChannel(
                NotificationChannel(CHANNEL, getString(R.string.presence_channel), NotificationManager.IMPORTANCE_MIN).apply {
                    description = getString(R.string.presence_channel_description)
                    setSound(null, null)
                    enableVibration(false)
                    setShowBadge(false)
                },
            )
        }
        return Notification.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_stat_playing)
            .setContentTitle(getString(R.string.presence_title, game.name))
            .setContentText(getString(R.string.presence_text))
            .setOngoing(true)
            .build()
    }
}
