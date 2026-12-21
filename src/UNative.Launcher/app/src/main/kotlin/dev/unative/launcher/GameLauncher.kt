// GameLauncher -- starting a game, and the cloud saves around it.
//
// This was LauncherActivity's Play button. It is a class of its own now so that
// every way into a game takes the same path: A on the Home screen, Play on the
// game page and a home-screen shortcut (PlayShortcutActivity). The behaviour is
// LauncherActivity's, step for step, with one step in front of them:
//
//   0. a game being ported in the background is not started; its page is
//      opened instead, where the build's progress is (BuildStatus);
//   1. the installed build is checked, and a rebuild offered if it is stale;
//   2. a changed mods folder is offered as a rebuild, or played without;
//   3. the signed-in Steam account's DLC is refreshed, when the game uses it,
//      and its achievements fetched if it has never had them;
//   4. with cloud sync on, newer cloud saves are pulled first (a conflict asks,
//      and cancelling it cancels the launch);
//   5. the game's files are checked and relinked, the player classes repaired
//      if they cannot load, another game's process stopped, the settings
//      exported, the save directory prepared, DLC prepared -- and the game's
//      GameActivity started on top of the calling screen;
//   6. back from the game, with cloud sync on, the saves are pushed, and the
//      session's achievement unlocks sent (AchievementSync).
//
// It acts on Games.current, like everything under it: the caller selects the
// game first. Dialogs are the platform's AlertDialogs, as they always were;
// they are gamepad navigable and need no theme of ours.

package dev.unative.launcher

import android.app.AlertDialog
import android.content.Intent
import androidx.activity.ComponentActivity
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.lifecycleScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch
import kotlinx.coroutines.suspendCancellableCoroutine
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeoutOrNull
import java.io.File

