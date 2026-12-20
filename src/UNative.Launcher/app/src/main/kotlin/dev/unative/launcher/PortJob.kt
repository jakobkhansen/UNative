// PortJob -- the port itself: a game's recipe, step by step, with no screen.
//
// This was SetupActivity.run. It moved out when building moved into the
// background: the porting screen now only asks where the game's files are, and
// BuildService runs this in a process of its own (":porter") under a
// notification, so that the build lives on when the app is minimised, the
// screen turns off or the launcher is swiped away. Where it has got to is
// reported through [Progress], which the service turns into the notification
// and the status file the screens read (BuildStatus).
//
// It acts on Games.current, like everything under it. In the porter that is
// pinned to the game the service was started for (Games.pin), so a screen
// selecting another game half way through cannot change what is being built.
//
// The behaviour is run()'s, step for step. Each stage is skipped when its
// output is already present, so this is also the resume path: a run that was
// interrupted -- or cancelled -- picks up where it stopped rather than
// starting again. That is what makes it safe to put behind a single button.
//
// Grouped into the steps the user was told about: get the game, get the
// tools, build it. The internal stages are finer than that and several of them
// are interleaved by necessity -- the engine has to be unpacked before its
// classes can be dexed, for instance -- but the grouping is honest about which
// part of the job is running.

package dev.unative.launcher

import android.content.Context
import android.net.Uri
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.io.File
import java.io.IOException

