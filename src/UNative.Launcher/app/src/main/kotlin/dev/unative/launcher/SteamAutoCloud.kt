// SteamAutoCloud — a game's Steam Cloud saves, as Steam itself describes them.
//
// Steam Auto-Cloud is configured per app, and the configuration is part of the
// app's public info (PICS "ufs"):
//
//   savefiles      rules: a root token, a path under it and a file pattern,
//                  e.g. root WinAppDataLocalLow, path "Some Studio/Some Game",
//                  pattern "*.save"; the path may name the account
//                  ({Steam3AccountID}, {64BitSteamID});
//   rootoverrides  per-OS mappings of a rule's root to another root, with
//                  path transforms, for platforms that keep the files
//                  elsewhere.
//
// The desktop Steam client resolves those tokens to folders on its own OS and
// syncs what matches. There is no Steam client on Android, so this does that
// resolution for the one platform Steam does not know. For a Unity game the
// rules (or the Windows override of them) name the desktop
// persistentDataPath, <root>/<company>/<product>, and on Android
// persistentDataPath is the game's own folder (Games.externalDir), so the rest
// of the path is the save folder below it. The cloud copies keep the spelling
// Steam gave them: under the rule's own root when that root is already the
// desktop persistentDataPath, and otherwise read off the files already in the
// cloud (see SteamCloudLayout), with the rule's own spelling for a first
// upload.
//
// What no rule can say is how the game behaves on Android: a game that names
// its save folder after the Steam account on the desktop has no account to
// ask on Android, and keeps its saves wherever it falls back to. game.json's
// "cloud" section gives such hints (SaveProfile.isAuto).
//
// A game whose program runs natively (Recomp) is that desktop program, so its
// saves are where it keeps them on the OS it was built for: the rule's root on
// that OS -- the rule's own, or Steam's override for that OS -- resolved in
// the home directory the runtime gives it, in the game's folder.

package dev.unative.launcher

import `in`.dragonbra.javasteam.steam.handlers.steamapps.PICSRequest
import `in`.dragonbra.javasteam.steam.handlers.steamapps.SteamApps
import `in`.dragonbra.javasteam.steam.steamclient.SteamClient
import `in`.dragonbra.javasteam.types.KeyValue
import java.io.IOException
import java.util.concurrent.TimeUnit

object SteamAutoCloud {

    /** One Auto-Cloud rule: files matching [pattern] in `<root>/<path>`. */
    data class Rule(val root: String, val path: String, val pattern: String, val platforms: List<String>)

    /** One root override: on [os] (or, with [compare] `<>`, on every other OS), [root] is [useInstead], with [transforms] applied to the path. */
    data class Override(
        val root: String,
        val os: String,
        val useInstead: String,
        val transforms: List<Pair<String, String>>,
        val compare: String = "=",
    ) {
        /** Whether this override is the one Steam applies on [platform] (a game.json store os: linux, macos, windows). */
        fun appliesTo(platform: String): Boolean = os.equals(platform, ignoreCase = true) != (compare == "<>")
    }

    /**
     * How many of a root's leading path segments are Unity's own
     * persistentDataPath: `<company>/<product>`.
     */
    private val PERSISTENT_DATA_ROOTS = mapOf(
        "WinAppDataLocalLow" to 2,
        "MacAppSupport" to 2,
        "LinuxXdgDataHome" to 3,
    )

    /**
     * Where Steam's roots are for a program that runs natively (Recomp), per
     * the desktop OS it was built for: below the home directory the runtime
     * gives it ([Recomp.HOME], in the game's folder). The runtime sets only
     * HOME, so the XDG folders are their defaults.
     */
    private val NATIVE_HOMES = mapOf(
        "linux" to mapOf(
            "LinuxHome" to "",
            "LinuxXdgDataHome" to ".local/share",
            "LinuxXdgConfigHome" to ".config",
        ),
    )

    /** Steam's root tokens, as Steam spells them in cloud paths. */
    private val ROOTS = listOf(
        "GameInstall", "SteamCloudDocuments", "WinMyDocuments", "WinAppDataLocal", "WinAppDataLocalLow",
        "WinAppDataRoaming", "WinSavedGames", "MacHome", "MacAppSupport", "MacDocuments", "LinuxHome",
        "LinuxXdgDataHome", "LinuxXdgConfigHome",
    ).associateBy { it.lowercase() }

    /** Steam's account tokens, and what SteamCloudLayout calls them. */
    private val ACCOUNT_TOKENS = mapOf(
        "{steam3accountid}" to "{accountId}",
        "{64bitsteamid}" to "{steamId64}",
    )

    /** The app's Auto-Cloud rules and root overrides, from its PICS info. Network: a signed-in [client]. */
    fun rules(client: SteamClient, appId: Int): Pair<List<Rule>, List<Override>> {
        val ufs = SteamAppInfo.of(client, appId)["ufs"]
        return ufs["savefiles"].children.map(::rule) to ufs["rootoverrides"].children.map(::override)
    }

