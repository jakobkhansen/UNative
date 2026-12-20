// GogDepotFetcher -- downloads a game from GOG's content system, as Galaxy does.
//
// For a game whose game.json names stores.gog.os. GOG sells most games for
// Windows and macOS through Galaxy's content system (and some for Linux only
// as an offline installer, which GogInstaller handles). This takes the same
// platform's build the Steam recipe ports, file by file, into the app's depot
// directory in the layout a Steam download leaves, so nothing downstream needs
// to know where the game came from.
//
// The protocol is Galaxy's "generation 2", as heroic-gogdl and GameNative
// implement it:
//
//   content-system.gog.com/products/<id>/os/<os>/builds?generation=2
//       public: the builds, newest first, each with a link to its meta
//   <meta link>                                    zlib-compressed JSON
//       the build: its depots (per product, language and bitness)
//   gog-cdn-fastly.gog.com/content-system/v2/meta/<aa>/<bb>/<manifest>
//       public: one depot's files, each a list of chunks (md5, compressedMd5,
//       sizes), and optionally a "small files container" that small files are
//       cut from (sfcRef: offset, size)
//   content-system.gog.com/products/<id>/secure_link?generation=2&_version=2&path=/
//       with the sign-in, and only for an owner: where the chunks are, as a
//       URL template and its parameters. A chunk is that template with
//       "/<aa>/<bb>/<compressedMd5>" added to the "path" parameter. The
//       parameters carry a token and an expiry, so they are asked for again
//       when the CDN starts refusing.
//
// A chunk is zlib-compressed and named by the MD5 of its compressed bytes,
// and the MD5 of what it inflates to is in the manifest too; both are checked.
// Each file arrives under a temporary name and is renamed only once every
// chunk is in and checked, so a file at its real name is whole -- which is
// all the resume needs: a file already there at its full size is not fetched
// again. A marker naming the build is in the depot while the download is
// unfinished; DepotLocation.usable refuses a depot that carries it, and a
// marker from another build means starting over rather than mixing two.
//
// DLC depots are left out: the base game's depots are the game, and the
// small per-DLC depots GOG publishes are its own bookkeeping.

package dev.unative.launcher

import android.content.Context
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.delay
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.channelFlow
import kotlinx.coroutines.flow.flowOn
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.Semaphore
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.sync.withPermit
import okhttp3.HttpUrl.Companion.toHttpUrlOrNull
import okhttp3.Request
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.io.RandomAccessFile
import java.security.MessageDigest
import java.util.concurrent.atomic.AtomicLong
import java.util.zip.DataFormatException
import java.util.zip.Inflater

object GogDepotFetcher {

    private const val CONTENT_SYSTEM = "https://content-system.gog.com"
    private const val CDN_META = "https://gog-cdn-fastly.gog.com/content-system/v2/meta"
    private const val MARKER = ".gog-downloading"
    /** The build a finished download left in the depot. */
    private const val DONE = ".gog-build"
    private const val STEP = "Downloading the game from GOG"

    /** Files fetched at once. Each is fetched a chunk at a time. */
    private const val PARALLEL_FILES = 6
    private const val CHUNK_ATTEMPTS = 5
    private const val HEADROOM = 256L shl 20
    private const val REPORT_EVERY = 8L shl 20

    // ── what GOG publishes ─────────────────────────────────────────────────

    data class Build(val buildId: String, val version: String, val metaUrl: String)

    data class DepotRef(
        val productId: String,
        val manifest: String,
        val size: Long,
        val languages: List<String>,
        val bitness: List<String>,
        val isGogDepot: Boolean,
    )

    data class Chunk(val md5: String, val compressedMd5: String, val size: Long, val compressedSize: Long)

    data class SfcRef(val offset: Long, val size: Long)

    data class DepotFile(val path: String, val chunks: List<Chunk>, val sfcRef: SfcRef?) {
        val size: Long get() = sfcRef?.size ?: chunks.sumOf { it.size }
    }

