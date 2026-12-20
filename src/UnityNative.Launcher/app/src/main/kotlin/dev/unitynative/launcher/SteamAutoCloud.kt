// SteamAutoCloud — a game's Steam Cloud saves, as Steam itself describes them.
//
// Most games sync with Steam Auto-Cloud, whose rules are part of the app's
// public info (PICS "ufs" -> "savefiles"): a root token, a path under it and
// a file pattern, e.g.
//
//     root WinAppDataLocalLow, path "Dodge Roll/Enter the Gungeon", pattern "*.save"
//
// Steam keeps each file under that spelling ("%WinAppDataLocalLow%Dodge
// Roll/Enter the Gungeon/SlotA.save"), on every platform. For a Unity game
// those roots are where Application.persistentDataPath lives on the desktop
// -- <root>/<company>/<product> -- and on Android persistentDataPath is the
// game's own folder (Games.externalDir), so the rest of the path is the save
// folder below it. That is enough to sync a game without game.json saying
// anything about its saves; a game that saves somewhere else (another root,
// or a folder named after the Steam account) needs a "cloud" section.

package dev.unitynative.launcher

import `in`.dragonbra.javasteam.steam.handlers.steamapps.PICSRequest
import `in`.dragonbra.javasteam.steam.handlers.steamapps.SteamApps
import `in`.dragonbra.javasteam.steam.steamclient.SteamClient
import `in`.dragonbra.javasteam.types.KeyValue
import java.io.IOException
import java.util.concurrent.TimeUnit

object SteamAutoCloud {

    /** One Auto-Cloud rule: files matching [pattern] in `<root>/<path>`. */
    data class Rule(val root: String, val path: String, val pattern: String, val platforms: List<String>)

    /**
     * How many of a root's leading path segments are Unity's own
     * persistentDataPath: `<company>/<product>`, and on Linux
     * `unity3d/<company>/<product>`.
     */
    private val PERSISTENT_DATA_ROOTS = mapOf(
        "WinAppDataLocalLow" to 2,
        "MacAppSupport" to 2,
        "LinuxXdgDataHome" to 3,
    )

    /** Steam path tokens that stand for the account: a folder the Android game cannot know. */
    private val ACCOUNT_TOKENS = Regex("""\{(64BitSteamID|Steam3AccountID)\}""", RegexOption.IGNORE_CASE)

    /** The app's Auto-Cloud rules, from its PICS info. Network: a signed-in [client]. */
    fun rules(client: SteamClient, appId: Int): List<Rule> {
        val ufs = SteamAppInfo.of(client, appId)["ufs"]["savefiles"]
        return ufs.children.map(::rule)
    }

    internal fun rule(kv: KeyValue): Rule = Rule(
        root = kv["root"].value.orEmpty(),
        path = kv["path"].value.orEmpty().replace('\\', '/').trim('/'),
        pattern = kv["pattern"].value.orEmpty().ifEmpty { "*" },
        platforms = kv["platforms"].children.mapNotNull { it.value?.lowercase() },
    )

    /**
     * The save profile [rules] describe, or why there is none. The rules
     * for a desktop root whose save folder sits under persistentDataPath
     * qualify; of those, the folder with the most rules wins, Windows first
     * (Steam stores files under the Windows spelling on every platform
     * unless a game has Windows-free rules), and its patterns are the files
     * that sync.
     */
    fun profile(rules: List<Rule>): Result<SaveProfile> {
        if (rules.isEmpty()) return Result.failure(IOException("Steam lists no Auto-Cloud saves for this game"))
        data class Folder(val root: String, val path: String, val dir: String)
        val usable = rules.mapNotNull { r ->
            val lead = PERSISTENT_DATA_ROOTS[r.root] ?: return@mapNotNull null
            val segments = r.path.split('/').filter { it.isNotEmpty() }
            if (segments.size < lead) return@mapNotNull null
            val dir = segments.drop(lead).joinToString("/").ifEmpty { "." }
            if (ACCOUNT_TOKENS.containsMatchIn(dir) || r.pattern.contains('/')) return@mapNotNull null
            Folder(r.root, segments.joinToString("/"), dir) to r
        }
        if (usable.isEmpty()) {
            return Result.failure(
                IOException(
                    "Steam's Auto-Cloud saves for this game are not in its persistentDataPath " +
                        rules.joinToString(prefix = "(", postfix = ")") { "${it.root}/${it.path}/${it.pattern}" },
                ),
            )
        }
        val windowsFirst = compareByDescending<Map.Entry<Folder, List<Rule>>> { e -> e.key.root == "WinAppDataLocalLow" }
            .thenByDescending { it.value.size }
        val (folder, chosen) = usable.groupBy({ it.first }, { it.second }).entries.sortedWith(windowsFirst).first()
        return Result.success(
            SaveProfile(
                dir = folder.dir,
                files = chosen.map { it.pattern }.distinct(),
                prune = emptyList(),
                strandedTemps = emptyList(),
                adopt = emptyList(),
                steam = SaveProfile.Steam(root = "%${folder.root}%${folder.path}/", folder = "", fallbackRoot = null),
                gog = null,
            ),
        )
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