    internal fun rule(kv: KeyValue): Rule = Rule(
        root = canonicalRoot(kv["root"].value.orEmpty()),
        path = kv["path"].value.orEmpty().replace('\\', '/').trim('/'),
        pattern = kv["pattern"].value.orEmpty().ifEmpty { "*" },
        platforms = kv["platforms"].children.mapNotNull { it.value?.lowercase() },
    )

    internal fun override(kv: KeyValue): Override = Override(
        root = canonicalRoot(kv["root"].value.orEmpty()),
        os = kv["os"].value.orEmpty(),
        useInstead = canonicalRoot(kv["useinstead"].value.orEmpty()),
        transforms = kv["pathtransforms"].children.map {
            it["find"].value.orEmpty().trim('/') to it["replace"].value.orEmpty().trim('/')
        },
        compare = kv["oscompare"].value?.takeIf { it.isNotEmpty() } ?: "=",
    )

    private fun canonicalRoot(root: String): String = ROOTS[root.lowercase()] ?: root

    /**
     * The save profile [rules] describe, refined by the game's [hints] (its
     * "cloud" section without a Steam layout), or why there is none.
     *
     * For a Unity game, a rule qualifies when it, or its Windows override,
     * names a folder under the desktop persistentDataPath. For a program that
     * runs natively, built for [nativeOs], when its root on that OS -- its
     * own, or that OS's override -- is in the program's home (see
     * [NATIVE_HOMES]). Of the rules that qualify, the save folder with the
     * most wins, and its patterns are the files that sync.
     */
    fun profile(
        rules: List<Rule>,
        overrides: List<Override> = emptyList(),
        hints: SaveProfile? = null,
        nativeOs: String? = null,
    ): Result<SaveProfile> {
        if (rules.isEmpty()) return Result.failure(IOException("Steam lists no Auto-Cloud saves for this game"))
        if (nativeOs != null) return nativeProfile(rules, overrides, hints, nativeOs)

        val usable = rules.mapNotNull { r ->
            val windows = overrides.firstOrNull { it.root == r.root && it.os.equals("windows", ignoreCase = true) }
            val desktop = when {
                r.root in PERSISTENT_DATA_ROOTS -> r.root to r.path
                windows != null && windows.useInstead in PERSISTENT_DATA_ROOTS ->
                    windows.useInstead to transform(r.path, windows.transforms)
                else -> return@mapNotNull null
            }
            val lead = PERSISTENT_DATA_ROOTS.getValue(desktop.first)
            val segments = desktop.second.split('/').filter { it.isNotEmpty() }
            if (segments.size < lead || r.pattern.contains('/')) return@mapNotNull null
            val rest = segments.drop(lead).map(::accountToken)

            // Android's save folder: the rest of the path, unless the path
            // names the account -- then only the game can say (hints.dir).
            val named = rest.any { it in ACCOUNT_TOKENS.values }
            val dir = hints?.dir?.takeIf { it.isNotEmpty() }
                ?: if (named) return@mapNotNull null else rest.joinToString("/").ifEmpty { "." }

            val steam = if (desktop.first == r.root) {
                // The rule's own root is the desktop one: Steam keeps the files
                // under exactly that spelling. The account folder, if any, is
                // the part SteamCloudLayout fills in.
                val all = segments.map(::accountToken)
                val at = all.indexOfFirst { it in ACCOUNT_TOKENS.values }.let { if (it < 0) all.size else it }
                SaveProfile.Steam(
                    root = "%${r.root}%" + all.take(at).joinToString("/") + "/",
                    folder = all.drop(at).joinToString("/"),
                    fallbackRoot = null,
                )
            } else {
                // Another root, mapped per platform: which spelling the cloud
                // holds is read off its files, the rule's own for a first upload.
                SaveProfile.Steam(
                    root = null,
                    folder = r.path.split('/').filter { it.isNotEmpty() }.joinToString("/", transform = ::accountToken),
                    fallbackRoot = "%${r.root}%",
                )
            }
            Layout(dir, steam) to r
        }
        if (usable.isEmpty()) {
            val why = if (rules.any { r -> r.path.split('/').any { ACCOUNT_TOKENS.containsKey(it.lowercase()) } } && hints?.dir.isNullOrEmpty()) {
                "Steam keeps this game's saves in a folder named after the account; game.json \"cloud\" must say " +
                    "where the Android game keeps them (\"dir\")"
            } else {
                "Steam's Auto-Cloud saves for this game are not in its persistentDataPath"
            }
            return Result.failure(IOException("$why " + rules.joinToString(prefix = "(", postfix = ")") { "${it.root}/${it.path}/${it.pattern}" }))
        }
        return Result.success(chosen(usable, hints))
    }