    data class DepotManifest(
        val productId: String,
        val files: List<DepotFile>,
        val directories: List<String>,
        /** The small files container's chunks, when the depot has one. */
        val smallFiles: List<Chunk>?,
    )

    /** The platform as GOG names it. */
    internal fun galaxyOs(os: String): String = when (os.lowercase()) {
        "macos", "osx", "mac" -> "osx"
        else -> os.lowercase()
    }

    /** The newest public generation-2 build, from the builds listing. */
    internal fun pickBuild(listing: JSONObject): Build? {
        val items = listing.optJSONArray("items") ?: return null
        for (i in 0 until items.length()) {
            val item = items.optJSONObject(i) ?: continue
            if (item.optInt("generation") != 2) continue
            if (!item.optBoolean("public", true)) continue
            // A named branch is a beta or a private one; null is the public build.
            val branch = item.opt("branch")
            if (branch != null && branch != JSONObject.NULL && branch.toString().isNotEmpty()) continue
            val link = item.optString("link")
            if (link.isEmpty()) continue
            return Build(item.opt("build_id")?.toString().orEmpty(), item.optString("version_name"), link)
        }
        return null
    }

    /**
     * The depots that make up [productId]'s game: its own (not a DLC's), not
     * GOG's bookkeeping, for every language or English, and 64-bit where GOG
     * distinguishes. English is preferred because it is what every build
     * has; the game's own language setting still decides what it shows.
     */
    internal fun pickDepots(meta: JSONObject, productId: String): List<DepotRef> {
        val array = meta.optJSONArray("depots") ?: return emptyList()
        val all = (0 until array.length()).mapNotNull { i ->
            val d = array.optJSONObject(i) ?: return@mapNotNull null
            DepotRef(
                productId = d.opt("productId")?.toString().orEmpty(),
                manifest = d.optString("manifest"),
                size = d.optLong("size"),
                languages = d.optJSONArray("languages").strings(),
                bitness = d.optJSONArray("osBitness").strings(),
                isGogDepot = d.optBoolean("isGogDepot", false),
            )
        }
        return all.filter { d ->
            d.productId == productId && !d.isGogDepot && d.manifest.isNotEmpty() &&
                (d.bitness.isEmpty() || "64" in d.bitness) &&
                (d.languages.isEmpty() || d.languages.any { it == "*" || it.lowercase().startsWith("en") })
        }
    }

    internal fun parseManifest(json: JSONObject, productId: String): DepotManifest {
        val depot = json.optJSONObject("depot") ?: throw IOException("the GOG depot manifest has no depot")
        val items = depot.optJSONArray("items") ?: JSONArray()
        val files = ArrayList<DepotFile>()
        val dirs = ArrayList<String>()
        for (i in 0 until items.length()) {
            val item = items.optJSONObject(i) ?: continue
            val path = safeRelative(item.optString("path"))
            when (item.optString("type")) {
                "DepotFile" -> files += DepotFile(
                    path,
                    chunks(item.optJSONArray("chunks")),
                    item.optJSONObject("sfcRef")?.let { SfcRef(it.optLong("offset"), it.optLong("size")) },
                )
                "DepotDirectory" -> dirs += path
                // Symbolic links: no Unity game this app ports has one, and an
                // app's external storage could not hold one anyway.
                else -> LauncherLog.log("gog: skipping ${item.optString("type")} $path")
            }
        }
        val sfc = depot.optJSONObject("smallFilesContainer")?.optJSONArray("chunks")?.let(::chunks)
        return DepotManifest(productId, files, dirs, sfc)
    }

    private fun chunks(array: JSONArray?): List<Chunk> {
        if (array == null) return emptyList()
        return (0 until array.length()).mapNotNull { i ->
            val c = array.optJSONObject(i) ?: return@mapNotNull null
            Chunk(c.optString("md5"), c.optString("compressedMd5"), c.optLong("size"), c.optLong("compressedSize"))
        }
    }

