// SteamSession — JavaSteam wrapper used by the Steam features
// (sign-in, the depot download, DLC ownership and cloud-save list/push/pull).
//
// Owns a single SteamClient + CallbackManager + a pump thread that
// drives runWaitCallbacks. Subscribers register callback handlers and
// receive them on the pump thread (NOT the main thread — UI code must
// post back to the main thread itself).
//
// Lifecycle:
//   connectAndWait(timeout) → blocks until ConnectedCallback fires,
//                             or throws on disconnect/timeout
//   logOn(creds, timeout)   → connect (if needed) + LogOn with the
//                             refresh token from QR auth; blocks until
//                             LoggedOnCallback fires
//   disconnect()           → graceful shutdown; idempotent
//   close()                → disconnect + stop the pump thread; do not
//                            reuse the instance afterwards
//
// The launcher's own uses of the signed-in account (cloud saves, the DLC
// check, achievements, the library, the Steam status while a game runs) share
// one of these through SteamConnection. Signing in (LoginActivity) and the
// depot download, which runs in the :porter process, open their own.

package dev.unative.launcher

import `in`.dragonbra.javasteam.enums.EResult
import `in`.dragonbra.javasteam.steam.handlers.steamapps.License
import `in`.dragonbra.javasteam.steam.handlers.steamapps.callback.LicenseListCallback
import `in`.dragonbra.javasteam.steam.handlers.steamuser.LogOnDetails
import `in`.dragonbra.javasteam.steam.handlers.steamuser.SteamUser
import `in`.dragonbra.javasteam.steam.handlers.steamuser.callback.LoggedOffCallback
import `in`.dragonbra.javasteam.steam.handlers.steamuser.callback.LoggedOnCallback
import `in`.dragonbra.javasteam.steam.handlers.steamuser.callback.PlayingSessionStateCallback
import `in`.dragonbra.javasteam.steam.steamclient.SteamClient
import `in`.dragonbra.javasteam.steam.steamclient.configuration.SteamConfiguration
import `in`.dragonbra.javasteam.steam.steamclient.callbackmgr.CallbackManager
import `in`.dragonbra.javasteam.steam.steamclient.callbackmgr.CallbackMsg
import `in`.dragonbra.javasteam.steam.steamclient.callbacks.ConnectedCallback
import `in`.dragonbra.javasteam.steam.steamclient.callbacks.DisconnectedCallback
import `in`.dragonbra.javasteam.util.compat.Consumer
import java.io.Closeable
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference

class SteamSession : Closeable {
    init {
        // Belt and braces: the Application does this at startup, but this
        // class is the gate to everything that needs it, and getting it wrong
        // fails a long way from the cause.
        SteamCrypto.install()
    }

    // Our HTTP client rather than OkHttp's defaults: see SteamHttp, which is
    // why depot downloads are not held up by stalling CDN servers.
    private val client = SteamClient(SteamConfiguration.create(Consumer { it.withHttpClient(SteamHttp.client) }))
        // Before connecting; see SteamUserStatsStore. AchievementSync finds it with getHandler.
        .apply { addHandler(SteamUserStatsStore()) }
    private val callbacks = CallbackManager(client)
    private val pumpRunning = AtomicBoolean(true)

    private val pump: Thread = Thread({
        while (pumpRunning.get() && !Thread.currentThread().isInterrupted) {
            try {
                callbacks.runWaitCallbacks(100L)
            } catch (_: InterruptedException) {
                // JavaSteam wraps callbacks in kotlinx-coroutines runBlocking;
                // interrupt propagates as InterruptedException here. That's
                // our exit signal — break the loop.
                break
            } catch (t: Throwable) {
                LauncherLog.log("Steam callback pump error: ${t.message}")
            }
        }
    }, "SteamSession-pump").apply {
        isDaemon = true
        start()
    }

    val steamClient: SteamClient get() = client

    /**
     * The account's licences, as Steam sends them shortly after logon.
     *
     * The depot downloader needs these to work out what the account may
     * download, and they arrive unprompted on their own callback rather than
     * in the logon reply, so they are captured as they go past.
     */
    private val licenseList = AtomicReference<List<License>>(emptyList())
    private val licensesArrived = CountDownLatch(1)

    @Volatile private var loggedOn = false

