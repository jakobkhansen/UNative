// BuildStatus -- how far the port running in the background has got, in a
// form every process of the app can read.
//
// The port runs in BuildService, in a process of its own (":porter"), and the
// screens that show it live in ":launcher". Processes share no memory, and the
// launcher may not even exist while a build runs -- it can be swiped away and
// started again half way through -- so the porter writes where it is to one
// small file, files/build-status.json, and the screens read it:
//
//   {"gameId": "cultofthelamb", "state": "running",
//    "step": 2, "count": 2, "title": "Building Cult of the Lamb",
//    "sub": "converting", "fraction": 0.42, "detail": "Assembly-CSharp",
//    "message": "", "pid": 12345, "startedAt": 1766180000000, "updatedAt": ...}
//
// state is running, succeeded, failed or cancelled. The file is replaced
// atomically (written beside it and renamed over it), so a reader never sees
// half of one.
//
// "running" is the porter's claim, and a process can die without retracting
// it: the low memory killer, a force stop, a crash. So a reader believes it
// only while the pid it names is still a ":porter" process of this app, and
// otherwise reports the build as INTERRUPTED -- which the screens treat like a
// failure: the work done so far is kept and starting again resumes it.

package dev.unitynative.launcher

import android.app.ActivityManager
import android.content.Context
import androidx.activity.ComponentActivity
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.DefaultLifecycleObserver
import androidx.lifecycle.LifecycleOwner
import androidx.lifecycle.lifecycleScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.File
import java.util.Locale

object BuildStatus {

    private const val FILE = "build-status.json"

    /** android:process of BuildService in the manifest build.sh writes. */
    const val PROCESS_SUFFIX = ":porter"

    enum class State(val key: String) {
        RUNNING("running"),
        SUCCEEDED("succeeded"),
        FAILED("failed"),
        CANCELLED("cancelled"),

        /** Never written: a "running" whose porter has gone. See the header. */
        INTERRUPTED("interrupted"),
        ;

        companion object {
            fun of(key: String): State? = entries.firstOrNull { it.key == key }
        }
    }

    data class Status(
        val gameId: String,
        val state: State,
        /** The numbered step the user was told about, out of [count]. */
        val step: Int = 0,
        val count: Int = 0,
        val title: String = "",
        /** What the step is doing right now; changes several times per step. */
        val sub: String = "",
        /** 0..1, or negative when the step cannot say. */
        val fraction: Float = -1f,
        val detail: String = "",
        /** Why it failed, for a failure. */
        val message: String = "",
        val pid: Int = 0,
        val startedAt: Long = 0L,
        val updatedAt: Long = 0L,
    ) {
        val running: Boolean get() = state == State.RUNNING

        /** "4.2%" or "42%", or "" when the step has no fraction. */
        val percent: String get() = percent(fraction)

        /**
         * The line under the step's title: percentage, sub-stage and note.
         * The sub-stage is left out when it only repeats the title.
         */
        val detailLine: String
            get() {
                val parts = mutableListOf<String>()
                if (percent.isNotEmpty()) parts += percent
                if (sub.isNotEmpty() && sub != title) parts += sub
                if (detail.isNotEmpty()) parts += detail
                return parts.joinToString("   ")
            }

        /** The headline: the step's title, or what it is doing when it has none yet. */
        val headline: String get() = title.ifEmpty { sub }
    }

    /**
     * A long step sits on "0%" for minutes, which reads as stuck; a decimal
     * place below 10% moves early enough to show it is not.
     */
    fun percent(fraction: Float): String {
        if (fraction < 0f) return ""
        val pct = (fraction * 100).coerceIn(0f, 100f)
        return if (pct < 10f) String.format(Locale.US, "%.1f%%", pct) else "${pct.toInt()}%"
    }

    fun toJson(s: Status): String = JSONObject().apply {
        put("gameId", s.gameId)
        put("state", s.state.key)
        put("step", s.step)
        put("count", s.count)
        put("title", s.title)
        put("sub", s.sub)
        put("fraction", s.fraction.toDouble())
        put("detail", s.detail)
        put("message", s.message)
        put("pid", s.pid)
        put("startedAt", s.startedAt)
        put("updatedAt", s.updatedAt)
    }.toString()

    /** Null for anything that is not a status this app wrote. */
    fun parse(text: String): Status? = try {
        val o = JSONObject(text)
        val state = State.of(o.getString("state"))
        val id = o.getString("gameId")
        if (state == null || state == State.INTERRUPTED || id.isEmpty()) {
            null
        } else {
            Status(
                gameId = id,
                state = state,
                step = o.optInt("step", 0),
                count = o.optInt("count", 0),
                title = o.optString("title", ""),
                sub = o.optString("sub", ""),
                fraction = o.optDouble("fraction", -1.0).toFloat().let { if (it.isNaN()) -1f else it },
                detail = o.optString("detail", ""),
                message = o.optString("message", ""),
                pid = o.optInt("pid", 0),
                startedAt = o.optLong("startedAt", 0L),
                updatedAt = o.optLong("updatedAt", 0L),
            )
        }
    } catch (e: org.json.JSONException) {
        null
    }

