// BuildService -- a port, running in the background under a notification.
//
// Porting a game takes 20-30 minutes, and nobody watches a progress bar for
// that long. It used to run on the porting screen's own coroutine scope, in
// the launcher's process, with the screen held on: pressing Home, letting the
// screen sleep or opening another app was how a build got killed. So it runs
// here instead, as a foreground service:
//
//   - in a process of its own, ":porter" (see build.sh's manifest). Much of
//     the pipeline reads Games.current, and the screens change that whenever
//     the user opens another game's page; this process pins the game it was
//     started for (Games.pin) and never looks at the screens' selection. It is
//     ended after every build, so the next one starts with nothing cached --
//     preferences included -- from the last;
//   - under a notification, which is what lets it outlive the screens: the
//     app can be minimised, swiped away from recents (stopWithTask is false)
//     or left with the screen off, and a partial wake lock keeps the CPU up;
//   - one build at a time, of any game. A second is refused, and the screens
//     say which game is being built rather than offering to start one.
//
// Where it has got to goes to BuildStatus's file, which the screens read, and
// to the notification, which offers Cancel and opens the game's page. When it
// ends the ongoing notification is replaced with one that says how it went.
//
// Credentials never travel in the intent: the run re-reads them from the
// stores (TokenStore, GogAuth), which is also where it leaves any change.

package dev.unitynative.launcher

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.graphics.drawable.Icon
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch

class BuildService : Service() {

