// PlayerOptions — how a game's player image is assembled, from its game.json.
//
//   "player": { "graphicsApis": [21], "hdrMode": 2, "shaders": "metal",
//               "bundles": "StreamingAssets/Assets" }
//
// Every field is optional, and a game without the section is built exactly the
// way Silksong always has been: Vulkan only, the depot's own HDR setting, and
// shaders that already carry a Vulkan slice to extract.

package dev.unitynative.launcher

import java.io.IOException

data class PlayerOptions(
    /** BuildSettings' graphics API list, in order. 21 is Vulkan. */
    val graphicsApis: List<Int> = listOf(VULKAN),
    /** The HDR buffer format the player is told to use (2 = R11G11B10), or null to leave the game's. */
    val hdrMode: Int? = null,
    /**
     * What the depot's shaders are, when they have no Vulkan slice: "metal"
     * for a macOS build, whose shaders bundle-surgery recompiles to SPIR-V
     * with libshadertool. Null for a depot that already has Vulkan.
     */
    val shaders: String? = null,
    /**
     * A plain tree of AssetBundles the game loads by path, relative to the
     * data directory ("StreamingAssets/Assets"), in place of Addressables
     * content under StreamingAssets/aa. Every file in it is a bundle, with or
     * without an extension; content-retarget retargets it in place, and there
     * is no catalog to repoint -- the game is pointed at the depot instead
     * (UNITYNATIVE_STREAMING_ASSETS, from the shell).
     */
    val bundles: String? = null,
) {
    val metalShaders: Boolean get() = shaders == METAL

    /** The argument bundle-surgery's set-graphics-apis takes. */
    val graphicsApisArg: String get() = graphicsApis.joinToString(",")

    companion object {
        const val VULKAN = 21
        const val METAL = "metal"

        /** [game]'s options, checked: a typo here is a build that fails much later. */
        fun of(game: Game): PlayerOptions {
            val o = game.raw.optJSONObject("player") ?: return PlayerOptions()
            val apis = o.optJSONArray("graphicsApis")?.let { a ->
                (0 until a.length()).map {
                    a.optInt(it, -1).takeIf { id -> id >= 0 }
                        ?: throw IOException("${game.id}: player.graphicsApis must be a list of graphics API ids")
                }
            } ?: listOf(VULKAN)
            if (apis.isEmpty()) throw IOException("${game.id}: player.graphicsApis is empty")
            val hdr = if (o.has("hdrMode")) {
                o.optInt("hdrMode", -1).takeIf { it >= 0 }
                    ?: throw IOException("${game.id}: player.hdrMode must be a number")
            } else null
            val shaders = o.optString("shaders").takeIf { it.isNotEmpty() }
            if (shaders != null && shaders != METAL) {
                throw IOException("${game.id}: player.shaders \"$shaders\" is not one this app converts (\"$METAL\")")
            }
            val bundles = o.optString("bundles").trim('/').takeIf { it.isNotEmpty() }
            if (bundles != null && (bundles.split('/').any { it == ".." || it.isEmpty() } || bundles.startsWith("StreamingAssets/aa"))) {
                throw IOException("${game.id}: player.bundles must be a folder inside the data directory, other than StreamingAssets/aa")
            }
            return PlayerOptions(apis, hdr, shaders, bundles)
        }
    }
}