    /**
     * A manifest path, as a path under the depot. Windows builds use
     * backslashes. Nothing absolute and nothing that climbs out: the paths
     * come from the network and are written to.
     */
    internal fun safeRelative(raw: String): String {
        val path = raw.replace('\\', '/').trim('/')
        val parts = path.split('/')
        if (path.isEmpty() || parts.any { it.isEmpty() || it == "." || it == ".." } || raw.startsWith("/") ||
            Regex("^[A-Za-z]:").containsMatchIn(raw)
        ) {
            throw IOException("GOG's manifest names a file outside the game: \"$raw\"")
        }
        return path
    }

    /** "<aa>/<bb>/<hash>", where GOG keeps a thing named by [hash]. */
    internal fun galaxyPath(hash: String): String = "${hash.substring(0, 2)}/${hash.substring(2, 4)}/$hash"

    /** A secure-link endpoint's URL for the chunk named [compressedMd5]. */
    internal fun chunkUrl(endpoint: JSONObject, compressedMd5: String): String {
        val params = endpoint.optJSONObject("parameters") ?: JSONObject()
        var url = endpoint.optString("url_format")
        for (key in params.keys()) {
            var value = params.get(key).toString()
            if (key == "path") value += "/" + galaxyPath(compressedMd5)
            url = url.replace("{$key}", value)
        }
        return url
    }

    /** The endpoints of a secure link, best first. */
    internal fun endpoints(secureLink: JSONObject): List<JSONObject> {
        val urls = secureLink.optJSONArray("urls") ?: return emptyList()
        // In the order GOG gives them, which is the order Galaxy tries them.
        return (0 until urls.length()).mapNotNull { urls.optJSONObject(it) }
            .filter { it.optString("url_format").isNotEmpty() }
    }

    /** Inflates one chunk and checks both of its checksums. */
    internal fun unpackChunk(compressed: ByteArray, chunk: Chunk): ByteArray {
        val got = md5(compressed)
        if (!got.equals(chunk.compressedMd5, ignoreCase = true)) {
            throw IOException("chunk ${chunk.compressedMd5} arrived damaged (MD5 $got)")
        }
        val out = ByteArray(chunk.size.toInt())
        val inflater = Inflater()
        try {
            inflater.setInput(compressed)
            var n = 0
            while (n < out.size && !inflater.finished()) {
                val r = inflater.inflate(out, n, out.size - n)
                if (r == 0 && (inflater.needsInput() || inflater.needsDictionary())) break
                n += r
            }
            if (n != out.size || !inflater.finished()) {
                throw IOException("chunk ${chunk.compressedMd5} inflated to $n bytes, not ${chunk.size}")
            }
        } catch (e: DataFormatException) {
            throw IOException("chunk ${chunk.compressedMd5} is not valid zlib data: ${e.message}")
        } finally {
            inflater.end()
        }
        val plain = md5(out)
        if (!plain.equals(chunk.md5, ignoreCase = true)) {
            throw IOException("chunk ${chunk.compressedMd5} inflated to the wrong bytes (MD5 $plain, not ${chunk.md5})")
        }
        return out
    }

    /** GOG's meta files are zlib-compressed JSON; a few are plain. */
    internal fun decodeJson(bytes: ByteArray): JSONObject {
        val inflater = Inflater()
        val text = try {
            inflater.setInput(bytes)
            val out = java.io.ByteArrayOutputStream(bytes.size * 4)
            val buffer = ByteArray(1 shl 16)
            while (!inflater.finished()) {
                val n = inflater.inflate(buffer)
                if (n == 0 && (inflater.needsInput() || inflater.needsDictionary())) break
                out.write(buffer, 0, n)
            }
            if (inflater.finished()) out.toString(Charsets.UTF_8.name()) else String(bytes, Charsets.UTF_8)
        } catch (e: DataFormatException) {
            String(bytes, Charsets.UTF_8)
        } finally {
            inflater.end()
        }
        return JSONObject(text)
    }

    // ── where it goes ──────────────────────────────────────────────────────

    /** A depot directory a download into has not finished. */
    fun isUnfinished(depot: File): Boolean = File(depot, MARKER).isFile

