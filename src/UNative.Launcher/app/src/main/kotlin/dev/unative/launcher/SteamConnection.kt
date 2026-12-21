// SteamConnection -- the launcher's one Steam sign-in, shared.
//
// Everything in the :launcher process that talks to Steam as the signed-in
// account borrows this session rather than signing in for itself: cloud saves
// (SteamCloudStore), the DLC check, achievements, the library
// (SteamPlayerInfo) and the Steam status while a game runs (SteamPresence).
// Between Play and the game that is one sign-in instead of three, and the
// session the status kept open during play is still there for the cloud push
// and the achievement sync that follow it.
//
// A caller holds a [Lease] for as long as it uses the session. The session
// signs in on the first lease, stays while any is held, and disconnects
// IDLE_MS after the last is returned. One that Steam has dropped or signed off
// is replaced by the next lease; the leases still holding it fail as they
// would have with a session of their own. A change of account drops it
// ([reset]).
//
// It signs in with a login ID of its own: Steam lets one session per login ID
// and IP hold an account, and this one must neither replace nor be replaced by
// the depot download's (another process, the default login ID) or the sign-in
// screen's.

package dev.unative.launcher

import java.io.Closeable
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledFuture
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock
import kotlin.contracts.ExperimentalContracts
import kotlin.contracts.InvocationKind
import kotlin.contracts.contract

object SteamConnection {

    /** "UNSC". Any value other than the default works; it only has to be this session's own. */
    private const val LOGIN_ID = 0x554E5343

    /** How long the session stays after the last lease, for the next one. */
    private const val IDLE_MS = 2 * 60_000L

    internal class Shared(val session: SteamSession, val credentials: TokenStore.Credentials) {
        var users = 0
    }

    /** The session, borrowed. Close it to give it back; closing twice is harmless. */
    class Lease internal constructor(private val shared: Shared) : Closeable {
        val session: SteamSession get() = shared.session
        private val closed = AtomicBoolean(false)
        override fun close() {
            if (closed.compareAndSet(false, true)) release(shared)
        }
    }

    /** One sign-in at a time; held over the network, so never by [release]. */
    private val signIn = ReentrantLock()
    private val state = Any()
    private var current: Shared? = null
    private var idle: ScheduledFuture<*>? = null

    private val timer = Executors.newSingleThreadScheduledExecutor { r ->
        Thread(r, "SteamConnection-idle").apply { isDaemon = true }
    }

    /**
     * The shared session, signed in as [credentials]: the one already open,
     * or a new one. Network: not on the main thread. Throws what
     * [SteamSession.logOn] throws.
     */
    fun acquire(credentials: TokenStore.Credentials, timeoutSeconds: Long = 20): Lease = signIn.withLock {
        val stale: Shared?
        synchronized(state) {
            val c = current
            if (c != null && c.credentials == credentials && c.session.isLoggedOn) {
                idle?.cancel(false)
                idle = null
                c.users++
                return Lease(c)
            }
            stale = c?.takeIf { it.users == 0 }
            if (c != null) current = null
        }
        stale?.let(::closeQuietly)
        val session = SteamSession()
        try {
            session.logOn(credentials, timeoutSeconds = timeoutSeconds, loginId = LOGIN_ID)
        } catch (t: Throwable) {
            closeQuietly(session)
            throw t
        }
        val shared = Shared(session, credentials).apply { users = 1 }
        synchronized(state) {
            idle?.cancel(false)
            idle = null
            current = shared
        }
        Lease(shared)
    }

    /** [block] with the shared session; see [acquire]. */
    @OptIn(ExperimentalContracts::class)
    inline fun <T> use(credentials: TokenStore.Credentials, timeoutSeconds: Long = 20, block: (SteamSession) -> T): T {
        contract { callsInPlace(block, InvocationKind.EXACTLY_ONCE) }
        return acquire(credentials, timeoutSeconds).use { block(it.session) }
    }

    /**
     * Drops the session, for a change of account. Leases still held keep a
     * closed session, and fail.
     */
    fun reset() {
        val old = synchronized(state) {
            idle?.cancel(false)
            idle = null
            current.also { current = null }
        } ?: return
        closeQuietly(old)
    }

    private fun release(shared: Shared) {
        val close = synchronized(state) {
            shared.users--
            if (shared.users > 0) return
            if (shared !== current) return@synchronized true
            idle?.cancel(false)
            idle = timer.schedule({ closeIfIdle(shared) }, IDLE_MS, TimeUnit.MILLISECONDS)
            false
        }
        if (close) closeQuietly(shared)
    }

    private fun closeIfIdle(shared: Shared) {
        synchronized(state) {
            if (shared !== current || shared.users > 0) return
            current = null
            idle = null
        }
        LauncherLog.log("Steam: closing the shared session, unused for ${IDLE_MS / 1000}s")
        closeQuietly(shared)
    }

    private fun closeQuietly(shared: Shared) = closeQuietly(shared.session)

    private fun closeQuietly(session: SteamSession) {
        runCatching { session.close() }
    }
}
