// LauncherLog — single global event log for the launcher UI. Any
// component (SteamSession, GameLauncher, SetupActivity...)
// can append lines via [log]; GameLauncher and LogActivity subscribe via
// [addListener] and show them on screen.
//
// Why a manual pubsub instead of LiveData/Flow: we want this object
// reachable from anywhere (including non-Android code paths like
// background coroutines + JavaSteam callbacks) without forcing every
// caller to depend on lifecycle libraries. The total event volume is
// small (~10s of lines per session) so a CopyOnWriteArrayList is fine.
//
// NOTHING IDENTIFYING GOES IN HERE. Not the Steam account name, not a
// SteamID, not a token. This log is written to files that survive the
// process -- one of them on shared storage, where other software on the phone
// may be able to read it -- the log screen offers Share, Save and Copy, and
// the whole reason it exists is for people to send it to us when a build
// fails. So every line should be read as something the user is about to post
// in an issue. Say that a sign-in happened, which is what makes the log
// useful; say who it was for, and the user has published their Steam account
// name to get help with a compiler error.
//
// The account name still belongs on SCREEN, where it tells the person which
// account they are signed in as and goes no further: the Settings and game
// page account lines and LoginActivity's success message all show it.

package dev.unitynative.launcher

import android.content.Context
import android.util.Log
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.CopyOnWriteArrayList

object LauncherLog {
    private const val TAG = "UnityNative"
    private const val MAX_LINES = 500

    // Newest at the end. Read-only snapshot returned to subscribers.
    private val buffer = CopyOnWriteArrayList<String>()
    private val listeners = CopyOnWriteArrayList<Listener>()
    private val timeFormat = SimpleDateFormat("HH:mm:ss", Locale.US)

    // ── the files ───────────────────────────────────────────────────────────
    //
    // The buffer above is memory, and memory is exactly what a bug report does
    // not have: the interesting failures happen during setup, the user closes
    // the app, and by the time anybody asks for the log it is gone. So every
    // line is also appended to a file, and the file is what the log screen
    // shows -- including the session that failed yesterday.
    //
    // Appended and closed per line rather than held open behind a buffer. The
    // whole point is to survive the process dying, and a buffered writer's
    // last few kilobytes are the ones that say why it died.
    //
    // Written TWICE, to two directories, because the two have different jobs:
    //
    //   filesDir            /data/data/<pkg>/files/launcher.log
    //                       Always writable, never unmounted, invisible to the
    //                       person holding the phone -- nothing on a stock
    //                       device can open /data/data. This is the copy the
    //                       log screen reads.
    //
    //   getExternalFilesDir /sdcard/Android/data/<pkg>/files/launcher.log
    //                       May be missing, and on Android 11+ is not
    //                       browsable by a third-party file manager, but it IS
    //                       reachable over USB and by anything with storage
    //                       access -- and it is the first place someone
    //                       looking for a log file thinks to look, which is
    //                       reason enough on its own.
    //
    // BuildReset leaves this file alone: it names the directories it deletes,
    // and the log sits beside them rather than in one. A log is at its most
    // useful directly after the reset that a failed build provoked.

    private const val LOG_NAME = "launcher.log"

    /**
     * Must match GAME_LOG / ERROR_LOG in GameActivity.java, which writes them.
     * The two cannot share a constant: that class is compiled into the
     * hand-assembled game shell rather than into this module.
     */
    private const val GAME_LOG_NAME = "game.log"
    private const val ERROR_LOG_NAME = "errors.log"

    /**
     * Must match BOOT_LOG in GameActivity.java. On INTERNAL storage, unlike
     * the two above, which is the whole point of it -- see [gameLogs].
     */
    private const val GAME_BOOT_NAME = "game-boot.log"
    private const val MAX_FILE_BYTES = 256L * 1024L
    private const val MAX_FILE_LINES = 4000
    private val fileLock = Any()
    @Volatile private var sinks: List<File> = emptyList()

    /** Bytes appended by this process since [attach], for the trim below. */
    private var written = 0L

    /**
     * Lines logged before [attach] had a file to write them to.
     *
     * Not an edge case: [UnityNativeApp.attachBaseContext] runs before its own
     * onCreate, and that is where [UnityDex.inject] reports whether the
     * player classes made it into the class loader -- the one fact that says
     * whether the game was ever going to start. Dropping those lines meant a
     * launch that failed there and a launch that succeeded produced byte-for
     * byte the same log. (Issue #24.)
     *
     * Capped, because a process that never attaches must not grow this
     * without bound, and held under [fileLock] so that a line cannot be
     * queued and lost while attach is draining.
     */
    private const val MAX_PENDING = 200
    private val pending = ArrayList<String>()