    /**
     * Whether [depot] holds GOG's files, finished or not. Another store's
     * download must not resume over them: builds differ between stores, and
     * a resume that keeps files of the right size would mix the two.
     */
    fun isFromGog(depot: File): Boolean = isUnfinished(depot) || File(depot, DONE).isFile

    /** The unfinished download, if there is one. */
    fun pending(context: Context): File? = DepotLocation.appDirs(context).firstOrNull { isUnfinished(it) }

    /** Where the game goes: the unfinished download's depot, else where a download would. */
    fun target(context: Context): File? = pending(context) ?: DepotLocation.downloadTarget(context)

    // ── fetching ───────────────────────────────────────────────────────────

    /** Downloads the game into [depot], or finishes the download that was interrupted. */
    fun download(context: Context, depot: File): Flow<DepotCopy.Progress> = channelFlow {
        val game = Games.current
        val gog = game.gogOrThrow
        val os = galaxyOs(gog.os ?: throw IOException("${game.name} is not downloaded from GOG's content system"))
        val productId = gog.productId

        send(DepotCopy.Progress(STEP, -1f, "checking your GOG library"))
        if (!GogApi.owns(context, productId)) throw IOException("this GOG account does not own ${game.name}")

        send(DepotCopy.Progress(STEP, -1f, "finding the newest build"))
        val build = pickBuild(GogApi.getJson(context, "$CONTENT_SYSTEM/products/$productId/os/$os/builds?generation=2"))
            ?: throw IOException("GOG has no $os build of ${game.name} that this app can download")
        val meta = decodeJson(fetchPublic(build.metaUrl))
        val depots = pickDepots(meta, productId)
        if (depots.isEmpty()) throw IOException("GOG's $os build of ${game.name} has no depot this app can use")
        LauncherLog.log(
            "gog: build ${build.version} (${build.buildId}) for $os, depots " +
                depots.joinToString { "${it.manifest} ${it.languages}/${it.bitness.ifEmpty { listOf("any") }} ${it.size} bytes" },
        )
        val manifests = depots.map { d ->
            parseManifest(decodeJson(fetchPublic("$CDN_META/${galaxyPath(d.manifest)}")), d.productId)
        }

        // Resume only a download of this same build -- unfinished, or finished
        // and being checked again; anything else in the depot -- an older
        // build, another store's copy -- is replaced.
        val marker = File(depot, MARKER)
        val doneMarker = File(depot, DONE)
        fun names(f: File) = f.isFile && runCatching { f.readText().trim() }.getOrNull() == build.buildId
        val resuming = names(marker) || (!marker.exists() && names(doneMarker))
        val total = manifests.sumOf { m -> m.files.sumOf { it.size } }
        val missing = manifests.sumOf { m -> m.files.filterNot { resuming && isWhole(depot, it) }.sumOf { it.size } }
        val replaced = if (resuming || !depot.isDirectory) 0L else depot.walkTopDown().filter { it.isFile }.sumOf { it.length() }
        val free = generateSequence(depot) { it.parentFile }.first { it.exists() }.usableSpace + replaced
        if (free < missing + HEADROOM) {
            throw IOException(
                "not enough free space to download the game: ${gb(missing + HEADROOM)} GB needed, " +
                    "${gb(free)} GB free. Free some space and try again",
            )
        }
        if (!resuming) {
            send(DepotCopy.Progress(STEP, -1f, "making room"))
            // As GogInstaller and DepotCopy do: a copy anywhere else would win.
            BuildReset.removeGameFiles(context)
            if (depot.list()?.isNotEmpty() == true) throw IOException("could not delete the copy of the game already in $depot")
            if (!depot.isDirectory && !depot.mkdirs()) throw IOException("could not create $depot")
        }
        BuildInstallation.writeAtomic(marker, build.buildId)
        doneMarker.delete()
        LauncherLog.log(
            "gog: downloading ${manifests.sumOf { it.files.size }} files, ${missing / 1048576} of ${total / 1048576} MB " +
                "to go, into $depot${if (resuming) " (resuming)" else ""}",
        )

        val links = SecureLinks(context)
        val done = AtomicLong(total - missing)
        val reported = AtomicLong(0)
        val progress: (Long) -> Unit = { n ->
            val now = done.addAndGet(n)
            val last = reported.get()
            if (now - last >= REPORT_EVERY || now == total) {
                if (reported.compareAndSet(last, now)) {
                    trySend(DepotCopy.Progress(STEP, if (total > 0) now.toFloat() / total else -1f, ToolchainFetcher.mb(now, total)))
                }
            }
        }

        for (m in manifests) {
            for (dir in m.directories) File(depot, dir).mkdirs()
            val todo = m.files.filterNot { isWhole(depot, it) }
            val (small, rest) = todo.partition { it.sfcRef != null && m.smallFiles != null }
            if (small.isNotEmpty()) fetchSmallFiles(depot, m, small, links, progress)
            coroutineScope {
                val gate = Semaphore(PARALLEL_FILES)
                rest.map { f -> async(Dispatchers.IO) { gate.withPermit { fetchFile(depot, m.productId, f, links, progress) } } }
                    .awaitAll()
            }
        }

        if (PlayerImage.depotData(depot) == null) {
            throw IOException("GOG's files are in, but ${game.dataDir} is not among them")
        }
        DepotLocation.forget(context)
        BuildInstallation.writeAtomic(doneMarker, build.buildId)
        if (!marker.delete()) throw IOException("could not finish the download into $depot")
        LauncherLog.log("gog: finished; ${game.name} ${build.version} is in $depot")
        send(DepotCopy.Progress(STEP, 1f, "done"))
    }.flowOn(Dispatchers.IO)

