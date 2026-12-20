// SaveDir — the game's save directory, made safe before the game is given it.
//
// Where the saves are, and what needs doing to them, is the game's save
// profile (SaveProfile, the "cloud" section of its game.json). Two things are
// done, each because a game's own save path has a defect this port can reach
// only from outside the engine.
//
// 1. Stranded temps ("strandedTemps"). Silksong's DesktopPlatform.WriteSaveSlot
//    writes each save to a temp beside the real file and then renames it into
//    place:
//
//        string text = saveSlotPath + ".new";
//        try { File.WriteAllBytes(text, bytes); }
//        catch (Exception e) { Debug.LogException(e); }        // swallowed
//        try {
//            if (File.Exists(saveSlotPath))
//                File.Replace(text, saveSlotPath, backup + GetBackupNumber(...));
//            else File.Move(text, saveSlotPath);
//            successful = true;                                 // reports success
//        }
//
//    The write and the rename are in SEPARATE try blocks and a failed write
//    does not stop the rename. So whatever happens to be sitting at
//    `userN.dat.new` is promoted over the real save, and the save is reported
//    as having SUCCEEDED -- no SAVE_FAILED, nothing on screen, and nothing in
//    any log a user can send.
//
//    Verified on an AYN Thor (Android 13): a stale userN.dat.new owned by
//    another uid made WriteAllBytes fail with UnauthorizedAccessException, the
//    rename promoted the stale file regardless, and the slot came back as
//
//        SerializationException: The input stream is not a valid binary format.
//
//    with the real save shunted into userN.dat.bakN. The game had said nothing.
//    It also claims to clear these temps ("Temp file ... The file has been
//    deleted.") and does not, so a stranded temp poisons every later save of
//    that slot. Removing them before the game runs is the fix.
//
//    What this CANNOT fix is a temp created and only partly written inside a
//    single save -- a full disk does exactly that. Fixing that means rewriting
//    the game's method rather than preparing its directory.
//
// 2. Files the game cannot write ("adopt"). Cult of the Lamb writes every save
//    in place, truncating the existing file rather than replacing it, so the
//    FILE has to be writable by the game, not just the directory. A save
//    copied in from outside the app -- over adb, or with a file manager -- is
//    owned by another uid, typically readable and not writable, and every
//    later save of it fails with "Access to the path ... is denied". The game
//    logs that and says nothing on screen: the player keeps playing, and none
//    of it is kept. Seen on an AYN Thor (Android 13) with saves restored by
//    adb push. Such files are replaced by a copy the app owns, with the same
//    bytes and the same mtime -- the mtime matters, because cloud sync
//    compares it against the cloud's timestamp.
//
//    A game that replaces its saves by rename (Silksong) does not need this:
//    a rename cares about the directory and not about who owns the file, so
//    for it foreign files are only reported.

package dev.unitynative.launcher

import android.content.Context
import android.os.StatFs
import java.io.File

object SaveDir {

    /** Below this, a save is at real risk of being half-written. */
    private const val LOW_SPACE_MB = 256L

    private const val PROBE = ".unitynative-save-probe"

    /**
     * Where the game's persistentDataPath is.
     *
     * getExternalFilesDir is what Unity reports as Application.persistentDataPath
     * on this platform (per game: see GameActivity.getFilesDir), so this
     * resolves to the same directory the game works out for itself, without
     * either side having to know the other's convention. The fallback matches
     * the game's own behaviour when external storage is not mounted.
     */
    fun persistentDataPath(context: Context, game: Game = Games.current): File =
        Games.externalDir(context, game) ?: Games.internalDir(context, game)

    /**
     * Where the saves are. Shared with CloudSync so that the launcher has
     * exactly one idea of where saves live: a cloud pull writing to a
     * different directory than the one the game reads is a bug with no
     * symptom until somebody loses a save.
     */
    fun of(context: Context, profile: SaveProfile, game: Game = Games.current): File =
        File(persistentDataPath(context, game), profile.dir)