    /** Where the log lives, once [attach] has been called. */
    fun file(context: Context): File = File(context.filesDir, LOG_NAME)

    /** The copy a user can actually get at, when there is external storage. */
    fun externalFile(context: Context): File? =
        context.getExternalFilesDir(null)?.let { File(it, LOG_NAME) }

    /**
     * The game's logs, most useful first.
     *
     * A separate set of files written by a separate process, and it has to be:
     * the engine's C# logging is the only place a save failure ever appears --
     * DesktopPlatform.WriteSaveSlot puts the reason in Debug.LogException and
     * nowhere else -- and that runs in the game's process, not this one. See
     * GameActivity.startLogCapture, which is what writes these.
     *
     * errors.log leads because it is the distilled one: faults only, appended
     * across sessions rather than rotated per launch, so it still holds the
     * run that went wrong after the player has relaunched five times. game.log
     * is the full session and both of its generations follow, because the
     * context around a fault is worth having when it is still there.
     */
    fun gameLogs(context: Context): List<File> {
        val out = ArrayList<File>(6)
        // Internal storage, and first, because this is the file that says
        // whether the game's activity was ever created. The three below are
        // written to EXTERNAL storage from inside GameActivity.onCreate, so a
        // launch that dies before that point -- or one whose process cannot
        // see external storage at all -- leaves all three untouched and the
        // report says only "it did not start". See GameActivity.boot().
        // Per game: GameActivity keeps its files under games/<id>/.
        val internal = Games.internalDir(context)
        out.add(File(internal, "$GAME_BOOT_NAME.prev"))
        out.add(File(internal, GAME_BOOT_NAME))
        Games.externalDir(context)?.let {
            out.add(File(it, "$ERROR_LOG_NAME.prev"))
            out.add(File(it, ERROR_LOG_NAME))
            out.add(File(it, "$GAME_LOG_NAME.prev"))
            out.add(File(it, GAME_LOG_NAME))
        }
        return out
    }

    /**
     * Starts writing to disk. Safe to call more than once and from any process.
     */
    fun attach(context: Context) {
        synchronized(fileLock) {
            if (sinks.isNotEmpty()) return
            val header = "\n=== ${SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(Date())} ===\n" +
                "${deviceSummary()}\n"
            val opened = ArrayList<File>(2)
            for (f in listOfNotNull(file(context), externalFile(context))) {
                try {
                    f.parentFile?.mkdirs()
                    trim(f)
                    f.appendText(header)
                    opened.add(f)
                } catch (t: Throwable) {
                    // External storage can be absent, full, or read-only, and
                    // none of that may cost us the internal copy.
                    Log.w(TAG, "could not open the log file at $f", t)
                }
            }
            if (opened.isEmpty()) Log.w(TAG, "no log file could be opened; this session is logcat only")
            // Seeded from what is already there: the previous sessions still in
            // the file count against the cap, or a process that starts at 255 KB
            // writes another 256 before anything trims it.
            written = opened.firstOrNull()?.length() ?: 0L
            sinks = opened

            // Whatever was logged before there was anywhere to put it. Written
            // after the header so the session it belongs to is the one it is
            // filed under, and cleared either way: an unattachable process
            // must not accumulate these forever.
            if (opened.isNotEmpty()) {
                for (line in pending) {
                    try {
                        appendLocked(opened, line)
                    } catch (_: Throwable) {
                    }
                }
            }
            pending.clear()
        }
    }

    /**
     * Appends one line to every open sink and enforces the cap.
     *
     * Call under [fileLock]. Shared by [log] and by the pre-attach drain in
     * [attach], so that a buffered line is trimmed and counted exactly like a
     * live one.
     */
    private fun appendLocked(out: List<File>, stamped: String) {
        val line = "$stamped\n"
        for (f in out) f.appendText(line)
        portLog?.let { runCatching { it.appendText(line) } }

        // Enforced on the way out and not only at attach(). A port
        // runs for the better part of an hour and emits a
        // compiler's worth of output, all of it in ONE process --
        // so a cap applied only at startup is no cap at all, and
        // the file the log screen has to render grows to whatever
        // that build felt like saying. Which is how a log screen
        // becomes a crash.
        written += line.length
        if (written > MAX_FILE_BYTES) {
            for (f in out) trim(f)
            written = out.firstOrNull()?.length() ?: 0L
        }
    }