    /** A file already at its real name and size: it was renamed there whole. */
    private fun isWhole(depot: File, f: DepotFile): Boolean {
        val file = File(depot, f.path)
        return file.isFile && file.length() == f.size
    }

    private suspend fun fetchFile(depot: File, productId: String, f: DepotFile, links: SecureLinks, progress: (Long) -> Unit) {
        val target = File(depot, f.path)
        target.parentFile?.mkdirs()
        val part = File(target.parentFile, "${target.name}.part")
        FileOutputStream(part).use { out ->
            for (chunk in f.chunks) {
                currentCoroutineContext().ensureActive()
                out.write(fetchChunk(productId, chunk, links))
                progress(chunk.size)
            }
            out.fd.sync()
        }
        if (part.length() != f.size) throw IOException("${f.path} came out ${part.length()} bytes, not ${f.size}")
        target.delete()
        if (!part.renameTo(target)) throw IOException("could not move ${f.path} into place")
    }

    /**
     * The depot's small files, cut from its container: one download instead
     * of a request per file, and the way Galaxy fetches them.
     */
    private suspend fun fetchSmallFiles(
        depot: File,
        m: DepotManifest,
        files: List<DepotFile>,
        links: SecureLinks,
        progress: (Long) -> Unit,
    ) {
        val container = File(depot, ".gog-small-files.part")
        try {
            FileOutputStream(container).use { out -> for (c in m.smallFiles.orEmpty()) out.write(fetchChunk(m.productId, c, links)) }
            RandomAccessFile(container, "r").use { raf ->
                for (f in files) {
                    currentCoroutineContext().ensureActive()
                    val ref = f.sfcRef ?: continue
                    if (ref.offset < 0 || ref.offset + ref.size > raf.length()) {
                        throw IOException("${f.path} is outside GOG's small files container")
                    }
                    val bytes = ByteArray(ref.size.toInt())
                    raf.seek(ref.offset)
                    raf.readFully(bytes)
                    // A small file is one chunk; its MD5 is that chunk's.
                    f.chunks.singleOrNull()?.let { c ->
                        if (!md5(bytes).equals(c.md5, ignoreCase = true)) throw IOException("${f.path} in GOG's small files container is damaged")
                    }
                    val target = File(depot, f.path)
                    target.parentFile?.mkdirs()
                    val part = File(target.parentFile, "${target.name}.part")
                    FileOutputStream(part).use { it.write(bytes) }
                    target.delete()
                    if (!part.renameTo(target)) throw IOException("could not move ${f.path} into place")
                    progress(ref.size)
                }
            }
        } finally {
            container.delete()
        }
    }

