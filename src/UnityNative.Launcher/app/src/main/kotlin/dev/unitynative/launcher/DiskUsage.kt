// How much room the games take, for the Settings screen's Storage section.

package dev.unitynative.launcher

import android.content.Context
import java.io.File
import java.io.IOException
import java.nio.file.FileVisitResult
import java.nio.file.Files
import java.nio.file.Path
import java.nio.file.SimpleFileVisitor
import java.nio.file.attribute.BasicFileAttributes

object DiskUsage {

    /**
     * The bytes under [dir], without following symbolic links: the content
     * link (files/aa) points into the depot, which would be counted twice.
     * Unreadable entries are skipped. Walks the tree; not on the main thread.
     */
    fun size(dir: File): Long {
        if (!dir.exists()) return 0
        var total = 0L
        try {
            Files.walkFileTree(dir.toPath(), object : SimpleFileVisitor<Path>() {
                override fun visitFile(file: Path, attrs: BasicFileAttributes): FileVisitResult {
                    if (attrs.isRegularFile) total += attrs.size()
                    return FileVisitResult.CONTINUE
                }

                override fun visitFileFailed(file: Path, exc: IOException): FileVisitResult = FileVisitResult.CONTINUE
            })
        } catch (e: IOException) {
            LauncherLog.log("disk usage: could not read $dir: ${e.message}")
        }
        return total
    }

    /** Everything that is [game]'s: its internal and external directories. */
    fun game(context: Context, game: Game): Long =
        size(Games.internalDir(context, game)) + (Games.externalDir(context, game)?.let(::size) ?: 0L)

    /**
     * What BuildReset.clearCache deletes, over every game: each game's Unity
     * module and compiled objects, and the shared toolchain.
     */
    fun cache(context: Context): Long =
        size(Toolchain.rootFor(context)) + Games.all().sumOf { g ->
            Games.externalDir(context, g)?.let { size(File(it, "unity")) + size(File(it, "build/obj")) } ?: 0L
        }

    /** "1.4 GB", "350 MB", "12 KB". */
    fun format(bytes: Long): String {
        val kb = 1024.0
        return when {
            bytes >= kb * kb * kb -> String.format("%.1f GB", bytes / (kb * kb * kb))
            bytes >= kb * kb -> String.format("%.0f MB", bytes / (kb * kb))
            else -> String.format("%.0f KB", bytes / kb)
        }
    }
}
