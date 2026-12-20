// UnityNativeApp — custom Application class for the Unity Native APK.
//
// Runs ONCE PER PROCESS at process startup, before any Activity is created.
// That is the only place either of the things below can go: both have to be in
// effect before anything else in the process runs.

package dev.unitynative.launcher

import android.app.Application
import android.content.Context
import android.os.Build

class UnityNativeApp : Application() {

    // Before any class in this app is loaded, which rules out onCreate.
    //
    // The APK links against com.unity3d.player.* and ships none of it: the
    // player classes are dexed on the device out of the module the app
    // downloads. GameActivity's superclass is one of the types that resolves
    // from there, so the dex has to be in the class loader before the
    // framework instantiates the activity. attachBaseContext is the first
    // point in the process where that is possible.
    override fun attachBaseContext(base: Context) {
        super.attachBaseContext(base)
        // Which game this process is for decides where its Unity dex is, so
        // before the injection below.
        Games.init(this)
        // The Unity engine lines (core/engines), which every build step asks.
        EngineProfile.init(assets)
        // Not in the porter: it never loads a player class, and the build it
        // runs may rewrite the very jar that would be injected.
        if (!isPorter()) UnityDex.inject(this)
    }

    private fun isPorter(): Boolean {
        val name = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            runCatching { getProcessName() }.getOrNull()
        } else {
            runCatching {
                java.io.File("/proc/self/cmdline").readBytes().takeWhile { it != 0.toByte() }
                    .toByteArray().toString(Charsets.UTF_8)
            }.getOrNull()
        }
        return name?.endsWith(BuildStatus.PROCESS_SUFFIX) == true
    }

    override fun onCreate() {
        super.onCreate()

        // First, so that everything below is recorded too. The log is written
        // to a file from here on, which is what makes it survivable enough to
        // be worth asking a user for. It also drains whatever
        // attachBaseContext logged above, which had nowhere to go yet.
        LauncherLog.attach(this)

        // Which process this is. The log is shared by all of them and every
        // session in it opens with the same two lines, so until now a header
        // could not be told from :launcher, :builder or the game -- and
        // "the game's process started and then nothing" was not a readable
        // fact. It is the first thing worth knowing about a launch that
        // failed. (Issue #24.)
        LauncherLog.log("process ${processTag()} started")

        // How the previous processes of this app ended, as the platform
        // recorded it: the reason a build process or the game vanished
        // without a word is only ever known after the fact, and this is the
        // first point after it. Off the main thread, which a game start is
        // waiting on.
        Thread({ Diagnostics.logExitReasons(this) }, "exit-reasons").start()

        // Before the engine's own handler, which cannot be installed until
        // GameActivity exists -- see installCrashHandler.
        installCrashHandler()

        // Before anything else, and in every process: JavaSteam's crypto
        // registers itself the first time it is touched, and on Android it
        // registers the wrong thing unless this has run first. See SteamCrypto.
        SteamCrypto.install()
    }

    /**
     * Uncaught exceptions, in every process, recorded before the process goes.
     *
     * GameActivity installs one of these too and it is not enough: that one
     * runs from the activity's onCreate, so it cannot see a failure that
     * happens BEFORE the activity exists. The framework instantiating
     * GameActivity is exactly such a moment -- its superclass comes from the
     * dex injected in attachBaseContext, so a missing or unloadable dex dies
     * here, with a ClassNotFoundException naming the class it could not find.
     *
     * That was invisible. Everything the game records -- game.log, errors.log,
     * the session.running marker -- is written from inside onCreate, so a
     * launch that never reached onCreate wrote nothing at all, and the report
     * said only that the game "did not start". See issue #24.
     *
     * Chained, never swallowed: the previous handler is what actually ends the
     * process, and an app that logs a crash and then carries on is worse than
     * one that crashes.
     */
    private fun installCrashHandler() {
        val previous = Thread.getDefaultUncaughtExceptionHandler()
        Thread.setDefaultUncaughtExceptionHandler { thread, error ->
            // Through LauncherLog because it appends and closes per line, so
            // the line is on disk before the process is taken away.
            runCatching {
                val stack = java.io.StringWriter()
                error.printStackTrace(java.io.PrintWriter(stack))
                LauncherLog.log(
                    "FATAL in ${processTag()} on thread ${thread.name}\n" +
                        stack.toString().take(MAX_STACK_CHARS),
                )
            }
            previous?.uncaughtException(thread, error)
        }
    }

    /** The process, named where the platform will say and numbered always. */
    private fun processTag(): String {
        val pid = android.os.Process.myPid()
        val name = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            runCatching { getProcessName() }.getOrNull()
        } else {
            null
        }
        return if (name != null) "$name (pid $pid)" else "pid $pid"
    }

    private companion object {
        /**
         * Enough for the frames that name the failure, not so much that one
         * crash fills the file a user is being asked to send.
         */
        const val MAX_STACK_CHARS = 4000
    }
}