    /**
     * Caps a log file by dropping the oldest lines. Call under [fileLock].
     *
     * Bounded by BYTES first and lines second, and cut back to half the cap
     * rather than to the cap. Trimming to exactly the limit would leave the
     * next line over it again, and this function reads and rewrites the whole
     * file -- doing that once per logged line, during the build that is
     * producing them, is its own outage.
     *
     * The line cap is generous where the in-memory [MAX_LINES] is not: that
     * one backs a panel on a screen, this one backs the thing a user is asked
     * to send, and a port that failed an hour in did not fail in its last 500
     * lines.
     */
    private fun trim(f: File) {
        if (!f.isFile || f.length() <= MAX_FILE_BYTES) return
        val budget = MAX_FILE_BYTES / 2
        val keep = ArrayDeque<String>()
        var bytes = 0L
        for (line in f.readLines().asReversed()) {
            bytes += line.length + 1
            if (bytes > budget || keep.size >= MAX_FILE_LINES) break
            keep.addFirst(line)
        }
        f.writeText(keep.joinToString("\n", postfix = "\n"))
    }

    /** Everything on disk, which is more than this session. */
    fun history(context: Context): String =
        try {
            file(context).takeIf { it.isFile }?.readText().orEmpty()
        } catch (t: Throwable) {
            ""
        }

    /**
     * The device, in one line.
     *
     * First thing in every log and first thing in every report, because it is
     * the question asked of every bug that only happens to somebody else.
     */
    fun deviceSummary(): String =
        try {
            val pageSize = android.system.Os.sysconf(android.system.OsConstants._SC_PAGESIZE)
            "device: ${android.os.Build.MANUFACTURER} ${android.os.Build.MODEL}, " +
                "Android ${android.os.Build.VERSION.RELEASE} (API ${android.os.Build.VERSION.SDK_INT}), " +
                "abis=${android.os.Build.SUPPORTED_ABIS.joinToString("/")}, " +
                "pageSize=$pageSize"
        } catch (t: Throwable) {
            "device: unknown (${t.message})"
        }

    fun interface Listener {
        fun onLog(line: String, full: List<String>)
    }

    // ── redaction ───────────────────────────────────────────────────────────
    //
    // The rule above is kept by not writing identifiers, and this is the net
    // under it. Anything that knows an identifier when it loads one -- the
    // Steam account name, the account's 32- and 64-bit ids, a GOG user id,
    // a token -- registers it here, and every line written from then on has
    // it replaced. A cloud path that carries the account folder, an exception
    // message that quotes a request, a tool that echoes its arguments: none
    // of them can leak what this process has been told to hide.

    private val redactions = CopyOnWriteArrayList<Pair<Regex, String>>()
    private val redacted = java.util.concurrent.ConcurrentHashMap.newKeySet<String>()

    /** Hides [secret] from every line logged by this process from now on. */
    fun redact(secret: String?, placeholder: String) {
        val s = secret?.trim().orEmpty()
        // Too short to be told from ordinary words and numbers.
        if (s.length < MIN_REDACTED || !redacted.add(s.lowercase(Locale.ROOT))) return
        val boundary = "[A-Za-z0-9_]"
        redactions.add(Regex("(?<!$boundary)${Regex.escape(s)}(?!$boundary)", RegexOption.IGNORE_CASE) to placeholder)
    }

    private const val MIN_REDACTED = 3

    fun scrub(line: String): String {
        if (redactions.isEmpty()) return line
        var out = line
        for ((pattern, placeholder) in redactions) out = pattern.replace(out, placeholder)
        return out
    }

    fun log(raw: String) {
        val message = scrub(raw)
        val stamped = "[${timeFormat.format(Date())}] $message"
        Log.i(TAG, message)
        buffer.add(stamped)
        // Trim if needed. CopyOnWriteArrayList is O(n) on remove but
        // n stays small (capped at 500).
        while (buffer.size > MAX_LINES) buffer.removeAt(0)

        val out = sinks
        if (out.isNotEmpty()) {
            // A log line must never be the reason something fails, so a full
            // disk or a revoked directory is swallowed rather than thrown.
            try {
                synchronized(fileLock) {
                    appendLocked(sinks, stamped)
                }
            } catch (_: Throwable) {
            }
        } else {
            // No file yet. Held rather than dropped -- see [pending] -- and
            // re-checked under the lock, because attach() may have opened one
            // between the read above and here.
            try {
                synchronized(fileLock) {
                    val now = sinks
                    if (now.isNotEmpty()) appendLocked(now, stamped)
                    else if (pending.size < MAX_PENDING) pending.add(stamped)
                }
            } catch (_: Throwable) {
            }
        }

        val snapshot = buffer.toList()
        for (l in listeners) {
            try {
                l.onLog(stamped, snapshot)
            } catch (_: Throwable) {
                // Listener crashes shouldn't bring down whatever thread is logging.
            }
        }
    }