    companion object {
        private const val ACTION_START = "dev.unitynative.launcher.action.START_BUILD"
        private const val ACTION_CANCEL = "dev.unitynative.launcher.action.CANCEL_BUILD"
        private const val EXTRA_GAME_ID = "dev.unitynative.launcher.extra.BUILD_GAME_ID"
        private const val EXTRA_SOURCE = "dev.unitynative.launcher.extra.BUILD_SOURCE"

        private const val CHANNEL = "builds"
        private const val NOTIFY_PROGRESS = 1001
        private const val NOTIFY_RESULT = 1002

        /** How often the status file and the notification are brought up to date. */
        private const val STATUS_MS = 250L
        private const val NOTIFY_MS = 1_000L

        /** How long a cancelled run has to unwind before its process is ended under it. */
        private const val CANCEL_GRACE_MS = 20_000L

        /** Longer than any build; the lock is released when the build ends, this is a backstop. */
        private const val WAKE_LOCK_MS = 4L * 60 * 60 * 1000

        // The process's, not an instance's: a build started just after the
        // last one ended arrives in a new instance, and has to be able to
        // call off the end the old one scheduled.
        private val handler by lazy { Handler(Looper.getMainLooper()) }
        private val exitProcess = Runnable {
            LauncherLog.log("build: porter process ending")
            android.os.Process.killProcess(android.os.Process.myPid())
        }

        /**
         * Starts a port of [game] from [source], or says why it cannot.
         *
         * From a screen in the foreground: that is what allows a foreground
         * service to be started at all. Null means it was started -- or is
         * already running for this game, which comes to the same thing.
         */
        fun start(context: Context, game: Game, source: PortJob.Source): String? {
            BuildStatus.running(context)?.let { running ->
                if (running.gameId == game.id) return null
                return busyMessage(running.gameId, game)
            }
            ensureChannel(context)
            return try {
                context.startForegroundService(
                    Intent(context, BuildService::class.java)
                        .setAction(ACTION_START)
                        .putExtra(EXTRA_GAME_ID, game.id)
                        .putExtra(EXTRA_SOURCE, source.name),
                )
                BuildStatus.noteStarting(game.id)
                LauncherLog.log("build: starting ${game.id} from ${source.name.lowercase()}")
                null
            } catch (t: Throwable) {
                LauncherLog.log("build: could not start the build service", t)
                "Could not start the build: ${t.message ?: t.javaClass.simpleName}"
            }
        }

        /**
         * Decides how a port of [game] can start without the porting screen,
         * and starts it. True when it did -- or when [onRefused] was told why
         * it could not, which is an answer too. False means there is a
         * question to ask first (where the files are), and the caller should
         * open the porting screen.
         */
        fun startWithoutAsking(context: Context, game: Game, onRefused: (String) -> Unit): Boolean {
            BuildStatus.running(context)?.let { running ->
                if (running.gameId == game.id) return true
                onRefused(busyMessage(running.gameId, game))
                return true
            }
            Games.select(context, game.id)
            if (!PortJob.haveSource(context)) return false
            try {
                PortJob.plan(context, PortJob.Source.AUTO)
            } catch (e: PortJob.Refused) {
                LauncherLog.log("build: not starting ${game.id} directly: ${e.message}")
                return false
            } catch (e: java.io.IOException) {
                LauncherLog.log("build: not starting ${game.id} directly", e)
                return false
            }
            start(context, game, PortJob.Source.AUTO)?.let(onRefused)
            return true
        }

        /** Cancels the build that is running, if one is. Starting again resumes it. */
        fun cancel(context: Context) {
            if (BuildStatus.running(context) == null) return
            try {
                context.startService(Intent(context, BuildService::class.java).setAction(ACTION_CANCEL))
            } catch (t: Throwable) {
                LauncherLog.log("build: could not ask the build service to cancel", t)
            }
        }

        fun busyMessage(runningId: String, wanted: Game?): String {
            val name = Games.get(runningId)?.name ?: runningId
            return if (wanted == null) "$name is being built." else
                "$name is being built. Wait for it to finish, or cancel it, before porting ${wanted.shortName}."
        }

        /**
         * The channel, created from the screens rather than in the porter:
         * on Android 13 an app below targetSdk 33 is asked for notification
         * permission at the first activity start after it creates its first
         * channel, so Home creates it at startup (and a build's start again,
         * in case it is gone).
         */
        fun ensureChannel(context: Context) {
            val nm = context.getSystemService(NotificationManager::class.java) ?: return
            if (nm.getNotificationChannel(CHANNEL) != null) return
            nm.createNotificationChannel(
                NotificationChannel(CHANNEL, "Builds", NotificationManager.IMPORTANCE_LOW).apply {
                    description = "Games being ported, and how it went"
                    setSound(null, null)
                    enableVibration(false)
                    setShowBadge(false)
                },
            )
        }
    }

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate)

    private var job: Job? = null
    private var game: Game? = null
    private var wakeLock: PowerManager.WakeLock? = null
    private var startedAt = 0L

    /** What the run last reported, and what was last written and shown. */
    private var latest: BuildStatus.Status? = null
    private var written: BuildStatus.Status? = null
    private var notified: BuildStatus.Status? = null
    private var notifiedAt = 0L

    /** Set by [finish]; once set, nothing more is written for this run. */
    private var finished = false

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        // A start arriving as the last build's process was about to end keeps it.
        handler.removeCallbacks(exitProcess)
        when (intent?.action) {
            ACTION_CANCEL -> onCancel()
            ACTION_START -> onStart(intent)
            else -> if (job?.isActive != true) stopSelf()
        }
        // Not restarted by the system after its process is killed: the
        // status file then says "running" for a pid that has gone, which the
        // screens read as interrupted, and the user resumes it.
        return START_NOT_STICKY
    }

    private fun onStart(intent: Intent) {
        val id = intent.getStringExtra(EXTRA_GAME_ID)
        val wanted = id?.let(Games::get)
        val source = intent.getStringExtra(EXTRA_SOURCE)
            ?.let { s -> PortJob.Source.entries.firstOrNull { it.name == s } } ?: PortJob.Source.AUTO
        ensureChannel(this)
        val current = game
        if (job?.isActive == true && current != null) {
            // Already foreground; started with startForegroundService all the
            // same, so it has to say so again.
            startForeground(NOTIFY_PROGRESS, progressNotification(current, latest ?: initial(current)))
            if (wanted?.id != current.id) {
                LauncherLog.log("build: refused ${id ?: "a game"}: ${busyMessage(current.id, wanted)}")
            }
            return
        }
        if (wanted == null) {
            LauncherLog.log("build: no game \"$id\" to build")
            val anyGame = Games.current
            startForeground(NOTIFY_PROGRESS, progressNotification(anyGame, initial(anyGame)))
            stopForeground(STOP_FOREGROUND_REMOVE)
            stopSelf()
            return
        }

        Games.pin(wanted.id)
        game = wanted
        // Everything this run logs, and every line every tool it runs prints,
        // in one file that is not trimmed until the next port. See LauncherLog.
        LauncherLog.beginPortLog(this, wanted, "app ${appVersion()}, source ${source.name.lowercase()}")
        // Why the last porter, builders or game ended, if the platform knows
        // and nobody has said yet: an interrupted port is resumed from here.
        Diagnostics.logExitReasons(this)
        finished = false
        startedAt = System.currentTimeMillis()
        written = null
        notified = null
        latest = initial(wanted)
        // Before anything that can fail: the screens are waiting for this.
        BuildStatus.write(this, latest!!)
        written = latest
        getSystemService(NotificationManager::class.java)?.cancel(NOTIFY_RESULT)
        startForeground(NOTIFY_PROGRESS, progressNotification(wanted, latest!!))
        notified = latest
        notifiedAt = System.currentTimeMillis()

        val plan = try {
            PortJob.plan(this, source)
        } catch (t: Throwable) {
            LauncherLog.log("build: ${wanted.id} cannot start: ${t.message}")
            finish(BuildStatus.State.FAILED, t.message ?: t.javaClass.simpleName)
            return
        }

        acquireWakeLock()
        LauncherLog.log("build: porting ${wanted.id} (${source.name.lowercase()}, ${plan.stepCount} steps)")
        job = scope.launch {
            val publisher = launch { publish() }
            try {
                PortJob(this@BuildService, plan) { p -> onProgress(p) }.run()
                publisher.cancel()
                finish(BuildStatus.State.SUCCEEDED, "")
            } catch (e: CancellationException) {
                finish(BuildStatus.State.CANCELLED, "")
            } catch (t: Throwable) {
                publisher.cancel()
                finish(BuildStatus.State.FAILED, t.message ?: t.javaClass.simpleName)
            }
        }
    }

    private fun appVersion(): String = runCatching {
        val info = packageManager.getPackageInfo(packageName, 0)
        "${info.versionName} (${info.longVersionCode})"
    }.getOrDefault("?")

    private fun initial(g: Game) = BuildStatus.Status(
        gameId = g.id,
        state = BuildStatus.State.RUNNING,
        title = "Starting",
        pid = android.os.Process.myPid(),
        startedAt = startedAt,
        updatedAt = System.currentTimeMillis(),
    )

    private fun onProgress(p: PortJob.Progress) {
        val base = latest ?: return
        latest = base.copy(
            step = p.step,
            count = p.count,
            title = p.title,
            sub = p.sub,
            fraction = p.fraction,
            detail = p.detail,
            updatedAt = System.currentTimeMillis(),
        )
    }

    /**
     * Writes the status file and updates the notification while the run goes
     * on: progress arrives far faster than either is worth updating, so the
     * latest is published on a timer rather than as it comes.
     */
    private suspend fun publish() {
        while (scope.isActive) {
            delay(STATUS_MS)
            val now = latest ?: continue
            if (finished) return
            if (!sameProgress(now, written)) {
                // On the main thread, like finish(): the file is a few hundred
                // bytes, and a write handed to another thread could land after
                // finish() wrote the final state and put "running" back.
                BuildStatus.write(this@BuildService, now)
                written = now
            }
            val g = game ?: continue
            val t = System.currentTimeMillis()
            if (t - notifiedAt >= NOTIFY_MS && !sameProgress(now, notified) && !finished) {
                // Never allowed to fail the build: a child that threw would
                // cancel the run it is reporting on.
                runCatching {
                    getSystemService(NotificationManager::class.java)
                        ?.notify(NOTIFY_PROGRESS, progressNotification(g, now))
                }.onFailure { LauncherLog.log("build: could not update the notification", it) }
                notified = now
                notifiedAt = t
            }
        }
    }

    private fun sameProgress(a: BuildStatus.Status, b: BuildStatus.Status?): Boolean =
        b != null && a.copy(updatedAt = 0) == b.copy(updatedAt = 0)

    private fun onCancel() {
        val running = job
        if (running == null || !running.isActive) {
            if (!finished) stopSelf()
            return
        }
        LauncherLog.log("build: cancel requested")
        running.cancel()
        // Everything the run waits on is cancellable -- the .NET builders are
        // ended down their binding, compilers are destroyed -- but a blocking
        // copy in the middle of a large file is not, and a build that has been
        // cancelled must not go on to finish. Past the grace period the
        // process goes, run and all; the status says cancelled either way.
        handler.postDelayed({
            if (job?.isActive == true) {
                LauncherLog.log("build: still running ${CANCEL_GRACE_MS / 1000}s after cancel; ending the porter")
                finish(BuildStatus.State.CANCELLED, "")
                handler.removeCallbacks(exitProcess)
                exitProcess.run()
            }
        }, CANCEL_GRACE_MS)
    }

    /**
     * Ends the run: the final status, the notification that replaces the
     * ongoing one, the wake lock, and the service. Once per run.
     */
    private fun finish(state: BuildStatus.State, message: String) {
        if (finished) return
        finished = true
        val g = game
        val last = latest
        if (g != null) {
            val status = (last ?: initial(g)).copy(
                state = state,
                message = message,
                updatedAt = System.currentTimeMillis(),
            )
            latest = status
            BuildStatus.write(this, status)
        }
        LauncherLog.log(
            "build: ${g?.id ?: "?"} ${state.key}${if (message.isNotEmpty()) ": $message" else ""}" +
                " after ${Diagnostics.seconds(startedAt)}",
        )
        if (state == BuildStatus.State.FAILED) {
            LauncherLog.log("build: at failure: ${Diagnostics.snapshot(this)}")
            Diagnostics.logExitReasons(this)
        }
        g?.let { LauncherLog.log("build: the full log of this port is ${LauncherLog.portLogFile(this, it)}") }
        LauncherLog.endPortLog()
        stopForeground(STOP_FOREGROUND_REMOVE)
        if (g != null) resultNotification(g, state, message)?.let {
            getSystemService(NotificationManager::class.java)?.notify(NOTIFY_RESULT, it)
        }
        releaseWakeLock()
        stopSelf()
    }

    override fun onDestroy() {
        // Only reachable mid-run if something stopped the service from
        // outside; the run cannot outlive it.
        if (job?.isActive == true) {
            job?.cancel()
            finish(BuildStatus.State.CANCELLED, "")
        }
        releaseWakeLock()
        scope.cancel()
        super.onDestroy()
        // The process goes with the service: the next build starts in a new
        // one, with no preferences, pins or caches left over from this one.
        // Delayed so that the last writes -- preferences included, which
        // stopping a service waits for -- are on disk first.
        handler.postDelayed(exitProcess, 1_000L)
    }

    // ── wake lock ──────────────────────────────────────────────────────

    private fun acquireWakeLock() {
        if (wakeLock?.isHeld == true) return
        wakeLock = runCatching {
            (getSystemService(Context.POWER_SERVICE) as PowerManager)
                .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "unitynative:port")
                .apply {
                    setReferenceCounted(false)
                    acquire(WAKE_LOCK_MS)
                }
        }.onFailure { LauncherLog.log("build: no wake lock", it) }.getOrNull()
    }

    private fun releaseWakeLock() {
        runCatching { wakeLock?.takeIf { it.isHeld }?.release() }
        wakeLock = null
    }

    // ── notifications ──────────────────────────────────────────────────

    private fun pageIntent(g: Game): PendingIntent = PendingIntent.getActivity(
        this,
        g.id.hashCode(),
        Intent(this, GamePageActivity::class.java)
            .putExtra(GamePageActivity.EXTRA_GAME_ID, g.id)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK),
        PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
    )

    private fun progressNotification(g: Game, s: BuildStatus.Status): Notification {
        val cancel = PendingIntent.getService(
            this,
            0,
            Intent(this, BuildService::class.java).setAction(ACTION_CANCEL),
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
        )
        val text = BuildNotificationText.progress(s)
        return Notification.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_stat_port)
            .setContentTitle(BuildNotificationText.progressTitle(g))
            .setContentText(text)
            .setStyle(Notification.BigTextStyle().bigText(text))
            .apply { BuildNotificationText.stepLabel(s)?.let { setSubText(it) } }
            .setProgress(1000, (s.fraction.coerceIn(0f, 1f) * 1000).toInt(), s.fraction < 0f)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setShowWhen(true)
            .setWhen(s.startedAt.takeIf { it > 0 } ?: System.currentTimeMillis())
            .setUsesChronometer(true)
            .setCategory(Notification.CATEGORY_PROGRESS)
            .setContentIntent(pageIntent(g))
            .addAction(
                Notification.Action.Builder(Icon.createWithResource(this, R.drawable.ic_stat_port), "Cancel", cancel)
                    .build(),
            )
            .build()
    }

    /** What replaces the ongoing notification; none for a cancelled build. */
    private fun resultNotification(g: Game, state: BuildStatus.State, message: String): Notification? {
        val title = BuildNotificationText.resultTitle(g, state) ?: return null
        val b = Notification.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_stat_port)
            .setContentTitle(title)
            .setAutoCancel(true)
            .setContentIntent(pageIntent(g))
            .setCategory(if (state == BuildStatus.State.SUCCEEDED) Notification.CATEGORY_STATUS else Notification.CATEGORY_ERROR)
        if (state == BuildStatus.State.SUCCEEDED) {
            b.setContentText("Open its page to play.")
        } else {
            b.setContentText(message).setStyle(Notification.BigTextStyle().bigText(message))
            val logs = PendingIntent.getActivity(
                this,
                1,
                Intent(this, LogActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK),
                PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE,
            )
            b.addAction(
                Notification.Action.Builder(Icon.createWithResource(this, R.drawable.ic_stat_port), "View logs", logs)
                    .build(),
            )
        }
        return b.build()
    }
}

/** The words on the build notifications, kept apart so they can be tested. */
object BuildNotificationText {
    fun progressTitle(g: Game): String = "Porting ${g.shortName}"

    /** "Step 2 of 3", or null before the run has numbered its steps. */
    fun stepLabel(s: BuildStatus.Status): String? =
        if (s.step > 0 && s.count > 0) "Step ${s.step} of ${s.count}" else null

    /** The step's title, then what it is doing and how far it has got. */
    fun progress(s: BuildStatus.Status): String =
        listOf(s.headline, s.detailLine).filter { it.isNotEmpty() }.joinToString(" · ")

    fun resultTitle(g: Game, state: BuildStatus.State): String? = when (state) {
        BuildStatus.State.SUCCEEDED -> "${g.name} is ready to play"
        BuildStatus.State.FAILED, BuildStatus.State.INTERRUPTED -> "Porting ${g.name} failed"
        else -> null
    }
}