class PortJob(
    private val context: Context,
    private val plan: Plan,
    private val report: (Progress) -> Unit,
) {

    /** Where the game's files come from, as the porting screen decided. */
    enum class Source {
        /**
         * Whatever is here: a copy or an unpack to finish, a chosen installer,
         * the files already in place -- or, with none of those, a download
         * from Steam with the saved sign-in. What Resume and Rebuild mean.
         */
        AUTO,

        /** Download from Steam, even over a copy of the game already here. */
        STEAM,

        /** Download the installer from GOG, then unpack it. */
        GOG,
    }

    /** Why a port cannot start; said to the user as it is. */
    class Refused(message: String) : IOException(message)

    /** Everything decided before the first step. See [plan]. */
    class Plan internal constructor(
        val source: Source,
        val download: TokenStore.Credentials?,
        val gog: Boolean,
        val unpackFrom: Uri?,
        val pendingCopy: Pair<File, File>?,
        val start: File,
        val staging: File,
        val copyTo: File?,
        /** Two when the game is already in the app, three when it has to be fetched first. */
        val stepCount: Int,
    )

    /** Where the run is: the numbered step, and what it is doing inside it. */
    data class Progress(
        val step: Int,
        val count: Int,
        val title: String,
        val sub: String,
        val fraction: Float,
        val detail: String,
    )

    private val unity = UnityFetcher.rootFor(context)
    private val tools = ToolchainFetcher.rootFor(context)
    private val out = Il2cppConverter.rootFor(context)
    private val pkgDir = pkgDir(context)
    private val engineDir = File(pkgDir, "lib/$ABI")
    private val stagingDir = stagingDir(context)
    private val assets = context.assets

    private var stepNumber = 0
    private var stepTitle = ""

    /**
     * Names the step that is now running.
     *
     * Three when the game has to be downloaded or copied into the app, two when
     * it is already there. The stages underneath are finer than this and are
     * reported as the sub-status, but the numbered step is what tells someone
     * how far through the job they are.
     */
    private fun setStep(number: Int, title: String) {
        stepNumber = number
        stepTitle = title
        if (title != loggedTitle) {
            loggedTitle = title
            loggedSub = ""
            LauncherLog.log("progress: step $number of ${plan.stepCount}: $title")
        }
        report(Progress(stepNumber, plan.stepCount, stepTitle, "", -1f, ""))
    }

    private fun busy(sub: String, fraction: Float, note: String) {
        lastFraction = fraction
        lastNote = note
        // Into the log as well as onto the screen: which stage of a step was
        // running is the first question about a port that stopped, and a
        // stage that has nothing else to say still says it started. Changes of
        // stage always; free-text notes without a fraction (status messages)
        // at most once a second, so a chatty one cannot flood the log.
        if (sub.isNotEmpty() && sub != loggedSub) {
            loggedSub = sub
            LauncherLog.log("progress: $stepTitle / $sub${if (note.isNotEmpty()) " ($note)" else ""}")
        } else if (fraction < 0f && note.isNotEmpty() && note != loggedNote) {
            val now = System.currentTimeMillis()
            if (now - loggedNoteAt >= 1_000L) {
                loggedNote = note
                loggedNoteAt = now
                LauncherLog.log("progress: $stepTitle${if (sub.isNotEmpty()) " / $sub" else ""}: $note")
            }
        }
        report(Progress(stepNumber, plan.stepCount, stepTitle, sub, fraction, note))
    }

    private var loggedTitle = ""
    private var loggedSub = ""
    private var loggedNote = ""
    private var loggedNoteAt = 0L
    private var lastFraction = -1f
    private var lastNote = ""

    /** Where the run is, for the heartbeat. */
    private fun where(): String = buildString {
        append(stepTitle)
        if (loggedSub.isNotEmpty()) append(" / ").append(loggedSub)
        if (lastFraction >= 0f) append(" ").append((lastFraction * 100).toInt()).append('%')
        if (lastNote.isNotEmpty()) append(" (").append(lastNote.take(120)).append(')')
    }

    /**
     * Every step, in order. Returns when the game is built; throws when it is
     * not, and CancellationException when it was cancelled. Must be called on
     * the main thread, as the screen used to: progress is reported from there.
     */
    suspend fun run() {
        val download = plan.download
        val gog = plan.gog
        val unpackFrom = plan.unpackFrom
        val pendingCopy = plan.pendingCopy
        val copyTo = plan.copyTo
        val staging = plan.staging
        val stepCount = plan.stepCount
        val toolsStep = stepCount - 1
        val buildStep = toolsStep + 1

        setStep(if (stepCount == 3) 1 else toolsStep, "Starting")
        LauncherLog.log("depot: ${plan.start}, data: ${PlayerImage.depotData(plan.start)}")
        LauncherLog.log(
            "port: plan: source ${plan.source.name.lowercase()}, steam download ${plan.download != null}, " +
                "gog ${plan.gog}, unpack ${plan.unpackFrom != null}, copy ${plan.pendingCopy != null || plan.copyTo != null}, " +
                "${plan.stepCount} steps; recipe ${Recipe.of(Games.current).joinToString(" → ")}",
        )
        var depot: File = plan.start
        try {
            // Before anything is touched. An install that reads its folder
            // in place is copied at its next build, and one without the
            // room for that must be told so while its build is still
            // whole -- not after it has been taken apart.
            if (copyTo != null && pendingCopy == null) {
                busy("checking free space", -1f, "")
                val problem = withContext(Dispatchers.IO) {
                    DepotCopy.problem(context, depot, Il2cppConverter.sourcesBytes(out))
                }
                if (problem != null) {
                    LauncherLog.log("copy: refused before starting: $problem")
                    throw IOException(problem)
                }
            }
            if (unpackFrom != null) {
                busy("checking the installer and free space", -1f, "")
                val problem = withContext(Dispatchers.IO) {
                    GogInstaller.problem(context, unpackFrom, Il2cppConverter.sourcesBytes(out))
                }
                if (problem != null) {
                    LauncherLog.log("gog: refused before starting: $problem")
                    throw IOException(problem)
                }
            }
            withContext(Dispatchers.IO) { BuildInstallation.invalidate(pkgDir) }
            // The game's recipe (game.json), step by step. Each step's code is
            // the same whichever game runs it; what a game varies is which steps
            // it has. See Recipe.
            val mods = Mods.dir(context)
            var building = false
            var ilPatches = Recipe.IlPatches(Games.current.id, emptyList(), false)
            for (step in Recipe.of(Games.current)) {
                if (step !in Recipe.TOOLS && step != Recipe.ACQUIRE && !building) {
                    building = true
                    setStep(buildStep, "Building ${Games.current.shortName}")
                }
                Diagnostics.step(context, step, ::where) {
                when (step) {
                Recipe.ACQUIRE -> {
                    // ── Step 1: the game ──────────────────────────────────────
                    if (download != null && !DepotFetcher.isPresent(depot)) {
                        setStep(1, "Downloading game files from Steam")
                        // GOG's build is not Steam's, and the download's resume
                        // keeps any file of the right size: start clean.
                        if (GogDepotFetcher.isFromGog(depot)) {
                            LauncherLog.log("depot: replacing the GOG download in $depot")
                            withContext(Dispatchers.IO) { BuildReset.removeGameFiles(context) }
                        }
                        DepotFetcher.download(download, depot, staging).collect { event ->
                            when (event) {
                                is DepotFetcher.Event.Progress ->
                                    busy("", event.fraction, "${event.bytes / 1024 / 1024} MB")
                                is DepotFetcher.Event.Status ->
                                    busy("", -1f, event.message)
                                DepotFetcher.Event.Done -> Unit
                            }
                        }
                        // New game files, quite possibly a new version: nothing
                        // built from the previous ones still counts.
                        withContext(Dispatchers.IO) { BuildReset.clearGameDerived(out) }
                    }
                    if (copyTo != null) {
                        setStep(1, "Copying the game files into the app")
                        // First, not after: nothing built from the old files
                        // counts once the copy is in, and the generated C++ is
                        // 1.4 GB the copy can use. The free-space check counted it.
                        withContext(Dispatchers.IO) { BuildReset.clearGameDerived(out) }
                        DepotCopy.run(context, depot)
                            .collect { busy(it.step, it.fraction, it.detail) }
                        depot = copyTo
                    }
                    var unpacking = unpackFrom
                    if (gog && Games.current.gogOrThrow.usesDepots) {
                        setStep(1, "Downloading the game from GOG")
                        // First, for the same reasons as the copy above.
                        withContext(Dispatchers.IO) { BuildReset.clearGameDerived(out) }
                        GogDepotFetcher.download(context, depot)
                            .collect { busy(it.step, it.fraction, it.detail) }
                    } else if (gog) {
                        setStep(1, "Downloading the game from GOG")
                        GogFetcher.download(context)
                            .collect { busy(it.step, it.fraction, it.detail) }
                        val installer = withContext(Dispatchers.IO) { GogFetcher.downloaded(context) }
                            ?: throw IOException("the download from GOG left no installer behind")
                        val uri = Uri.fromFile(installer)
                        // From here it is an installer like one the user picked,
                        // and remembered as one: a port stopped after this point
                        // unpacks it without downloading anything again.
                        withContext(Dispatchers.IO) { GogInstaller.choose(context, uri) }
                        busy("checking the installer and free space", -1f, "")
                        val problem = withContext(Dispatchers.IO) {
                            GogInstaller.problem(context, uri, Il2cppConverter.sourcesBytes(out))
                        }
                        if (problem != null) {
                            LauncherLog.log("gog: refused before unpacking: $problem")
                            throw IOException(problem)
                        }
                        unpacking = uri
                    }
                    if (unpacking != null) {
                        setStep(1, "Unpacking the GOG installer")
                        // First, for the same reasons as the copy above.
                        withContext(Dispatchers.IO) { BuildReset.clearGameDerived(out) }
                        GogInstaller.unpack(context, unpacking)
                            .collect { busy(it.step, it.fraction, it.detail) }
                    }

                }
                Recipe.ENGINE -> {
                    // ── Step 2: the supporting tools ──────────────────────────
                    setStep(toolsStep, "Downloading supporting tools")
                    // Which engine follows the game: the Unity version in its
                    // files, mapped to one that can be fetched and built with.
                    val gameUnity = withContext(Dispatchers.IO) { UnityFetcher.gameVersion(depot) }
                        ?: throw IOException(
                            "could not read which Unity version the game was made with from its globalgamemanagers",
                        )
                    val engineVersion = UnityFetcher.engineVersionFor(gameUnity)
                    LauncherLog.log("engine: the game is Unity $gameUnity; building with $engineVersion")
                    // A game or app update can move to another Unity engine, and
                    // every piece below finds the old one by a path that has not
                    // changed. So the old engine and what was built from it go
                    // first, once, before anything is fetched -- but only once the
                    // new one is known to exist, so a failed lookup costs nothing.
                    if (!UnityFetcher.isCurrent(unity, engineVersion)) {
                        busy("switching to Unity $engineVersion", -1f, "")
                        val engine = withContext(Dispatchers.IO) { UnityFetcher.resolve(engineVersion) }
                        LauncherLog.log(
                            "engine: ${UnityFetcher.stampedEngine(unity) ?: "unstamped"} -> ${engine.id}",
                        )
                        withContext(Dispatchers.IO) {
                            BuildReset.clearEngine(context, unity)
                            UnityFetcher.markCurrent(unity, engine)
                        }
                    }
                    if (!UnityFetcher.isPresent(unity, engineVersion)) {
                        val engine = withContext(Dispatchers.IO) { UnityFetcher.resolve(engineVersion) }
                        UnityFetcher.fetch(unity, engine).collect { busy(it.step, it.fraction, it.detail) }
                    }
                    // The player's Java classes arrive with the module as ordinary
                    // Java bytecode, which ART cannot load. Dexing them here is
                    // what lets the APK ship none of them; it takes a couple of
                    // seconds. Injection happens at process start, so this only
                    // has to be on disk before the game is launched.
                    if (!UnityDex.isBuilt(context, unity)) {
                        busy("preparing the engine", -1f, "")
                        withContext(Dispatchers.IO) { UnityDex.build(context, unity) }
                    }
                    // Unconditionally, because the fetch above is skipped once the
                    // module is on disk -- and the engine libraries are installed
                    // from it rather than being part of it. Anything that removes
                    // the installed copies without removing the 640 MB module (the
                    // reset in BuildReset, by design) would otherwise leave them
                    // gone for good, and the game dies at startup saying only that
                    // the hardware is unsupported. No-op when they are current.
                    stagingDir?.let { staged ->
                        withContext(Dispatchers.IO) { UnityFetcher.ensureEngineStaged(unity, staged) }
                    }
                    if (stagingDir?.listFiles()?.isNotEmpty() == true) {
                        busy("installing the engine", -1f, "")
                        withContext(Dispatchers.IO) { moveStaged(context) }
                    }
                    // The line's fixes to its own libraries, on the copies just installed.
                    withContext(Dispatchers.IO) { EnginePatches.apply(engineVersion, engineDir) }
                    // Most of Unity's module is for other players and other CPUs.
                    // Every build, because a module fetched by an older version of
                    // this app arrived whole; a pruned one costs a directory listing.
                    withContext(Dispatchers.IO) {
                        runCatching { UnityFetcher.prune(unity) }
                            .onFailure { LauncherLog.log("unity: could not prune the Android module", it) }
                    }
                    if (!ToolchainFetcher.isPresent(tools)) {
                        ToolchainFetcher.fetch(tools).collect { busy(it.step, it.fraction, it.detail) }
                    }
                    MonoRuntime.stage(context).collect { busy(it.step, it.fraction, it.detail) }

                    if (PlayerImage.depotData(depot) == null) {
                        throw IOException("the game's files are not on this device")
                    }
                    PlayerImage.wrongBuildProblem(depot)?.let { throw IOException(it) }

                }
                Recipe.INPUT_SYSTEM -> {
                    // Per build rather than with the engine: which release of the
                    // package is right is the game's to say, and a new version of
                    // the game can move it. What was compiled from another release
                    // is redone.
                    val inputSystemBefore = withContext(Dispatchers.IO) { UnityFetcher.installedInputSystem(unity) }
                    UnityFetcher.ensureInputSystem(unity, depot).collect { busy(it.step, it.fraction, it.detail) }
                    withContext(Dispatchers.IO) {
                        val now = UnityFetcher.installedInputSystem(unity)
                        if (inputSystemBefore != null && now != inputSystemBefore) {
                            LauncherLog.log("input system: changed release; recompiling and reconverting")
                            PackageCompiler.invalidate(out)
                            Il2cppConverter.invalidate(out)
                        }
                    }

                    if (!PackageCompiler.isPresent(out)) {
                        PackageCompiler.compile(unity, depot, context, out).collect { busy(it.step, it.fraction, it.detail) }
                    }
                }
                Recipe.SAFE_IO -> {
                    // Always rebuilt: these are ours and change with the app, and
                    // they are a few seconds to compile.
                    // Ordered before the patches deliberately, as an experiment
                    // turned permanent: see below.
                    PackageCompiler.compileIo(unity, depot, context, out, assets)
                        .collect { busy(it.step, it.fraction, it.detail) }
                }
                Recipe.PATCHES -> {
                    PackageCompiler.compilePatches(unity, depot, context, out, assets)
                        .collect { busy(it.step, it.fraction, it.detail) }
                }
                Recipe.MODS -> {
                    // The BepInEx shims, on the same terms and for the same
                    // reason: they are ours, they change with the app, and they
                    // have to be compiled against the user's own depot.
                    PackageCompiler.compileShims(unity, depot, context, out, assets)
                        .collect { busy(it.step, it.fraction, it.detail) }
                    withContext(Dispatchers.IO) { Mods.ensure(mods) }
                }
                Recipe.IL2CPP -> {
                    // The engine line's own IL fixes apply to every game on
                    // it; the game's join them when its recipe has the step.
                    val patches = ilPatches.withEngine(UnityFetcher.profile(unity).ilPatches).takeUnless { it.isEmpty }
                    if (!Il2cppConverter.isPresent(out) || Il2cppConverter.isStale(out, mods, assets, patches)) {
                        Il2cppConverter.convert(unity, depot, context, out, mods, assets, patches)
                            .collect { busy(it.step, it.fraction, it.detail) }
                    }
                }
                Recipe.NATIVE -> {
                    NativeBuild.build(unity, tools, out, assets, install = engineDir)
                        .collect { busy(it.step, it.fraction, it.detail) }
                }
                Recipe.ENGINE_PATCH_GAMEPAD_KEYS -> {
                    // The engine step has just installed a fresh copy of
                    // libunity.so, so this patches that copy and never one
                    // a running game has mapped.
                    val engine = File(engineDir, "libunity.so")
                    when (val outcome = withContext(Dispatchers.IO) { GamepadKeys.unbind(engine) }) {
                        GamepadKeys.Outcome.CLEARED ->
                            LauncherLog.log("libunity.so: gamepad buttons no longer press Shift, Alt or Pause")
                        GamepadKeys.Outcome.ALREADY_CLEAR -> Unit
                        else -> LauncherLog.log("libunity.so: key table ${outcome.name.lowercase()}, left as is; " +
                            "L1/R1/L2/R2/Select will also press Shift/Alt/Pause")
                    }
                }
                Recipe.IL_PATCHES -> {
                    // Applied inside the conversion, where the assemblies
                    // are staged; this only says whose.
                    ilPatches = Recipe.ilPatches(Games.current)
                }
                Recipe.FMOD_BRIDGE -> {
                    busy("Preparing audio", -1f, "")
                    withContext(Dispatchers.IO) {
                        FmodLibrary.stage(context, depot)
                        FmodLibrary.build(context, tools, out, engineDir)
                    }
                }
                Recipe.STEAM_STUB -> {
                    withContext(Dispatchers.IO) { SteamStub.install(context, engineDir) }
                }
                Recipe.NATIVE_LIBS -> {
                    withContext(Dispatchers.IO) { NativeLibraries.install(context, Games.current, engineDir) }
                }
                Recipe.PLAYER_IMAGE -> {
                    // Both of these are skipped when the image already matches
                    // what they would produce, which is every build where the
                    // conversion had nothing to do. Together they are a full
                    // re-copy of the depot's serialized data and a 55 MB zip.
                    if (PlayerImage.isCurrent(out, pkgDir, depot)) {
                        LauncherLog.log("player image is current; not rebuilding or repacking")
                    } else {
                        PlayerImage.build(unity, depot, context, out, assets, PlayerImage.contentRootFor(context))
                            .collect { busy(it.step, it.fraction, it.detail) }
                        busy("packing the player image", -1f, "")
                        withContext(Dispatchers.IO) {
                            PlayerImage.install(out, pkgDir, File(PlayerImage.contentRootFor(context)), depot)
                            PlayerImage.markCurrent(out, depot)
                            PlayerImage.dropExtractedManaged(context, unity)
                        }
                    }
                    // Always: the link is in internal storage, so it can go missing
                    // without anything about the image having changed. The game's
                    // process is left the same answer, so it can remake the link
                    // itself if it comes back and finds it gone.
                    withContext(Dispatchers.IO) { DepotLocation.relink(context, depot) }
                }
                Recipe.CONTENT_RETARGET -> {
                    PlayerImage.retargetContent(depot, context, out, assets)
                        .collect { busy(it.step, it.fraction, it.detail) }

                }
                Recipe.TOOLCHAIN -> {
                    // ── Step 2, for a game built with no Unity engine ──────────
                    setStep(toolsStep, "Downloading supporting tools")
                    if (!ToolchainFetcher.isPresent(tools)) {
                        ToolchainFetcher.fetch(tools).collect { busy(it.step, it.fraction, it.detail) }
                    }
                    MonoRuntime.stage(context).collect { busy(it.step, it.fraction, it.detail) }
                    if (PlayerImage.depotData(depot) == null) {
                        throw IOException("the game's files are not on this device")
                    }
                }
                Recipe.RECOMP_LIFT -> {
                    Recomp.lift(context, Games.current, depot, Recomp.root(context))
                        .collect { busy(it.step, it.fraction, it.detail) }
                }
                Recipe.RECOMP_BUILD -> {
                    Recomp.build(context, Games.current, tools, Recomp.root(context), pkgDir, depot)
                        .collect { busy(it.step, it.fraction, it.detail) }
                }
                }
                Unit
                }
            }

            // Last, and only on the way out of a run that got here: this
            // is what makes the build count as finished. withContext checks
            // for cancellation on the way in, so a run cancelled during the
            // last step never gets this far.
            withContext(Dispatchers.IO) {
                // Mods are woven in by the IL2CPP conversion; a native game has none.
                if (!Recomp.isNative(Games.current)) Mods.markInstalled(out)
                BuildInstallation.complete(pkgDir, BuildInstallation.signature(assets, UnityFetcher.buildKey(context)))
            }

            // What the build leaves behind and nothing reads again; see
            // BuildReset.clearIntermediates. After the build counts as
            // finished, so that failing here costs space and nothing else.
            busy("cleaning up", -1f, "")
            withContext(Dispatchers.IO) {
                runCatching { BuildReset.clearIntermediates(out) }
                    .onSuccess { LauncherLog.log("cleanup: freed ${it / 1024 / 1024} MB of build intermediates") }
                    .onFailure { LauncherLog.log("cleanup: could not delete the build intermediates", it) }
            }
        } catch (e: CancellationException) {
            LauncherLog.log("port: cancelled; starting again carries on from here")
            throw e
        } catch (t: Throwable) {
            LauncherLog.log("Setup failed", t)
            // A token Steam refuses is cleared, so the porting screen offers
            // "Sign in to Steam" rather than a download that will be refused
            // again. (GOG's sign-in clears itself: GogAuth.SignInNeeded.)
            if (download != null && signInExpired(t)) {
                TokenStore(context).clear()
                LauncherLog.log("Steam no longer accepts the saved sign-in; signed out")
            }
            throw t
        }
    }

    companion object {
        // Mirrors the layout Android installs, so the engine's own library
        // lookup can be pointed at it. GameActivity documents why.
        private const val ABI = "arm64"

        // <files>/pkg mirrors an installed package: lib/<abi> beside assets/.
        private fun pkgDir(context: Context) = File(Games.internalDir(context), "pkg")

        // Where a download leaves things for us to install.
        private fun stagingDir(context: Context): File? = Games.externalDir(context)?.let { File(it, "staging") }

        /** Whether [t] is, or was caused by, Steam refusing the saved sign-in. */
        fun signInExpired(t: Throwable): Boolean =
            generateSequence(t) { it.cause }.any { it is SteamSession.SignInExpired }

        /** The game's own files are on this device, however they got here. */
        fun haveGameFiles(context: Context): Boolean =
            DepotLocation.resolve(context)?.let(DepotLocation::usable) == true

        /**
         * Whether a port of the current game can start without a download:
         * the files are here, or a copy or unpack is ready to carry on from.
         * What lets Resume and Rebuild skip the porting screen.
         */
        fun haveSource(context: Context): Boolean =
            haveGameFiles(context) || DepotCopy.pending(context) != null || GogInstaller.source(context) != null

        /**
         * Decides what a port from [source] will do, before anything is
         * started, or says why it cannot. The porting screen asks this to
         * answer the user at once; the service asks again, because the
         * answer is the device's state at the moment the run begins.
         *
         * A download goes to the app's own directory and never to a folder the
         * user picked: the resume path deletes files it did not write (see
         * DepotFetcher.dropUnwritten), which is only ever safe somewhere
         * nothing else lives. A copy already on the device is built from the
         * app's own directory too, and copied there first when it was chosen
         * anywhere else -- or the copy that was interrupted is finished. An
         * installer from GOG is unpacked into the app's own directory as well,
         * and when one is chosen it is what the game is built from. One
         * downloaded from GOG first is unpacked the same way.
         */
        fun plan(context: Context, source: Source): Plan {
            val gog = source == Source.GOG
            val download: TokenStore.Credentials? = when {
                gog -> null
                // Steam was chosen just now, so it is downloaded even over a
                // copy of the game already here -- that copy is what the user
                // is replacing. An unfinished copy or unpack is not abandoned
                // for it, though: those screens offer no Steam button, so this
                // cannot be their answer.
                source == Source.STEAM && DepotCopy.pending(context) == null && GogInstaller.pending(context) == null ->
                    TokenStore(context).read() ?: throw Refused("Sign in to Steam to download the game.")
                else -> if (haveSource(context)) null else TokenStore(context).read()
            }
            val unpackFrom = if (download == null && !gog) GogInstaller.source(context) else null
            val gogDepots = gog && Games.current.gogOrThrow.usesDepots
            val unpackTo = when {
                gogDepots -> GogDepotFetcher.target(context)
                unpackFrom != null || gog -> GogInstaller.target(context)
                else -> null
            }
            val pendingCopy = if (unpackFrom == null && !gog) DepotCopy.pending(context) else null
            val start = when {
                download != null -> DepotLocation.downloadTarget(context)
                unpackFrom != null || gog -> unpackTo
                pendingCopy != null -> pendingCopy.first
                else -> DepotLocation.resolve(context)
            }
            val staging = Games.externalDir(context)?.let { File(it, "depot-staging") }
            if (staging == null) throw Refused("No external storage to work in.")
            if (start == null) {
                // Nothing to build from and nothing to download it with: the
                // porting screen is where that is answered.
                throw Refused(
                    if (DepotLocation.downloadTarget(context) == null) "No external storage to work in."
                    else "The game's files are not on this device. Choose where they come from first.",
                )
            }
            if (download == null && !gog && pendingCopy == null && unpackFrom == null && DepotFetcher.isInterrupted(start)) {
                LauncherLog.log("depot: the download into $start did not finish, and there is no sign-in to finish it")
                throw Refused("The download did not finish. Sign in to Steam to finish it.")
            }
            val copying = download == null && !gog && unpackFrom == null && DepotCopy.isNeeded(context, start)
            val copyTo = if (copying) DepotCopy.target(context, start) else null
            if (copying && copyTo == null) throw Refused("No external storage to work in.")
            return Plan(
                source = source,
                download = download,
                gog = gog,
                unpackFrom = unpackFrom,
                pendingCopy = pendingCopy,
                start = start,
                staging = staging,
                copyTo = copyTo,
                // Two steps when the game is already in the app, three when it
                // has to be downloaded, copied or unpacked there first.
                stepCount = if (download != null || copying || unpackFrom != null || gog) 3 else 2,
            )
        }

        /**
         * Moves what has been downloaded into where it gets used. Android will
         * not map code out of external storage, so the engine has to come
         * inside before anything can load it. This is the same move
         * GameActivity makes when the game starts, in the same layout, so
         * whichever happens first the other finds nothing to do.
         *
         * Each file goes through a temporary name, so an interrupted copy is never
         * left looking like a complete library.
         *
         * Everything staged is installed, with no attempt to decide that a copy
         * can be skipped. This used to skip when the sizes matched, which is not a
         * safe question -- see NativeBuild.installTo, where exactly that shipped a
         * stale engine -- and there is nothing to gain by asking it: a staged file
         * is deleted once it is in, so the only way to find one here is for it to
         * be new.
         */
        fun moveStaged(context: Context) {
            val src = stagingDir(context) ?: return
            val pkg = pkgDir(context)
            val engine = File(pkg, "lib/$ABI")
            for (f in src.listFiles().orEmpty()) {
                val name = f.name
                val dst = when {
                    name.endsWith(".so") -> File(engine, name)
                    name == "data.apk" -> File(pkg, "data.apk")
                    else -> continue
                }
                BuildInstallation.invalidate(pkg)
                dst.parentFile?.mkdirs()
                val tmp = File(dst.parentFile, "${dst.name}.part")
                f.inputStream().use { i -> tmp.outputStream().use { o -> i.copyTo(o, 1 shl 20) } }
                if (!tmp.renameTo(dst)) throw IOException("rename to $dst")
                if (name.endsWith(".so")) dst.setExecutable(true, true)
                f.delete()
                LauncherLog.log("Installed ${dst.name} (${dst.length()} bytes)")
            }
        }

        /** Something to move into place, left by a download: see [moveStaged]. */
        fun hasStaged(context: Context): Boolean = stagingDir(context)?.listFiles()?.isNotEmpty() == true
    }
}