    /**
     * Whether the session is still signed in: true from a successful [logOn]
     * until Steam disconnects it or signs it off. A shared session that is no
     * longer is replaced (SteamConnection).
     */
    val isLoggedOn: Boolean get() = loggedOn

    /** The game another session of the account is playing, while Steam says one is; see [playingElsewhere]. */
    private val blockedBy = AtomicReference<Int?>(null)
    private val playingStateArrived = CountDownLatch(1)

    init {
        subscribe(LicenseListCallback::class.java) { cb ->
            licenseList.set(cb.licenseList)
            licensesArrived.countDown()
        }
        subscribe(DisconnectedCallback::class.java) { loggedOn = false }
        subscribe(LoggedOffCallback::class.java) { cb ->
            loggedOn = false
            LauncherLog.log("Steam signed the session off: ${cb.result}")
        }
        subscribe(PlayingSessionStateCallback::class.java) { cb ->
            blockedBy.set(if (cb.isPlayingBlocked) cb.playingAppID else null)
            playingStateArrived.countDown()
            LauncherLog.log("Steam: the account is playing ${cb.playingAppID.takeIf { it != 0 } ?: "nothing"}" +
                if (cb.isPlayingBlocked) " elsewhere" else "")
        }
    }

    /**
     * The app another session of this account is playing (a PC, say), or
     * null when none is. Reporting a game of our own then would end that
     * session's game, as a second Steam client starting one does. Waits up to
     * [timeoutMs] for Steam's first word on it, which follows the logon.
     */
    fun playingElsewhere(timeoutMs: Long): Int? {
        playingStateArrived.await(timeoutMs, TimeUnit.MILLISECONDS)
        return blockedBy.get()
    }

    /** Blocks until the licence list has arrived, or gives up and returns what it has. */
    fun licenses(timeoutSeconds: Long = 15): List<License> {
        if (!licensesArrived.await(timeoutSeconds, TimeUnit.SECONDS)) {
            LauncherLog.log("No licence list after ${timeoutSeconds}s; continuing without it")
        }
        return licenseList.get()
    }

    /**
     * The licence list, or null if it has not arrived within the timeout: for
     * a caller that must not mistake "Steam did not say" for "owns nothing"
     * (DlcOwnership).
     */
    fun licensesOrNull(timeoutSeconds: Long = 15): List<License>? =
        if (licensesArrived.await(timeoutSeconds, TimeUnit.SECONDS)) licenseList.get() else null

    /**
     * Registers a callback handler. The returned [Closeable] should be
     * used to unsubscribe when no longer needed.
     */
    fun <T : CallbackMsg> subscribe(
        type: Class<T>,
        handler: (T) -> Unit,
    ): Closeable {
        return callbacks.subscribe(type, Consumer<T> { handler(it) })
    }

    /**
     * Connects to a CM and blocks until ConnectedCallback fires.
     * Throws on disconnect or timeout. Safe to call once per session.
     */
    fun connectAndWait(timeoutSeconds: Long = 20) {
        val connected = CountDownLatch(1)
        val gotConnect = AtomicBoolean(false)

        val onConnect = subscribe(ConnectedCallback::class.java) {
            gotConnect.set(true)
            connected.countDown()
        }
        val onDisconnect = subscribe(DisconnectedCallback::class.java) { cb ->
            if (connected.count > 0) {
                LauncherLog.log("Steam disconnected before connect (user=${cb.isUserInitiated})")
                connected.countDown()
            }
        }

        try {
            LauncherLog.log("Connecting to Steam CM…")
            client.connect()
            if (!connected.await(timeoutSeconds, TimeUnit.SECONDS))
                throw RuntimeException("timeout waiting for ConnectedCallback")
            if (!gotConnect.get())
                throw RuntimeException("disconnected before connect")
            LauncherLog.log("Connected to Steam CM")
        } finally {
            onConnect.close()
            onDisconnect.close()
        }
    }

