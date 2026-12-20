package dev.unative.launcher

import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.io.RandomAccessFile

/**
 * One fix to a released engine library: at [offset] in [file], the bytes
 * [expect] become [replace]. Only for engine [version], the release whose
 * bytes these are; another release of the same line is left alone.
 * core/unity/engines/<line>.json "enginePatches", with a "why" saying what it fixes.
 */
data class EnginePatch(
    val version: String,
    val file: String,
    val offset: Long,
    /** Hex, as in the file. */
    val expect: String,
    val replace: String,
) {
    val expectBytes: ByteArray get() = hex(expect)
    val replaceBytes: ByteArray get() = hex(replace)

    companion object {
        private val KEYS = setOf("version", "file", "offset", "expect", "replace", "why")

        fun parse(line: String, o: JSONObject): EnginePatch {
            val unknown = o.keys().asSequence().toList() - KEYS
            if (unknown.isNotEmpty()) throw IOException("engine $line: unknown engine patch key(s) $unknown")
            if (o.optString("why").isBlank()) throw IOException("engine $line: an engine patch must say why")
            val expect = o.getString("expect").replace(" ", "").lowercase()
            val replace = o.getString("replace").replace(" ", "").lowercase()
            if (expect.length != replace.length || expect.isEmpty() || expect.length % 2 != 0 ||
                !(expect + replace).all { it in "0123456789abcdef" }
            ) {
                throw IOException("engine $line: an engine patch replaces as many bytes as it expects")
            }
            val offset = o.getString("offset").let { s ->
                if (s.startsWith("0x")) s.drop(2).toLong(16) else s.toLong()
            }
            return EnginePatch(o.getString("version"), o.getString("file"), offset, expect, replace)
        }

        internal fun hex(s: String): ByteArray =
            s.replace(" ", "").chunked(2).map { it.toInt(16).toByte() }.toByteArray()
    }
}

/**
 * Applies the engine line's [EnginePatch]es to the libraries the engine step
 * installed. The engine step reinstalls them from the downloaded module
 * whenever they differ in size and copies a fresh one on every build, so this
 * runs after it every time; a copy that already has the patch is left as is.
 * Bytes that are neither what the patch expects nor its replacement mean
 * another build of the library, and nothing is written.
 */
object EnginePatches {
    enum class Outcome { APPLIED, ALREADY, UNEXPECTED, MISSING }

    fun apply(engineVersion: String, libDir: File) {
        for (p in EngineProfile.of(engineVersion).enginePatches.filter { it.version == engineVersion }) {
            val where = "${p.file} at 0x${p.offset.toString(16)}"
            when (patch(p, File(libDir, p.file))) {
                Outcome.APPLIED -> LauncherLog.log("engine patch: $where applied")
                Outcome.ALREADY -> Unit
                Outcome.UNEXPECTED -> LauncherLog.log("engine patch: $where is not the expected bytes; left as is")
                Outcome.MISSING -> LauncherLog.log("engine patch: no ${p.file} installed to patch")
            }
        }
    }

    fun patch(p: EnginePatch, lib: File): Outcome {
        if (!lib.isFile || lib.length() < p.offset + p.expect.length / 2) return Outcome.MISSING
        val expect = p.expectBytes
        val replace = p.replaceBytes
        RandomAccessFile(lib, "rw").use { f ->
            val now = ByteArray(expect.size)
            f.seek(p.offset)
            f.readFully(now)
            return when {
                now.contentEquals(replace) -> Outcome.ALREADY
                now.contentEquals(expect) -> {
                    f.seek(p.offset)
                    f.write(replace)
                    f.fd.sync()
                    Outcome.APPLIED
                }
                else -> Outcome.UNEXPECTED
            }
        }
    }
}