    /**
     * [profile] for a program that runs natively: it keeps its saves where it
     * would on [os], the desktop OS it was built for, and the folder that is
     * on the device is relative to the game's folder, like persistentDataPath.
     */
    private fun nativeProfile(rules: List<Rule>, overrides: List<Override>, hints: SaveProfile?, os: String): Result<SaveProfile> {
        val homes = NATIVE_HOMES[os.lowercase()]
            ?: return Result.failure(IOException("Steam Auto-Cloud roots are not known here for a program built for $os"))
        val usable = rules.mapNotNull { r ->
            if (r.platforms.isNotEmpty() && r.platforms.none { it == "all" || it.equals(os, ignoreCase = true) }) {
                return@mapNotNull null
            }
            val mine = overrides.firstOrNull { it.root == r.root && it.appliesTo(os) }
            val home = homes[mine?.useInstead ?: r.root] ?: return@mapNotNull null
            if (r.pattern.contains('/')) return@mapNotNull null
            val path = (if (mine != null) transform(r.path, mine.transforms) else r.path)
                .split('/').filter { it.isNotEmpty() }.map(::accountToken)

            // A folder named after the account is one the desktop program asks
            // Steam for, which it cannot here: only the port can say (hints.dir).
            val dir = hints?.dir?.takeIf { it.isNotEmpty() }
                ?: if (path.any { it in ACCOUNT_TOKENS.values }) return@mapNotNull null
                else (listOf(Recomp.HOME, home) + path).filter { it.isNotEmpty() }.joinToString("/")

            val segments = r.path.split('/').filter { it.isNotEmpty() }.map(::accountToken)
            val steam = if (mine == null) {
                // The program's own root: Steam keeps the files under exactly that spelling.
                val at = segments.indexOfFirst { it in ACCOUNT_TOKENS.values }.let { if (it < 0) segments.size else it }
                SaveProfile.Steam(
                    root = "%${r.root}%" + segments.take(at).joinToString("") { "$it/" },
                    folder = segments.drop(at).joinToString("/"),
                    fallbackRoot = null,
                )
            } else {
                // Another OS's root, mapped to this one: which spelling the cloud
                // holds is read off its files, the rule's own for a first upload.
                SaveProfile.Steam(root = null, folder = segments.joinToString("/"), fallbackRoot = "%${r.root}%")
            }
            Layout(dir, steam) to r
        }
        if (usable.isEmpty()) {
            return Result.failure(
                IOException(
                    "none of Steam's Auto-Cloud saves for this game is in the home of a program built for $os " +
                        rules.joinToString(prefix = "(", postfix = ")") { "${it.root}/${it.path}/${it.pattern}" },
                ),
            )
        }
        return Result.success(chosen(usable, hints))
    }

    private data class Layout(val dir: String, val steam: SaveProfile.Steam)

    /** Of the [usable] rules, the save folder with the most; its patterns are the files that sync. */
    private fun chosen(usable: List<Pair<Layout, Rule>>, hints: SaveProfile?): SaveProfile {
        val (layout, chosen) = usable.groupBy({ it.first }, { it.second }).entries.maxBy { it.value.size }
        return SaveProfile(
            dir = layout.dir,
            files = hints?.files?.takeIf { it.isNotEmpty() } ?: chosen.map { it.pattern }.distinct(),
            prune = hints?.prune.orEmpty(),
            strandedTemps = hints?.strandedTemps.orEmpty(),
            adopt = hints?.adopt.orEmpty(),
            steam = layout.steam,
            gog = hints?.gog,
        )
    }

    private fun accountToken(segment: String): String = ACCOUNT_TOKENS[segment.lowercase()] ?: segment

    /** [path] with the first matching path transform applied (a prefix, by whole segments). */
    private fun transform(path: String, transforms: List<Pair<String, String>>): String {
        for ((find, replace) in transforms) {
            if (path.equals(find, ignoreCase = true)) return replace
            if (path.startsWith("$find/", ignoreCase = true)) return replace + path.substring(find.length)
        }
        return path
    }
}

/** A Steam app's public PICS info. */
object SteamAppInfo {
    private const val TIMEOUT_SECONDS = 30L

    fun of(client: SteamClient, appId: Int): KeyValue {
        val apps = client.getHandler(SteamApps::class.java) ?: throw IllegalStateException("SteamApps handler missing")
        val tokens = apps.picsGetAccessTokens(appId).toFuture().get(TIMEOUT_SECONDS, TimeUnit.SECONDS)
        val request = PICSRequest(appId, tokens.appTokens[appId] ?: 0L)
        val info = apps.picsGetProductInfo(listOf(request), emptyList<PICSRequest>())
            .toFuture().get(TIMEOUT_SECONDS, TimeUnit.SECONDS)
        if (!info.complete) throw IOException("incomplete app info from Steam")
        return info.results.firstNotNullOfOrNull { it.apps[appId] }?.keyValues
            ?: throw IOException("no app info for $appId from Steam")
    }
}
