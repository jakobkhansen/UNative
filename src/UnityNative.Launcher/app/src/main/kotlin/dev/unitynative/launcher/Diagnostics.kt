// Diagnostics -- the facts a failed port needs in its log, gathered in one place.
//
// Every report of a port that "just stopped" has had the same gap: the log said
// what step it was on and then nothing, because the thing that ended it -- the
// low memory killer, a signal, a native crash in another process -- does not
// get to write a line. The platform keeps those answers, and the device's state
// can be sampled while the work is still running. This is where both happen.
//
// Nothing identifying is logged from here either (see LauncherLog): process
// names, pids, sizes, reasons and our own app paths only.

package dev.unitynative.launcher

import android.app.ActivityManager
import android.app.ApplicationExitInfo
import android.content.Context
import android.os.Build
import android.os.Process
import android.os.StatFs
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File
import java.io.RandomAccessFile
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

object Diagnostics {

    /** How many past exits are reported the first time there is no record of what was seen. */
    private const val FIRST_RUN_EXITS = 10
    private const val SEEN_FILE = "exit-reasons.seen"

    /**
     * Logs every exit of this app's processes the platform recorded since the
     * last time any process asked.
     *
     * Called at every process start and whenever a build process is found
     * gone, so the reason the previous :porter, :builder or game process ended
     * -- reclaimed for memory, signalled, crashed, stopped responding -- is in
     * the log next to the lines that process wrote before it went. Without
     * this a process killed mid-build leaves its last line as the last word.
     *
     * Shared across processes through a small file holding the newest
     * timestamp reported, locked while it is read and moved on, so two
     * processes starting together do not report the same exit twice.
     */
    fun logExitReasons(context: Context) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) return
        runCatching {
            val am = context.getSystemService(Context.ACTIVITY_SERVICE) as? ActivityManager ?: return
            val seenFile = File(context.filesDir, SEEN_FILE)
            RandomAccessFile(seenFile, "rw").use { raf ->
                raf.channel.lock().use {
                    val seen = raf.readLine()?.trim()?.toLongOrNull()
                    val records = am.getHistoricalProcessExitReasons(context.packageName, 0, 0)
                        .filter { seen == null || it.timestamp > seen }
                        .sortedBy { it.timestamp }
                        .let { if (seen == null) it.takeLast(FIRST_RUN_EXITS) else it }
                    for (r in records) LauncherLog.log("exit: ${describe(r)}")
                    val newest = records.maxOfOrNull { it.timestamp } ?: seen ?: 0L
                    raf.setLength(0)
                    raf.write(newest.toString().toByteArray())
                }
            }
        }.onFailure { LauncherLog.log("exit: could not read the platform's exit records", it) }
    }

    /** One exit record, everything in it that says why. */
    fun describe(r: ApplicationExitInfo): String = buildString {
        append(r.processName).append(" pid ").append(r.pid)
        append(" at ").append(stamp(r.timestamp))
        append(": ").append(reasonName(r.reason))
        if (r.reason == ApplicationExitInfo.REASON_SIGNALED) {
            append(" ").append(signalName(r.status))
            // MonoService ends its own process when a run is over.
            if (r.status == 9 && r.processName.contains(":builder")) append(" (how every builder ends its run)")
        } else if (r.reason == ApplicationExitInfo.REASON_EXIT_SELF) {
            append(" status ").append(r.status)
        } else if (r.status != 0) {
            append(" (status ").append(r.status).append(")")
        }
        append(", importance ").append(importanceName(r.importance))
        if (r.pss > 0) append(", pss ").append(mb(r.pss * 1024))
        if (r.rss > 0) append(", rss ").append(mb(r.rss * 1024))
        r.description?.takeIf { it.isNotBlank() }?.let { append(", \"").append(it.take(200)).append('"') }
    }

    fun reasonName(reason: Int): String = when (reason) {
        0 -> "unknown"
        1 -> "exited by itself"
        2 -> "killed by a signal"
        3 -> "LOW MEMORY (the low memory killer reclaimed it)"
        4 -> "CRASHED (Java)"
        5 -> "CRASHED (native)"
        6 -> "ANR (stopped responding)"
        7 -> "failed to initialise"
        8 -> "permission change"
        9 -> "EXCESSIVE RESOURCE USE"
        10 -> "user requested"
        11 -> "user stopped"
        12 -> "a process it depended on died"
        13 -> "other (killed by the system)"
        14 -> "freezer"
        15 -> "package state change"
        16 -> "package updated"
        else -> "reason $reason"
    }

    private fun importanceName(i: Int): String = when {
        i <= 100 -> "foreground"
        i <= 125 -> "foreground service"
        i <= 200 -> "visible"
        i <= 230 -> "perceptible"
        i <= 300 -> "service"
        i <= 325 -> "top sleeping"
        i <= 350 -> "can't save state"
        i <= 400 -> "cached"
        else -> "gone ($i)"
    }

    private val signals = mapOf(
        1 to "SIGHUP", 2 to "SIGINT", 3 to "SIGQUIT", 4 to "SIGILL", 5 to "SIGTRAP", 6 to "SIGABRT",
        7 to "SIGBUS", 8 to "SIGFPE", 9 to "SIGKILL", 11 to "SIGSEGV", 13 to "SIGPIPE",
        14 to "SIGALRM", 15 to "SIGTERM", 24 to "SIGXCPU", 25 to "SIGXFSZ", 31 to "SIGSYS",
    )

    fun signalName(sig: Int): String = signals[sig]?.let { "$it ($sig)" } ?: "signal $sig"

    /**
     * An exit status as it should be read. A shell, and Java's process
     * reaper, report a process ended by signal N as 128 + N; il2cpp's -1
     * arrives as 255 from a shell or as -1 from the runtime.
     */
    fun exitStatus(code: Int): String = when {
        code == 0 -> "exit 0"
        code in 129..159 -> "exit $code (killed by ${signalName(code - 128)})"
        else -> "exit $code"
    }

    // ── the device's state ─────────────────────────────────────────────

    /**
     * Memory and storage in one line, plus every process of this app that is
     * running right now and what it holds: the builders, the porter, clang's
     * children, the game. Read from /proc, which lists our own uid's
     * processes to us.
     */
    fun snapshot(context: Context): String = buildString {
        runCatching {
            val am = context.getSystemService(Context.ACTIVITY_SERVICE) as ActivityManager
            val mi = ActivityManager.MemoryInfo()
            am.getMemoryInfo(mi)
            append("mem ").append(mb(mi.availMem)).append(" free of ").append(mb(mi.totalMem))
            append(" (killer threshold ").append(mb(mi.threshold))
            if (mi.lowMemory) append(", LOW")
            append(")")
        }.onFailure { append("mem unknown") }
        meminfo()?.let { append("; ").append(it) }
        runCatching {
            val fs = StatFs(context.filesDir.absolutePath)
            append("; storage ").append(mb(fs.availableBytes)).append(" free")
        }
        val procs = ourProcesses(context.packageName)
        if (procs.isNotEmpty()) {
            append("; ").append(procs.size).append(" app processes, rss ")
            append(mb(procs.sumOf { it.rssKb } * 1024))
            append(" [")
            append(procs.sortedByDescending { it.rssKb }.take(8).joinToString(", ") {
                "${it.name} ${it.pid} ${mb(it.rssKb * 1024)}"
            })
            append("]")
        }
    }

    /** Swap and the kernel's own idea of what is available, which the activity manager rounds. */
    private fun meminfo(): String? = runCatching {
        val wanted = setOf("MemAvailable", "SwapTotal", "SwapFree")
        val v = HashMap<String, Long>()
        File("/proc/meminfo").forEachLine { line ->
            val key = line.substringBefore(':')
            if (key in wanted) v[key] = line.filter { it.isDigit() }.toLongOrNull() ?: 0L
        }
        if (v.isEmpty()) return null
        "kernel available ${mb((v["MemAvailable"] ?: 0L) * 1024)}, swap ${mb((v["SwapFree"] ?: 0L) * 1024)} " +
            "free of ${mb((v["SwapTotal"] ?: 0L) * 1024)}"
    }.getOrNull()

    data class Proc(val pid: Int, val name: String, val rssKb: Long)

    /** This app's processes, by scanning /proc for our uid. */
    fun ourProcesses(pkg: String): List<Proc> = runCatching {
        val uid = Process.myUid()
        val out = ArrayList<Proc>()
        File("/proc").listFiles()?.forEach { dir ->
            val pid = dir.name.toIntOrNull() ?: return@forEach
            runCatching {
                var name = ""
                var rss = 0L
                var mine = false
                File(dir, "status").forEachLine { line ->
                    when {
                        line.startsWith("Name:") -> name = line.substringAfter(':').trim()
                        line.startsWith("Uid:") -> mine = line.substringAfter(':').trim()
                            .split(Regex("\\s+")).firstOrNull()?.toIntOrNull() == uid
                        line.startsWith("VmRSS:") -> rss = line.filter { it.isDigit() }.toLongOrNull() ?: 0L
                    }
                }
                // A process on its way out has no memory and a cut-off name.
                if (mine && rss > 0) {
                    // The status name is cut at 15 characters; the command line is not.
                    val cmd = runCatching {
                        File(dir, "cmdline").readBytes().takeWhile { it != 0.toByte() }.toByteArray()
                            .toString(Charsets.UTF_8)
                    }.getOrNull()?.substringAfterLast('/')?.takeIf { it.isNotBlank() }
                    out += Proc(pid, shortName(cmd ?: name, pkg), rss)
                }
            }
        }
        out
    }.getOrDefault(emptyList())

    /** The package name is in every app process's name; only the suffix tells them apart. */
    private fun shortName(n: String, pkg: String): String = when {
        n == pkg -> "main"
        n.startsWith("$pkg:") -> n.substring(pkg.length)
        else -> n
    }

    // ── steps ──────────────────────────────────────────────────────────

    /** How often a running step says it is still running. */
    private const val HEARTBEAT_MS = 60_000L

    /**
     * Runs one step of a port with its start, its end and its cost on record.
     *
     * The start and end carry a [snapshot], and while the step runs a line is
     * written every minute saying it still is, with what [status] reports and
     * the memory picture at that moment -- so a port that dies forty minutes
     * into a conversion leaves the trajectory that led there, not just the
     * step's first line.
     */
    suspend fun <T> step(context: Context, label: String, status: () -> String = { "" }, block: suspend () -> T): T {
        val started = System.currentTimeMillis()
        LauncherLog.log("step $label: start; ${withContext(Dispatchers.IO) { snapshot(context) }}")
        return try {
            coroutineScope {
                val beat = launch {
                    while (true) {
                        delay(HEARTBEAT_MS)
                        val s = status().takeIf { it.isNotBlank() }?.let { "$it; " } ?: ""
                        val snap = withContext(Dispatchers.IO) { snapshot(context) }
                        LauncherLog.log("step $label: running ${seconds(started)}; $s$snap")
                    }
                }
                try {
                    block()
                } finally {
                    beat.cancel()
                }
            }.also {
                LauncherLog.log("step $label: done in ${seconds(started)}; ${withContext(Dispatchers.IO) { snapshot(context) }}")
            }
        } catch (e: CancellationException) {
            LauncherLog.log("step $label: cancelled after ${seconds(started)}")
            throw e
        } catch (t: Throwable) {
            LauncherLog.log("step $label: FAILED after ${seconds(started)}; ${withContext(Dispatchers.IO) { snapshot(context) }}")
            withContext(Dispatchers.IO) { logExitReasons(context) }
            throw t
        }
    }

    fun seconds(since: Long): String = "${(System.currentTimeMillis() - since) / 1000}s"

    private fun stamp(ms: Long): String = SimpleDateFormat("MM-dd HH:mm:ss", Locale.US).format(Date(ms))

    fun mb(bytes: Long): String = when {
        bytes >= 1L shl 30 -> String.format(Locale.US, "%.2f GB", bytes / 1073741824.0)
        else -> "${bytes / 1048576} MB"
    }
}