    /**
     * Logs a failure with its stack trace.
     *
     * The whole trace, cause chain included, goes to the files as well as to
     * logcat: a message alone is not enough to place a failure inside a fetch
     * that has a dozen steps and several archive formats -- "not in gzip
     * format" is the same sentence wherever it came from, and the frames are
     * the only thing that says which one it was. Users send the file, not
     * logcat. Bounded, so one failure cannot crowd out the rest of the log.
     */
    fun log(message: String, error: Throwable) {
        val trace = runCatching { error.stackTraceToString() }.getOrDefault(error.toString())
        val bounded = if (trace.length > MAX_TRACE_CHARS) {
            trace.take(MAX_TRACE_CHARS) + "\n\t... (${trace.length - MAX_TRACE_CHARS} more characters)"
        } else {
            trace
        }
        log("$message: ${bounded.trimEnd()}")
    }

    private const val MAX_TRACE_CHARS = 6000

    // ── the port log ────────────────────────────────────────────────────────
    //
    // launcher.log is capped and trimmed from the front, so an hour-long port
    // loses its beginning, and it deliberately leaves out the tools' own
    // output -- thousands of lines of compiler and converter chatter. When a
    // port fails, both are exactly what is wanted. So a port also writes
    // games/<id>/port.log: every launcher line of that run AND every line every
    // tool printed ([detail]), from the first step to the last, never trimmed
    // mid-run. The previous run's is kept as port.log.prev.

    private const val PORT_LOG_NAME = "port.log"

    /** Tool output stops being copied past this; launcher lines never do. */
    private const val MAX_PORT_DETAIL_BYTES = 48L shl 20

    @Volatile private var portLog: File? = null
    private var portDetailBytes = 0L
    private var portDetailCapped = false

    /** The port log of [game], on external storage where a user can reach it, else internal. */
    fun portLogFile(context: Context, game: Game = Games.current): File =
        File(Games.externalDir(context, game) ?: Games.internalDir(context, game), PORT_LOG_NAME)

    /** The newest port log of any game, for the log screen. */
    fun latestPortLog(context: Context): File? =
        Games.all().map { portLogFile(context, it) }.filter { it.isFile }.maxByOrNull { it.lastModified() }

    /** Starts this process's port log for [game], keeping the last one as .prev. */
    fun beginPortLog(context: Context, game: Game, header: String) {
        synchronized(fileLock) {
            runCatching {
                val f = portLogFile(context, game)
                f.parentFile?.mkdirs()
                val prev = File(f.parentFile, "$PORT_LOG_NAME.prev")
                if (f.isFile) {
                    prev.delete()
                    f.renameTo(prev)
                }
                f.writeText(
                    "=== port of ${game.id}, ${SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(Date())} ===\n" +
                        "${deviceSummary()}\n$header\n",
                )
                portDetailBytes = 0L
                portDetailCapped = false
                portLog = f
            }.onFailure { Log.w(TAG, "could not open the port log", it) }
        }
    }

    fun endPortLog() {
        synchronized(fileLock) { portLog = null }
    }

    /**
     * One line of a tool's output: into the port log only, not the panel or
     * launcher.log, which would drown in it. Called for every line every
     * external program prints during a port (see Toolchain.exec and
     * MonoRuntime.exec), so the port log holds the full output of whatever
     * failed.
     */
    fun detail(source: String, line: String) {
        val f = portLog ?: return
        try {
            synchronized(fileLock) {
                if (portLog !== f || portDetailCapped) return
                val text = "[${timeFormat.format(Date())}] $source| ${scrub(line)}\n"
                portDetailBytes += text.length
                if (portDetailBytes > MAX_PORT_DETAIL_BYTES) {
                    portDetailCapped = true
                    f.appendText("[${timeFormat.format(Date())}] (tool output past ${MAX_PORT_DETAIL_BYTES shr 20} MB is no longer copied here; each tool's own log has the rest)\n")
                } else {
                    f.appendText(text)
                }
            }
        } catch (_: Throwable) {
        }
    }

    fun snapshot(): List<String> = buffer.toList()

    fun addListener(l: Listener) {
        listeners.add(l)
    }

    fun removeListener(l: Listener) {
        listeners.remove(l)
    }
}