    /**
     * Everything worth doing to the save directory before the game opens it.
     *
     * Called on the launch path rather than at startup: this is the last
     * moment before the engine takes ownership of the directory, and it is
     * also the moment whose log lines are the ones attached to a report about
     * the session that follows.
     *
     * Never throws. A launcher that refuses to start the game because it could
     * not tidy a directory is worse than the bug it is tidying up after.
     */
    fun prepare(context: Context, game: Game = Games.current) {
        try {
            val profile = SaveProfile.of(game) ?: return
            // Hints for Steam's own rules may leave the folder to them; then
            // only the adopted folders below are this step's business.
            if (profile.dir.isEmpty()) {
                val root = persistentDataPath(context, game)
                for (name in profile.adopt) File(root, name).takeIf { it.isDirectory }?.let(::adopt)
                return
            }
            val dir = of(context, profile, game)
            if (!dir.isDirectory) {
                // The game may not create this itself -- Silksong's
                // WriteSaveSlot has no CreateDirectory, and only works because
                // JsonSharedData.Save happens to run first and makes it as a
                // side effect. That is an ordering accident, not a guarantee.
                if (dir.mkdirs()) {
                    LauncherLog.log("save dir: created ${dir.absolutePath}")
                } else {
                    LauncherLog.log(
                        "save dir: COULD NOT create ${dir.absolutePath} -- the game will not be able to save"
                    )
                    return
                }
            }
            sweepTemps(dir, profile)
            sweepOwnTemps(dir)
            val root = persistentDataPath(context, game)
            for (name in profile.adopt) File(root, name).takeIf { it.isDirectory }?.let(::adopt)
            probe(dir)
            reportSpace(dir)
            reportForeign(dir)
        } catch (t: Throwable) {
            LauncherLog.log("save dir: could not be prepared", t)
        }
    }

    /**
     * Deletes save temps left by a save that did not finish.
     *
     * Logged loudly rather than done quietly, because a stranded temp means
     * the LAST save failed and the user was never told. That is the single
     * most useful thing a report about saving can carry, so its name, size and
     * age go in the log even though the remedy is only to delete it.
     *
     * Deleting a file owned by another uid needs write permission on the
     * DIRECTORY and not on the file, so this works on the hand-copied temps
     * that cause the problem in the first place.
     */
    private fun sweepTemps(dir: File, profile: SaveProfile) {
        if (profile.strandedTemps.isEmpty()) return
        val temps = dir.listFiles { f -> f.isFile && profile.isStrandedTemp(f.name) }
        if (temps == null || temps.isEmpty()) return
        for (f in temps) {
            // Both read BEFORE the delete: File.length() on a file that is no
            // longer there is 0, and the size is most of why this line exists.
            val bytes = f.length()
            val ageMin = (System.currentTimeMillis() - f.lastModified()) / 60000L
            val gone = runCatching { f.delete() }.getOrDefault(false)
            LauncherLog.log(
                if (gone) {
                    "save dir: removed a stranded save temp ${f.name} ($bytes bytes, " +
                        "$ageMin min old) -- the previous save of that slot FAILED, and left " +
                        "behind a file the game would have promoted over the real save"
                } else {
                    "save dir: could NOT remove the stranded save temp ${f.name} " +
                        "($bytes bytes) -- the next save of that slot will overwrite " +
                        "the real save with it"
                }
            )
        }
    }

    /**
     * The launcher's own temporaries -- a cloud download's, an adoption's --
     * left by one that was interrupted. Dot-files, so nothing ever synced or
     * read them; removed so they do not pile up.
     */
    private fun sweepOwnTemps(dir: File) {
        dir.listFiles { f -> f.isFile && f.name.startsWith(".") && (f.name.endsWith(".part") || f.name.endsWith(".adopt")) }
            ?.forEach { runCatching { it.delete() } }
    }

