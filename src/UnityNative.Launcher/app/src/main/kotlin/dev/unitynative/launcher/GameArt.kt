// Cover, hero and logo art for a game, from Steam's CDN, and the loader that
// fetches and caches it.
//
// Keyed by the game's Steam app id (game.json stores.steam.appId), which is
// the only thing the CDN needs: the art is the same public images Steam's own
// library shows. Cached on disk by Coil, so a launcher opened offline still
// has its covers. A game with no Steam app id -- or none of its art cached
// while offline -- falls back to its own icon from the APK
// (assets/games/<id>/icon.png).

package dev.unitynative.launcher

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import coil3.ImageLoader
import coil3.disk.DiskCache
import coil3.memory.MemoryCache
import coil3.network.okhttp.OkHttpNetworkFetcherFactory
import coil3.request.crossfade
import okio.Path.Companion.toOkioPath
import java.util.concurrent.ConcurrentHashMap

enum class ArtKind(val file: String) {
    /** Portrait library capsule, 600x900 at 2x. */
    COVER("library_600x900_2x.jpg"),

    /** The wide library background. */
    HERO("library_hero.jpg"),

    /** The title logo, transparent PNG. */
    LOGO("logo.png"),
}

object GameArt {
    private const val CDN = "https://cdn.cloudflare.steamstatic.com/steam/apps"

    /** The CDN URL of [kind] for Steam app [appId]. */
    fun url(appId: Int, kind: ArtKind): String = "$CDN/$appId/${kind.file}"

    /** [game]'s art of [kind], or null when it is not on Steam and has none. */
    fun url(game: Game, kind: ArtKind): String? = game.steam?.appId?.takeIf { it > 0 }?.let { url(it, kind) }

    /** Where [game]'s own icon is in the APK. */
    fun iconAsset(game: Game): String = "${game.assetDir}/icon.png"

    private val icons = ConcurrentHashMap<String, Bitmap>()

    /** [game]'s icon from the APK, decoded once per process; null when it ships none. */
    fun icon(context: Context, game: Game): Bitmap? = icons[game.id] ?: runCatching {
        context.assets.open(iconAsset(game)).use { BitmapFactory.decodeStream(it) }
    }.getOrNull()?.also { icons[game.id] = it }

    @Volatile private var loader: ImageLoader? = null

    /**
     * The one image loader, with its network fetcher named explicitly: Coil
     * finds fetchers through java.util.ServiceLoader by default, and the
     * service files it reads are jar resources that the APK's hand-built
     * dex does not carry.
     */
    fun loader(context: Context): ImageLoader = loader ?: synchronized(this) {
        loader ?: ImageLoader.Builder(context.applicationContext)
            .components { add(OkHttpNetworkFetcherFactory(callFactory = { okhttp3.OkHttpClient() })) }
            .memoryCache { MemoryCache.Builder().maxSizePercent(context.applicationContext, 0.15).build() }
            .diskCache {
                DiskCache.Builder()
                    .directory(context.applicationContext.cacheDir.resolve("art").toOkioPath())
                    .maxSizeBytes(64L * 1024 * 1024)
                    .build()
            }
            .crossfade(true)
            .build()
            .also { loader = it }
    }
}
