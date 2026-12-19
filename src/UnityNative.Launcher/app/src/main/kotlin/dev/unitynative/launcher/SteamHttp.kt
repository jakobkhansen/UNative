// The HTTP client JavaSteam downloads depots with.
//
// Without one JavaSteam uses OkHttp's defaults, and those are what made depot
// downloads slow. Measured on an AYN Thor (2026-12-19), fetching sixteen
// ~850 KB Cult of the Lamb chunks in parallel from Valve's Stockholm caches:
// thirteen arrived in under 0.5 s and three took about 9 s. One request in
// five stalls on the server's side. With the default 10 s read timeout a stall
// holds one of the downloader's chunk workers for its whole length before the
// chunk is tried on the next server, so with 8 workers the depot came down at
// ~3 MB/s on a link that does 24 MB/s -- 0.8 x 0.4 s + 0.2 x 9 s is ~2 s per
// chunk.
//
// So for chunk requests only, a stall is given up on quickly: no bytes for
// CHUNK_STALL_SECONDS and the request fails, and JavaSteam moves the chunk to
// the next server, where it usually takes under half a second. A healthy
// chunk never goes that long without a byte. Everything else JavaSteam sends
// through this client (manifests, Web API calls) keeps OkHttp's defaults.
//
// OkHttp also allows only 5 requests in flight per host by default; the
// downloader asks for more than that against one server when the pool's
// rotation lands there, so the per-host limit is raised to match.

package dev.unitynative.launcher

import okhttp3.Dispatcher
import okhttp3.Interceptor
import okhttp3.OkHttpClient
import java.util.concurrent.TimeUnit

object SteamHttp {
    const val CHUNK_STALL_SECONDS = 3
    private const val CHUNK_CONNECT_SECONDS = 4

    private val CHUNK_PATH = Regex("/depot/\\d+/chunk/")

    val client: OkHttpClient by lazy {
        val dispatcher = Dispatcher().apply {
            maxRequests = 64
            maxRequestsPerHost = 32
        }
        OkHttpClient.Builder()
            .dispatcher(dispatcher)
            .addInterceptor(Interceptor { chain ->
                if (CHUNK_PATH.containsMatchIn(chain.request().url.encodedPath)) {
                    chain.withReadTimeout(CHUNK_STALL_SECONDS, TimeUnit.SECONDS)
                        .withConnectTimeout(CHUNK_CONNECT_SECONDS, TimeUnit.SECONDS)
                        .proceed(chain.request())
                } else {
                    chain.proceed(chain.request())
                }
            })
            .build()
    }
}