    /** A "running" claim only stands while its porter does. See the header. */
    fun resolve(s: Status, porterAlive: (Int) -> Boolean): Status =
        if (s.running && !porterAlive(s.pid)) s.copy(state = State.INTERRUPTED) else s

    // ── the file ───────────────────────────────────────────────────────

    private fun file(context: Context) = File(context.filesDir, FILE)

    /** What the file says, unresolved. */
    fun read(context: Context): Status? = try {
        file(context).takeIf { it.isFile }?.readText()?.let(::parse)
    } catch (e: java.io.IOException) {
        null
    }

    /**
     * Written beside the file and renamed over it, so no reader sees half of
     * one. Not synced to disk: it is rewritten several times a second, and a
     * status lost to a power cut describes a build that was lost with it.
     */
    @Synchronized
    fun write(context: Context, s: Status) {
        val target = file(context)
        val tmp = File(target.parentFile, "$FILE.part")
        try {
            tmp.writeText(toJson(s))
            java.nio.file.Files.move(
                tmp.toPath(), target.toPath(),
                java.nio.file.StandardCopyOption.ATOMIC_MOVE, java.nio.file.StandardCopyOption.REPLACE_EXISTING,
            )
        } catch (e: java.io.IOException) {
            LauncherLog.log("build status: could not write it", e)
        }
    }

    // ── for the screens ────────────────────────────────────────────────

    /**
     * A start that the porter has not yet answered, in this process.
     *
     * Between the button and the porter's first write there is a process to
     * start, and a page that showed "Rebuild" again for that second would
     * read as the press not having worked. Short, because a start that was
     * refused never writes anything at all.
     */
    @Volatile private var starting: Pair<String, Long>? = null
    private const val STARTING_GRACE_MS = 15_000L

    fun noteStarting(gameId: String) {
        starting = gameId to System.currentTimeMillis()
    }

    /** The file, resolved against the porter, or the start just made from here. */
    fun current(context: Context): Status? {
        val onDisk = read(context)?.let { s -> resolve(s) { isPorter(context, it) } }
        val pending = starting ?: return onDisk
        val (id, at) = pending
        val answered = onDisk != null && onDisk.startedAt >= at - CLOCK_SLACK_MS
        if (answered || System.currentTimeMillis() - at > STARTING_GRACE_MS) {
            starting = null
            return onDisk
        }
        return Status(gameId = id, state = State.RUNNING, startedAt = at, updatedAt = at)
    }

    private const val CLOCK_SLACK_MS = 2_000L

    /** The build running now, for any game, or null. */
    fun running(context: Context): Status? = current(context)?.takeIf { it.running }

    fun isBuilding(context: Context, gameId: String): Boolean = running(context)?.gameId == gameId

    /**
     * Whether [pid] is this app's porter process.
     *
     * /proc/<pid>/cmdline holds the process name, and a process of the same
     * uid may read it. That answers "is it alive" and "is it still the porter"
     * at once -- a pid can be reused by anything once its process has gone.
     */
    fun isPorter(context: Context, pid: Int): Boolean {
        if (pid <= 0) return false
        val wanted = context.packageName + PROCESS_SUFFIX
        val name = try {
            File("/proc/$pid/cmdline").readBytes().takeWhile { it != 0.toByte() }.toByteArray().toString(Charsets.UTF_8)
        } catch (e: java.io.IOException) {
            // Gone, or a device that will not say: the activity manager
            // answers about this app's own processes either way.
            return runCatching {
                val am = context.getSystemService(Context.ACTIVITY_SERVICE) as ActivityManager
                am.runningAppProcesses?.any { it.pid == pid && it.processName == wanted } == true
            }.getOrDefault(false)
        }
        return name == wanted
    }
}

/**
 * [BuildStatus.current] for a Compose screen, read four times a second while
 * the screen is started and not at all otherwise. [onChange] hears every
 * change, on the main thread, after [status] has been updated.
 */
class BuildStatusWatcher(
    private val activity: ComponentActivity,
    private val onChange: (old: BuildStatus.Status?, new: BuildStatus.Status?) -> Unit = { _, _ -> },
) {
    /** Read once up front, so the first frame does not show the wrong state. */
    var status by mutableStateOf(BuildStatus.current(activity))
        private set

    private var job: Job? = null

    init {
        activity.lifecycle.addObserver(object : DefaultLifecycleObserver {
            override fun onStart(owner: LifecycleOwner) {
                job?.cancel()
                job = activity.lifecycleScope.launch {
                    while (isActive) {
                        val now = withContext(Dispatchers.IO) { BuildStatus.current(activity) }
                        if (now != status) {
                            val old = status
                            status = now
                            onChange(old, now)
                        }
                        delay(POLL_MS)
                    }
                }
            }

            override fun onStop(owner: LifecycleOwner) {
                job?.cancel()
                job = null
            }
        })
    }

    /** The build running now, or null. */
    val running: BuildStatus.Status? get() = status?.takeIf { it.running }

    /** Reads again now, rather than at the next tick; after starting or cancelling one. */
    fun poke() {
        activity.lifecycleScope.launch {
            val now = withContext(Dispatchers.IO) { BuildStatus.current(activity) }
            if (now != status) {
                val old = status
                status = now
                onChange(old, now)
            }
        }
    }

    private companion object {
        const val POLL_MS = 250L
    }
}