    /**
     * Convenience for "connect + LogOn with refresh-token credentials".
     * Blocks until LoggedOnCallback fires with a result; throws on
     * non-OK login result or timeout.
     *
     * Retries on EResult.TryAnotherCM, which is how Steam load-balances
     * — the contacted Connection Manager has told us to reconnect and
     * try a different one. JavaSteam's SteamClient.connect() picks a
     * CM from its internal server list each call, so a fresh
     * disconnect + connect routinely lands us on a different server.
     * We give it a few attempts before giving up.
     */
    fun logOn(
        credentials: TokenStore.Credentials,
        timeoutSeconds: Long = 20,
        maxAttempts: Int = 3,
        loginId: Int? = null,
    ) {
        var lastResult: EResult? = null
        for (attempt in 1..maxAttempts) {
            try {
                logOnOnce(credentials, timeoutSeconds, loginId)
                return
            } catch (t: LogOnRejected) {
                lastResult = t.result
                // Steam refusing the saved token itself is not worth retrying,
                // and not a failure like any other: the token is dead, and the
                // only thing that helps is signing in again.
                if (t.result in TOKEN_REFUSED) throw SignInExpired(t.result)
                if (t.result != EResult.TryAnotherCM || attempt == maxAttempts) {
                    throw RuntimeException("LogOn failed: ${t.result}")
                }
                LauncherLog.log("LogOn returned TryAnotherCM (attempt $attempt/$maxAttempts), reconnecting…")
                try { client.disconnect() } catch (_: Throwable) { }
                // Brief backoff before the retry to give the CM dispatcher
                // a chance to rotate to a different server.
                try { Thread.sleep(500L * attempt) } catch (_: InterruptedException) {
                    Thread.currentThread().interrupt()
                    throw RuntimeException("LogOn interrupted")
                }
            }
        }
        throw RuntimeException("LogOn failed after $maxAttempts attempts (last: $lastResult)")
    }

    private class LogOnRejected(val result: EResult) : RuntimeException("LogOn rejected: $result")

    /** Steam no longer accepts the saved sign-in: expired, revoked, or the password changed. */
    class SignInExpired(val result: EResult) :
        RuntimeException("Steam no longer accepts the sign-in ($result). Sign in to Steam again")

    private companion object {
        /** What Steam answers a refresh token it will not take any more. */
        val TOKEN_REFUSED = setOf(EResult.InvalidPassword, EResult.AccessDenied, EResult.Expired, EResult.Revoked)
    }

    private fun logOnOnce(
        credentials: TokenStore.Credentials,
        timeoutSeconds: Long,
        loginId: Int?,
    ) {
        connectAndWait(timeoutSeconds)

        val steamUser: SteamUser = client.getHandler(SteamUser::class.java)
            ?: throw RuntimeException("SteamUser handler missing")

        val done = CountDownLatch(1)
        val result = AtomicReference<EResult?>(null)
        val onLoggedOn = subscribe(LoggedOnCallback::class.java) { cb ->
            result.set(cb.result)
            done.countDown()
        }

        try {
            LauncherLog.log("Logging on with the saved refresh token…")
            // LogOnDetails wraps the field-bag the protocol expects.
            // We populate just the bits relevant for refresh-token login:
            // username + accessToken. shouldRememberPassword=true mirrors
            // the .NET launcher; it doesn't affect security here (token
            // lives in TokenStore either way) but keeps Steam from
            // expiring our session prematurely.
            val details = LogOnDetails().apply {
                username = credentials.accountName
                accessToken = credentials.refreshToken
                shouldRememberPassword = true
                // Steam lets one session per login ID and IP hold an account:
                // a second logon with the same one replaces the first. The
                // default is derived from the device's address, the same for
                // every session here, so a session that may run alongside
                // another (a background sync beside a download) brings its own.
                loginID = loginId
            }
            steamUser.logOn(details)

            if (!done.await(timeoutSeconds, TimeUnit.SECONDS))
                throw RuntimeException("timeout waiting for LoggedOnCallback")
            val r = result.get() ?: throw RuntimeException("LoggedOnCallback returned null result")
            if (r != EResult.OK)
                throw LogOnRejected(r)
            loggedOn = true
            LauncherLog.log("Logged on")
            client.steamID?.let { id ->
                LauncherLog.redact(id.accountID.toString(), "<steam account id>")
                LauncherLog.redact(id.convertToUInt64().toString(), "<steam id64>")
            }
        } finally {
            onLoggedOn.close()
        }
    }

    fun disconnect() {
        loggedOn = false
        try {
            client.disconnect()
        } catch (_: Throwable) {
            // ignore
        }
    }

    override fun close() {
        disconnect()
        pumpRunning.set(false)
        pump.interrupt()
        try {
            pump.join(2_000)
        } catch (_: InterruptedException) {
            Thread.currentThread().interrupt()
        }
    }
}