    /**
     * Replaces every file in [dir] that this app does not own with a copy it does.
     *
     * Deleting or renaming over a file needs write permission on the
     * DIRECTORY and not on the file, so this works on exactly the files the
     * game cannot write. Through a temporary name, so an interrupted copy
     * never stands in for a save.
     */
    private fun adopt(dir: File) {
        val uid = android.system.Os.getuid()
        val foreign = dir.listFiles().orEmpty().filter { f ->
            f.isFile && runCatching { android.system.Os.stat(f.absolutePath).st_uid != uid }.getOrDefault(false)
        }
        for (f in foreign) {
            val tmp = File(dir, ".${f.name}.adopt")
            try {
                val mtime = f.lastModified()
                f.inputStream().use { i -> tmp.outputStream().use { o -> i.copyTo(o) } }
                if (!tmp.renameTo(f)) throw java.io.IOException("rename over ${f.name}")
                f.setLastModified(mtime)
                LauncherLog.log("save dir: took over ${dir.name}/${f.name}, which was copied in from outside the game")
            } catch (t: Throwable) {
                tmp.delete()
                LauncherLog.log(
                    "save dir: ${dir.name}/${f.name} belongs to another user and could not be taken over -- " +
                        "the game will not be able to save it",
                    t,
                )
            }
        }
    }

    /**
     * Whether the game will be able to write here at all, asked by writing.
     *
     * canWrite() answers from the mode bits, which are not the whole story on
     * a FUSE-backed volume, so the only reliable question is the real one.
     * Creating a NEW file is the right probe: that is what a save does, and it
     * succeeds even where the directory belongs to another uid, because it
     * needs the directory's write bit rather than the directory's owner.
     */
    private fun probe(dir: File) {
        val p = File(dir, PROBE)
        try {
            p.delete()
            if (!p.createNewFile()) throw java.io.IOException("createNewFile returned false")
        } catch (t: Throwable) {
            LauncherLog.log(
                "save dir: NOT WRITABLE (${dir.absolutePath}) -- the game will not be able to save",
                t
            )
            return
        } finally {
            runCatching { p.delete() }
        }
    }

    /**
     * Free space, and a warning when there is little.
     *
     * Worth a line in every log rather than only when it is low: a save that
     * runs out of space part way through is left half-written (and, by
     * Silksong, promoted over the real save), so "how full was the device" is
     * a question every save-related report has to answer and almost none of
     * them do.
     */
    private fun reportSpace(dir: File) {
        try {
            val freeMb = StatFs(dir.absolutePath).availableBytes / (1024L * 1024L)
            LauncherLog.log(
                if (freeMb < LOW_SPACE_MB) {
                    "save dir: only $freeMb MB free -- LOW. A save that runs out of space part " +
                        "way through is left half-written."
                } else {
                    "save dir: $freeMb MB free"
                }
            )
        } catch (t: Throwable) {
            LauncherLog.log("save dir: could not read free space", t)
        }
    }

    /**
     * Notes files that something other than the game put here, and that were
     * not taken over (see [adopt]).
     *
     * Not a fault on its own for a game that replaces its saves by rename: a
     * hand-copied save loads and saves perfectly well. It is logged because it
     * says how the directory came to be the way it is, which is worth knowing
     * when the next report arrives.
     */
    private fun reportForeign(dir: File) {
        try {
            val uid = android.system.Os.getuid()
            val foreign = dir.listFiles().orEmpty().filter { f ->
                runCatching { android.system.Os.stat(f.absolutePath).st_uid != uid }
                    .getOrDefault(false)
            }
            if (foreign.isEmpty()) return
            LauncherLog.log(
                "save dir: ${foreign.size} entr(ies) not owned by this app " +
                    "(${foreign.joinToString { it.name }}) -- copied in from outside the game"
            )
        } catch (t: Throwable) {
            LauncherLog.log("save dir: could not check ownership", t)
        }
    }
}