    private suspend fun fetchChunk(productId: String, chunk: Chunk, links: SecureLinks): ByteArray {
        var last: IOException? = null
        for (attempt in 1..CHUNK_ATTEMPTS) {
            currentCoroutineContext().ensureActive()
            val endpoints = links.get(productId)
            val endpoint = endpoints[(attempt - 1) % endpoints.size]
            val url = chunkUrl(endpoint, chunk.compressedMd5)
            if (url.toHttpUrlOrNull()?.isHttps != true) throw IOException("GOG offered a chunk over an unencrypted connection; refusing it")
            try {
                val bytes = GogAuth.http.newCall(Request.Builder().url(url).header("User-Agent", "GOG Galaxy").build())
                    .execute().use { response ->
                        if (response.code == 401 || response.code == 403) {
                            // The link has expired, or never covered this.
                            links.invalidate(productId, endpoints)
                            throw IOException("GOG's CDN refused chunk ${chunk.compressedMd5} (HTTP ${response.code})")
                        }
                        if (!response.isSuccessful) throw IOException("GOG's CDN answered HTTP ${response.code} for chunk ${chunk.compressedMd5}")
                        response.body?.bytes() ?: throw IOException("GOG's CDN sent nothing for chunk ${chunk.compressedMd5}")
                    }
                return unpackChunk(bytes, chunk)
            } catch (e: IOException) {
                // Not the URL: it holds the CDN token.
                last = e
                LauncherLog.log("gog: ${e.message}; attempt $attempt of $CHUNK_ATTEMPTS")
                if (attempt < CHUNK_ATTEMPTS) delay(1_000L * attempt)
            }
        }
        throw IOException("the download from GOG keeps failing (${last?.message}). Try again to continue it", last)
    }

    /** The secure links, one per product, fetched once and again when they stop working. */
    private class SecureLinks(private val context: Context) {
        private val lock = Mutex()
        private val links = HashMap<String, List<JSONObject>>()

        suspend fun get(productId: String): List<JSONObject> = lock.withLock {
            links[productId] ?: fetch(productId).also { links[productId] = it }
        }

        suspend fun invalidate(productId: String, stale: List<JSONObject>) = lock.withLock {
            if (links[productId] === stale) links.remove(productId)
        }

        private suspend fun fetch(productId: String): List<JSONObject> {
            val json = GogApi.getJson(
                context,
                "$CONTENT_SYSTEM/products/$productId/secure_link?generation=2&_version=2&path=/",
            )
            return endpoints(json).ifEmpty { throw IOException("GOG gave no place to download ${Games.current.name} from") }
        }
    }

    /** A public GOG CDN file: meta and manifests need no sign-in. */
    private fun fetchPublic(url: String): ByteArray {
        if (!GogApi.isTrustedGogUrl(url)) throw IOException("refusing to fetch GOG metadata from $url")
        GogAuth.http.newCall(Request.Builder().url(url).header("User-Agent", "GOG Galaxy").build()).execute().use { response ->
            if (!response.isSuccessful) throw IOException("GOG answered HTTP ${response.code} for $url")
            return response.body?.bytes() ?: throw IOException("GOG sent nothing for $url")
        }
    }

    private fun md5(bytes: ByteArray): String =
        MessageDigest.getInstance("MD5").digest(bytes).joinToString("") { "%02x".format(it) }

    private fun JSONArray?.strings(): List<String> =
        if (this == null) emptyList() else (0 until length()).map { optString(it) }

    private fun gb(bytes: Long) = String.format(java.util.Locale.US, "%.1f", bytes / 1073741824.0)
}