class GameLauncher(
    private val activity: ComponentActivity,
    private val host: Host = object : Host {},
) {
    /** What the screen using this is told, beyond the state it can observe. */
    interface Host {
        /** A launch ended without starting the game (a dialog was declined, a check failed). */
        fun onLaunchAborted() {}

        /** The porting screen was opened to fix something -- or the game's page, to watch its build. */
        fun onHandedOff() {}
    }

    /** What is running right now, for the screen to show. */
    enum class Busy { PULL, PUSH, PREPARE, REPAIR }

    var busy: Busy? by mutableStateOf(null)
        private set

    /** Steam or GOG, whichever cloud saves sync with -- one at a time. See [CloudAccount]. */
    var account: CloudAccount? by mutableStateOf(CloudAccount.current(activity))
        private set

    /** The latest line of the log while something runs, for a status line under it. */
    var progress: String? by mutableStateOf(null)
        private set

    private val settings = SettingsStore(activity)

    // True between starting the game and the next onResume: only a return
    // from the game triggers the push, not any resume.
    private var returningFromGame = false

    // Overlapping cloud sessions on one account race each other, so there is
    // one cloud job at a time.
    private var cloudJob: Job? = null

    /** One player-class repair per screen. See [repairPlayerClasses]. */
    private var repairAttempted = false

    private val logListener = LauncherLog.Listener { line, _ ->
        activity.runOnUiThread { if (busy != null) progress = line }
    }

    init {
        LauncherLog.addListener(logListener)
        activity.lifecycle.addObserver(object : androidx.lifecycle.DefaultLifecycleObserver {
            override fun onDestroy(owner: androidx.lifecycle.LifecycleOwner) {
                LauncherLog.removeListener(logListener)
            }
        })
    }

    /**
     * Call from the screen's onResume. Re-reads the account -- a sign-in can
     * change on another screen -- and pushes the saves when this is the
     * return from the game. Returns whether it was.
     */
    fun onResume(): Boolean {
        account = CloudAccount.current(activity)
        if (!returningFromGame) return false
        returningFromGame = false
        maybeAutoPush()
        // The unlocks of the session just played. Offline, they wait for
        // AchievementSyncJob; see AchievementSync.
        val game = Games.current
        if (game.steam != null && account is CloudAccount.Steam) {
            AchievementSync.start(activity, game, "returned from the game", force = true)
        }
        return true
    }

    /** Whether the signed-in account holds the current game's saves. */
    fun canSync(game: Game = Games.current): Boolean = account?.syncs(game) == true

    // ── Cloud saves, by hand ───────────────────────────────────────────

    fun pull() {
        val c = account ?: return LauncherLog.log("Pull: not logged in")
        runCloudJob(Busy.PULL) { pullFlow(c, source = "manual") }
    }

    fun push() {
        val c = account ?: return LauncherLog.log("Push: not logged in")
        runCloudJob(Busy.PUSH) { pushFlow(c) }
    }

    private fun maybeAutoPush() {
        val c = account ?: return
        if (!settings.syncsCloud) return
        if (!c.syncs(Games.current)) return
        LauncherLog.log("Cloud sync: uploading (returned from game)")
        runCloudJob(Busy.PUSH) { pushFlow(c) }
    }

    /**
     * Analyse, ask about a conflict, download. All or nothing: either
     * everything flagged is pulled or nothing is. False only when the user
     * cancelled an unresolved conflict, which the pre-launch pull takes as
     * "do not start the game".
     */
    private suspend fun pullFlow(c: CloudAccount, source: String): Boolean {
        try {
            LauncherLog.log("Analyzing cloud vs local saves ($source pull)…")
            val analysis = CloudSync.analyzePull(activity, c)

            if (analysis.toDownload.isEmpty() && analysis.conflicts.isEmpty()) {
                LauncherLog.log("Pull: nothing newer on cloud")
                return true
            }

            if (analysis.hasConflicts) {
                when (confirmConflictResolution(analysis.conflicts.map { it.localFile.name }, newerSide = "local")) {
                    ConflictChoice.KEEP_LOCAL -> {
                        LauncherLog.log("Conflict: keep local — pushing local saves over cloud")
                        pushLocalOverCloud(c)
                        return true
                    }
                    ConflictChoice.CANCEL -> {
                        LauncherLog.log("Pull cancelled by user (local is newer for ${analysis.conflicts.size} file(s))")
                        return false
                    }
                    ConflictChoice.KEEP_REMOTE -> {
                        LauncherLog.log("Conflict: keep remote — overwriting local with cloud")
                    }
                }
                CloudSync.pullItems(activity, c, analysis.toDownload + analysis.conflicts).collect { }
            } else {
                CloudSync.pullItems(activity, c, analysis.toDownload).collect { }
            }
            return true
        } catch (t: Throwable) {
            LauncherLog.log("Pull failed: ${t.message ?: t.javaClass.simpleName}")
            android.util.Log.e("UNative.Cloud", "pull flow failed ($source)", t)
            signInLost(c, t)
            return true
        }
    }

    private suspend fun pushFlow(c: CloudAccount) {
        try {
            LauncherLog.log("Analyzing local vs cloud saves…")
            val analysis = CloudSync.analyzePush(activity, c)

            // Orphans count as work too: a delete-only push still has to run.
            if (analysis.toUpload.isEmpty() &&
                analysis.conflicts.isEmpty() &&
                analysis.toDelete.isEmpty()
            ) {
                LauncherLog.log("Push: nothing to do (all ${analysis.skipped.size} local file(s) already match cloud, no orphans)")
                return
            }

            if (analysis.hasConflicts) {
                when (confirmConflictResolution(analysis.conflicts.map { it.localFile.name }, newerSide = "cloud")) {
                    ConflictChoice.KEEP_REMOTE -> {
                        LauncherLog.log("Conflict: keep remote — pulling cloud saves over local")
                        pullCloudOverLocal(c)
                        return
                    }
                    ConflictChoice.CANCEL -> {
                        LauncherLog.log("Push cancelled by user (cloud is newer for ${analysis.conflicts.size} file(s))")
                        return
                    }
                    ConflictChoice.KEEP_LOCAL -> {
                        LauncherLog.log("Conflict: keep local — overwriting cloud with local")
                    }
                }
                CloudSync.pushItems(activity, c, analysis.all, toDelete = analysis.toDelete).collect { }
            } else {
                CloudSync.pushItems(activity, c, analysis.toUpload, toDelete = analysis.toDelete).collect { }
            }
        } catch (t: Throwable) {
            LauncherLog.log("Push failed: ${t.message ?: t.javaClass.simpleName}")
            android.util.Log.e("UNative.Cloud", "push flow failed", t)
            signInLost(c, t)
        }
    }

    /**
     * A cloud operation failed because the sign-in itself is gone: say so,
     * and sign out, rather than leaving an account that fails every sync.
     */
    private fun signInLost(failed: CloudAccount, t: Throwable) {
        if (!CloudAccount.isSignInLost(t)) return
        if (account != failed) return
        CloudAccount.signOut(activity, failed)
        account = null
        if (activity.isFinishing || activity.isDestroyed) return
        AlertDialog.Builder(activity)
            .setTitle(activity.getString(R.string.sign_in_expired_title, failed.label))
            .setMessage(activity.getString(R.string.sign_in_expired_message, failed.label))
            .setPositiveButton(android.R.string.ok, null)
            .show()
    }

    private enum class ConflictChoice { KEEP_LOCAL, KEEP_REMOTE, CANCEL }

    /**
     * Local and cloud have both changed since the last sync. Keep local
     * uploads this device's saves over the cloud's; keep remote downloads the
     * cloud's over this device's. Either way the whole set, never a mix.
     */
    private suspend fun confirmConflictResolution(
        conflictFiles: List<String>,
        newerSide: String,
    ): ConflictChoice = suspendCancellableCoroutine { cont ->
        fun finish(choice: ConflictChoice) {
            if (cont.isActive) cont.resumeWith(Result.success(choice))
        }
        val count = conflictFiles.size
        val msg = buildString {
            append("Your device and the cloud have both changed since the last sync ")
            append("(the $newerSide copy is newer).\n\n")
            append("Conflicting file(s):\n")
            for (name in conflictFiles.take(8)) append("• ").append(name).append('\n')
            if (count > 8) append("…and ").append(count - 8).append(" more\n")
            append("\nKeep local: upload this device's saves, replacing the cloud copy.\n")
            append("Keep remote: download the cloud saves, replacing this device's copy.")
        }
        AlertDialog.Builder(activity)
            .setTitle("Save conflict")
            .setMessage(msg)
            .setPositiveButton("Keep local") { _, _ -> finish(ConflictChoice.KEEP_LOCAL) }
            .setNegativeButton("Keep remote") { _, _ -> finish(ConflictChoice.KEEP_REMOTE) }
            .setNeutralButton("Cancel") { _, _ -> finish(ConflictChoice.CANCEL) }
            .setOnCancelListener { finish(ConflictChoice.CANCEL) }
            .show()
    }

    /** "Keep remote": the whole cloud set over local, no prompt. */
    private suspend fun pullCloudOverLocal(c: CloudAccount) {
        val analysis = CloudSync.analyzePull(activity, c)
        val items = analysis.toDownload + analysis.conflicts
        if (items.isEmpty()) {
            LauncherLog.log("Keep remote: nothing on cloud to pull")
            return
        }
        CloudSync.pullItems(activity, c, items).collect { }
    }

    /** "Keep local": the whole local set over the cloud, no prompt. */
    private suspend fun pushLocalOverCloud(c: CloudAccount) {
        val analysis = CloudSync.analyzePush(activity, c)
        if (analysis.all.isEmpty() && analysis.toDelete.isEmpty()) {
            LauncherLog.log("Keep local: nothing local to push")
            return
        }
        CloudSync.pushItems(activity, c, analysis.all, toDelete = analysis.toDelete).collect { }
    }

    /**
     * Runs [block] as the only cloud job, with [busy] set for its duration.
     * A second job while one runs is skipped: overlapping sessions on one
     * account race for the same connection. Returns whether it started.
     */
    private fun runCloudJob(kind: Busy, block: suspend () -> Unit): Boolean {
        if (cloudJob?.isActive == true) {
            LauncherLog.log("Cloud op already running — skipping")
            return false
        }
        busy = kind
        progress = null
        cloudJob = activity.lifecycleScope.launch {
            try {
                block()
            } finally {
                busy = null
                progress = null
            }
        }
        return true
    }

    // ── Launch ─────────────────────────────────────────────────────────

    private val buildSignature: String
        get() = BuildInstallation.signature(activity.assets, UnityFetcher.buildKey(activity))

    /** Play: the whole flow in the header, for Games.current. */
    fun play() {
        if (busy != null) {
            LauncherLog.log("Launch: busy with ${busy!!.name.lowercase()}, ignored")
            return
        }
        // A game being built is being rewritten: its page shows how far the
        // build has got, and is where Play appears when it is done.
        val game = Games.current
        if (BuildStatus.isBuilding(activity, game.id)) {
            LauncherLog.log("Launch: ${game.id} is being built; opening its page instead")
            if (activity !is GamePageActivity) {
                activity.startActivity(
                    Intent(activity, GamePageActivity::class.java).putExtra(GamePageActivity.EXTRA_GAME_ID, game.id),
                )
                host.onHandedOff()
            }
            return
        }
        account = CloudAccount.current(activity)
        if (!ensureBuildReady()) return
        // Before anything else: it changes what the player is about to run.
        if (modsNeedBuilding()) {
            askAboutMods()
            return
        }
        continueLaunch()
    }

    /**
     * Whether the mods folder has moved on from the build. The folder only,
     * never the switches: a toggle is applied at startup by the woven gate.
     */
    private fun modsNeedBuilding(): Boolean = try {
        // Mods are woven in by the IL2CPP conversion; a native game has none.
        !Recomp.isNative(Games.current) &&
            Mods.isStale(Mods.dir(activity), Il2cppConverter.rootFor(activity), activity.assets)
    } catch (t: Throwable) {
        LauncherLog.log("Could not check the mods folder: $t")
        false
    }

    /** The offer of a rebuild, not the decision: "Play anyway" plays. */
    private fun askAboutMods() {
        val found = try { Mods.all(Mods.dir(activity)).size } catch (t: Throwable) { 0 }
        val what = if (found == 1) "A mod has" else "Mods have"
        val outcome = Outcome()
        AlertDialog.Builder(activity)
            .setTitle("New mods detected")
            .setMessage(
                "$what been added, replaced or removed since the game was last built.\n\n" +
                    "Mods are compiled into the game, so applying the change means rebuilding. " +
                    "That takes several minutes — less than the first build, because only what " +
                    "actually changed is compiled again.\n\n" +
                    "Rebuild now, or play the build you already have?",
            )
            .setPositiveButton("Rebuild") { _, _ ->
                outcome.decided = true
                openSetup(SetupActivity.EXTRA_REBUILD)
            }
            .setNegativeButton("Play anyway") { _, _ ->
                outcome.decided = true
                continueLaunch()
            }
            .setCancelable(true)
            .setOnDismissListener { if (!outcome.decided) aborted() }
            .show()
    }

    /** Refresh DLC, fetch achievements the first time, pull with cloud sync on, then launch. See the header. */
    private fun continueLaunch() {
        val c = account
        val game = Games.current
        val dlcFor = (c as? CloudAccount.Steam)?.credentials?.takeIf { DlcOwnership.isUsedBy(game) }
        // The game starts from the schema (Achievements.prepareGame); without
        // one it cannot tell an achievement's name from a mistyped one.
        val firstAchievements = c is CloudAccount.Steam && game.steam != null &&
            !runCatching { Achievements.hasSchema(activity, game) }.getOrDefault(true)
        val pull = c != null && settings.syncsCloud && c.syncs(game)
        if (dlcFor == null && !firstAchievements && !pull) {
            launchGame()
            return
        }
        val started = runCloudJob(if (pull) Busy.PULL else Busy.PREPARE) {
            if (dlcFor != null) {
                withContext(Dispatchers.IO) { DlcOwnership.refresh(activity, game, dlcFor) }
            }
            if (firstAchievements) {
                // Short: the player is waiting, and offline the game copes without.
                withTimeoutOrNull(FIRST_ACHIEVEMENTS_MS) {
                    AchievementSync.sync(activity, game, "before the first launch", force = true)
                }
            }
            if (c == null || !pull) {
                launchGame()
                return@runCloudJob
            }
            LauncherLog.log("Pre-launch sync: pulling latest cloud saves…")
            if (pullFlow(c, source = "pre-launch")) {
                launchGame()
            } else {
                LauncherLog.log("Launch aborted — unresolved save conflict")
                aborted()
            }
        }
        if (!started) aborted()
    }

    private fun launchGame() {
        // The content is the depot's own files, read every run: a depot that
        // has gone is caught here, and the link remade in case it moved.
        val depot = DepotLocation.resolve(activity)?.takeIf { PlayerImage.depotData(it) != null }
        if (depot == null) {
            LauncherLog.log("Launch aborted: the game's files are not on this device")
            missingGameFiles()
            return
        }
        // A native game has no content link and no player classes: its
        // activity is told where the program is now, in case the depot moved.
        if (Recomp.isNative(Games.current)) {
            runCatching { Recomp.writeLaunch(activity, Games.current, depot, File(Games.internalDir(activity), "pkg")) }
                .onFailure { LauncherLog.log("could not write the launch file", it) }
            startGameActivity()
            return
        }
        runCatching { DepotLocation.relink(activity, depot) }
            .onFailure { LauncherLog.log("could not relink the content", it) }

        // The game's activity class comes from a dex built on the device; when
        // it cannot load, the game dies before logging anything. Asked here,
        // where it can still be fixed. See UnityDex.repair and issue #24.
        if (!UnityDex.playerClassesUsable(activity)) {
            repairPlayerClasses()
            return
        }
        startGameActivity()
    }

    /**
     * Starts the game with the checks made. Kept apart from [launchGame]: the
     * repair ends here, and going back through its check would repair again
     * in a loop.
     */
    private fun startGameActivity() {
        if (!ensureBuildReady()) return
        // One game per process: another game's -- or an older build's -- goes first.
        val stale = runCatching {
            GameProcess.mustStop(activity, Games.current, File(File(Games.internalDir(activity), "pkg"), ".built"))
        }.onFailure { LauncherLog.log("could not check the game process", it) }.getOrNull()
        if (stale != null) {
            busy = Busy.PREPARE
            activity.lifecycleScope.launch {
                val gone = withContext(Dispatchers.IO) { GameProcess.stop(activity, stale) }
                busy = null
                if (gone) {
                    startGameActivity()
                } else {
                    LauncherLog.log("Launch aborted: the previous game's process is still running")
                    aborted()
                }
            }
            return
        }
        try {
            val activityClass = if (Recomp.isNative(Games.current)) NATIVE_ACTIVITY_CLASS else UNITY_ACTIVITY_CLASS
            LauncherLog.log("Launching $activityClass")
            // On top of the calling screen, in the same task, so that leaving
            // the game comes back to it; the ":launcher" process outlives the
            // game's System.exit.
            val intent = Intent().apply {
                setClassName(activity.packageName, activityClass)
                putExtra(EXTRA_GAME, Games.current.id)
            }
            // The moment the game reads them, so the moment they cannot be stale.
            settings.exportForGame(activity)
            // The last moment before the engine owns the save directory. See SaveDir.
            SaveDir.prepare(activity)
            // Only ever the signed-in Steam account's DLC. See DlcOwnership.
            DlcOwnership.prepare(activity, Games.current, (account as? CloudAccount.Steam)?.credentials)
            // The unlocks the game records belong to the account it plays as,
            // and it starts from what Steam and this device have. See Achievements.prepareGame.
            runCatching {
                Achievements.prepareGame(activity, Games.current, (account as? CloudAccount.Steam)?.credentials?.accountName)
            }.onFailure { LauncherLog.log("achievements: could not prepare", it) }
            // The APK's Steam stand-in, which an app update may have changed. See SteamStub.
            if (Recipe.STEAM_STUB in Games.current.recipe) {
                runCatching { SteamStub.install(activity, File(Games.internalDir(activity), "pkg/lib/arm64")) }
                    .onFailure { LauncherLog.log("could not refresh the Steam stub", it) }
            }
            returningFromGame = true
            activity.startActivity(intent)
            // "Playing" on the account's Steam profile while it runs. See SteamPresence.
            SteamPresenceService.start(activity, Games.current)
        } catch (t: Throwable) {
            returningFromGame = false
            LauncherLog.log("Failed to launch game: ${t.message}")
            aborted()
        }
    }

    private fun ensureBuildReady(): Boolean {
        val ready = try {
            BuildInstallation.isReady(File(Games.internalDir(activity), "pkg"), buildSignature)
        } catch (e: java.io.IOException) {
            LauncherLog.log("Could not check the installed build", e)
            false
        }
        if (ready) return true
        LauncherLog.log("Launch held: the game installation is incomplete or out of date")
        val copying = DepotLocation.resolve(activity)?.let { DepotCopy.isNeeded(activity, it) } == true
        val outcome = Outcome()
        AlertDialog.Builder(activity)
            .setTitle("The game needs rebuilding")
            .setMessage(
                "A previous build did not finish, or the installed game needs updating for this app.\n\n" +
                    "Resume the build before playing. Completed conversion and compilation work " +
                    "will be reused, and your game files and saves are kept." +
                    if (copying) {
                        "\n\nThis rebuild also copies the game's files into the app, which needs " +
                            "free space for the whole game. The folder you chose is not changed, and " +
                            "afterwards you can delete it."
                    } else "",
            )
            .setPositiveButton("Resume build") { _, _ ->
                outcome.decided = true
                openSetup(SetupActivity.EXTRA_REBUILD)
            }
            .setNeutralButton("Change game files") { _, _ ->
                outcome.decided = true
                openSetup(SetupActivity.EXTRA_CHOOSE_SOURCE)
            }
            .setNegativeButton("Not now", null)
            .setOnDismissListener { if (!outcome.decided) aborted() }
            .show()
        return false
    }

    /** Rebuilds the player classes and launches, once per screen. */
    private fun repairPlayerClasses() {
        if (repairAttempted) {
            playerClassesBroken("The player classes could not be made loadable.")
            return
        }
        repairAttempted = true
        LauncherLog.log("Launch held: the player classes are not loadable")
        busy = Busy.REPAIR
        activity.lifecycleScope.launch {
            val problem = withContext(Dispatchers.IO) { UnityDex.repair(activity) }
            busy = null
            if (problem == null) {
                // Straight to the start, NOT back through launchGame.
                startGameActivity()
            } else {
                playerClassesBroken(problem)
            }
        }
    }

    private fun playerClassesBroken(problem: String) {
        val outcome = Outcome()
        AlertDialog.Builder(activity)
            .setTitle("The game cannot be started")
            .setMessage(
                "$problem\n\n" +
                    "The engine's Java classes are built on this device, and the game " +
                    "cannot open without them. Resetting the build will make them again. " +
                    "The game's files and your saves are not affected.",
            )
            .setPositiveButton("Reset the build") { _, _ ->
                outcome.decided = true
                openSetup(SetupActivity.EXTRA_RESET)
            }
            .setNegativeButton("Not now", null)
            .setOnDismissListener { if (!outcome.decided) aborted() }
            .show()
    }

    /** The depot has gone since the game was built. */
    private fun missingGameFiles() {
        val outcome = Outcome()
        val game = Games.current
        AlertDialog.Builder(activity)
            .setTitle("The game's files are missing")
            .setMessage(
                "${game.shortName} reads its content from the game's files every time it starts, and " +
                    "they are no longer on this device, so the game cannot start.\n\n" +
                    (if (game.steam != null) "Download them from Steam again, or choose a folder with them. "
                    else "Choose a folder with them again. ") + "The tools " +
                    "and the engine are still here, so this will not take as long as the " +
                    "first time.",
            )
            .setPositiveButton("Find the files") { _, _ ->
                outcome.decided = true
                openSetup(null)
            }
            .setNegativeButton("Not now", null)
            .setOnDismissListener { if (!outcome.decided) aborted() }
            .show()
    }

    private fun openSetup(extra: String?) {
        val intent = Intent(activity, SetupActivity::class.java)
        if (extra != null) intent.putExtra(extra, true)
        activity.startActivity(intent)
        host.onHandedOff()
    }

    private fun aborted() = host.onLaunchAborted()

    /** Whether a dialog's button was pressed, as opposed to it being dismissed. */
    private class Outcome { var decided = false }

    companion object {
        /** Which game GameActivity is for. Must match GameActivity.EXTRA_GAME. */
        const val EXTRA_GAME = "dev.unative.GAME"

        // dev.unative.shell.GameActivity owns the window and points the
        // engine's library lookup at app storage.
        private const val UNITY_ACTIVITY_CLASS = "dev.unative.shell.GameActivity"

        // dev.unative.shell.NativeGameActivity hosts a native game's libgame.so (Recomp).
        private const val NATIVE_ACTIVITY_CLASS = "dev.unative.shell.NativeGameActivity"

        /** How long a first launch waits for the game's achievements from Steam. */
        private const val FIRST_ACHIEVEMENTS_MS = 15_000L
    }
}
