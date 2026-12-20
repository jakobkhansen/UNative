// Achievements — a game's Steam achievements, as the device knows them.
//
// Steam keeps achievements as bits of "achievement block" stats: each block is
// a 32-bit stat, and an achievement is unlocked while its bit is set. The
// schema (names, text in every language, icons, which bit is which) comes with
// the account's stats from getUserStats; see AchievementSync.
//
// Everything lives in the game's internal storage ($UNATIVE_GAME_FILES, see
// Games.internalDir), in achievements/:
//
//   schema.json  the schema, as the launcher last read it from Steam.
//   steam.json   what Steam last said the account has: unlocks (with times),
//                resets, stat values. Names the account it is for.
//   local.json   what the game has unlocked on this device, written by the
//                game's own Steam API stand-in (core/steam, in any runtime)
//                as it plays: every achievement unlocked, with its time, and
//                every stat's value -- whole and atomically (a temporary name,
//                then a rename), and never by the launcher while the game may
//                be running. The launcher stamps it with the account before a
//                launch ([prepare]); the writer keeps that "account".
//   game.txt     what that stand-in starts from, written before every launch
//                ([writeGameFile]): the app, the callback packing of the
//                game's ABI, the account, and the schema with what Steam and
//                this device already have -- so a game sees its earlier
//                unlocks and does not earn them again.
//   global.json  the share of all players who have each achievement.
//   icons/       every icon, so the screens work offline.
//
// The queue of unlocks still to reach Steam is not a file of its own: it is
// whatever local.json has that steam.json does not ([pending]). Nothing can
// fall out of it between a write and a sync, and a sync that fails simply
// leaves it as it was.
//
// Resets: Steam keeps an achievement's unlock time after it is reset (by the
// player, support or a tool); only the bit is live. An unlock this device
// recorded before that reset is not pushed back, one earned again after it is.

package dev.unative.launcher

import android.content.Context
import `in`.dragonbra.javasteam.types.KeyValue
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.security.MessageDigest

object Achievements {

    enum class StatType { INT, FLOAT, AVGRATE }

    /** An achievement-linked progress bar: the stat, and the range it is shown over. */
    data class Progress(val stat: String, val min: Double, val max: Double)

    data class Def(
        val name: String,
        val block: Int,
        val bit: Int,
        /** Steam language name ("english", "german"...) to text. */
        val displayName: Map<String, String>,
        val description: Map<String, String>,
        val hidden: Boolean,
        val icon: String?,
        val iconGray: String?,
        val progress: Progress?,
    )

    data class StatDef(val id: Int, val name: String, val type: StatType, val default: Double)

    data class Schema(val appId: Int, val achievements: List<Def>, val stats: List<StatDef>) {
        val blocks: Set<Int> get() = achievements.mapTo(HashSet()) { it.block }
        fun def(name: String): Def? = achievements.firstOrNull { it.name == name }
        fun stat(name: String): StatDef? = stats.firstOrNull { it.name.equals(name, ignoreCase = true) }
    }

    /** Times are Unix seconds, as Steam keeps them. */
    data class SteamState(
        val account: String,
        val fetchedAt: Long,
        val unlocked: Map<String, Long>,
        val resets: Map<String, Long>,
        val stats: Map<String, Double>,
        /** Stat values Steam refused (failed its validation): not offered again. */
        val rejected: Map<String, Double> = emptyMap(),
    )

    data class LocalState(
        val account: String?,
        val unlocked: Map<String, Long>,
        val stats: Map<String, Double>,
    )

    // ── files ──────────────────────────────────────────────────────────

    fun dir(context: Context, game: Game): File = File(Games.internalDir(context, game), "achievements")
    fun iconDir(dir: File): File = File(dir, "icons")
    private fun schemaFile(dir: File) = File(dir, "schema.json")
    private fun steamFile(dir: File) = File(dir, "steam.json")
    private fun localFile(dir: File) = File(dir, "local.json")
    private fun globalFile(dir: File) = File(dir, "global.json")

    fun readSchema(dir: File): Schema? = read(schemaFile(dir), ::schemaFromJson)
    fun hasSchema(context: Context, game: Game): Boolean = schemaFile(dir(context, game)).isFile
    fun writeSchema(dir: File, schema: Schema) = write(schemaFile(dir), schemaToJson(schema))

    fun readSteam(dir: File): SteamState? = read(steamFile(dir), ::steamFromJson)
    fun writeSteam(dir: File, state: SteamState) = write(steamFile(dir), steamToJson(state))

    fun readLocal(dir: File): LocalState? = read(localFile(dir), ::localFromJson)

    fun readGlobal(dir: File): Map<String, Double> = read(globalFile(dir)) { o ->
        o.keys().asSequence().associateWith { o.getDouble(it) }
    }.orEmpty()

    fun globalAge(dir: File): Long = globalFile(dir).let { if (it.isFile) System.currentTimeMillis() - it.lastModified() else Long.MAX_VALUE }

    fun writeGlobal(dir: File, percents: Map<String, Double>) =
        write(globalFile(dir), JSONObject().apply { percents.forEach { (k, v) -> put(k, v) } })

    /** Steam's state, only if it is [account]'s. */
    fun steamFor(dir: File, account: String?): SteamState? =
        readSteam(dir)?.takeIf { account != null && it.account == account }

    /**
     * Before a launch of [game], signed in as [account] (null: signed out):
     * the unlocks it records go to that account ([prepare]), and it starts
     * from what Steam and this device have ([writeGameFile]). No network.
     */
    fun prepareGame(context: Context, game: Game, account: String?) {
        val appId = game.steam?.appId ?: return
        val dir = dir(context, game)
        prepare(dir, account)
        writeGameFile(dir, appId, callbackPack(game), account)
    }

    /**
     * How the game's Steamworks headers pack callback structs: 8 bytes on
     * Windows, 4 on Linux and macOS (VALVE_CALLBACK_PACK_LARGE / _SMALL). The
     * port runs the build of [game]'s Steam depot, so that platform's.
     */
    fun callbackPack(game: Game): Int = if (game.steam?.os == "windows") 8 else 4

    /**
     * Before a launch: local.json belongs to the account the game is about to
     * play as. Another account's is put aside (and given back when that one
     * signs in again); one with no account yet -- played signed out -- is
     * claimed. Signed out ([account] null), it is left as it is. No network.
     */
    fun prepare(dir: File, account: String?) {
        if (account == null) return
        val local = localFile(dir)
        val state = readLocal(dir)
        when {
            state == null -> {
                val kept = archiveFile(dir, account)
                if (kept.isFile) move(kept, local)
            }
            state.account == null -> write(local, localToJson(state.copy(account = account)))
            state.account != account -> {
                move(local, archiveFile(dir, state.account))
                val kept = archiveFile(dir, account)
                if (kept.isFile) move(kept, local)
            }
        }
    }

    /** Another account's local.json, kept aside. Named by a hash, not the account name. */
    private fun archiveFile(dir: File, account: String): File {
        val hash = MessageDigest.getInstance("SHA-256").digest(account.toByteArray())
            .take(8).joinToString("") { "%02x".format(it) }
        return File(dir, "local-$hash.json")
    }

    /** Writes game.txt for [appId] from what is on disk. See [gameFile]. */
    fun writeGameFile(dir: File, appId: Int, pack: Int, account: String?) {
        val local = readLocal(dir)?.takeIf { it.account == null || it.account == account }
        val text = gameFile(appId, pack, account, readSchema(dir), steamFor(dir, account), local)
        dir.mkdirs()
        val part = File(dir, "game.txt.part")
        part.writeText(text)
        move(part, File(dir, "game.txt"))
    }

    /**
     * game.txt, as core/steam/steam_core.cpp reads it: a header, then one
     * record per line with its fields split by tabs (none may hold a tab or a
     * line break):
     *
     *   unative-steam 1
     *   app <id> | pack <4|8> | account <name> | schema <0|1>
     *   a <name> <unlocked 0|1> <unix time> <hidden 0|1> <name text> <description> [<stat> <min> <max>]
     *   s <name> <i|f|a> <value>
     *
     * Unlocked is Steam's unlocks and this device's (less those Steam has
     * reset since); a stat is the higher of Steam's value and this device's.
     * Texts are English, the language the stand-in tells the game it is in.
     * Without a schema yet the game is taken at its word, and only this
     * device's own unlocks and stats are listed.
     */
    internal fun gameFile(
        appId: Int,
        pack: Int,
        account: String?,
        schema: Schema?,
        steam: SteamState?,
        local: LocalState?,
    ): String = buildString {
        fun field(s: String) = s.replace('\t', ' ').replace('\n', ' ').replace('\r', ' ')
        fun num(v: Double) = if (v == Math.floor(v) && Math.abs(v) < 1e15) v.toLong().toString() else v.toString()
        fun line(vararg fields: String) = append(fields.joinToString("\t") { field(it) }).append('\n')
        line("unative-steam", "1")
        line("app", appId.toString())
        line("pack", pack.toString())
        line("account", account.orEmpty())
        line("schema", if (schema != null) "1" else "0")
        if (schema == null) {
            for ((name, time) in local?.unlocked.orEmpty()) line("a", name, "1", time.toString(), "0", "", "")
            for ((name, value) in local?.stats.orEmpty()) line("s", name, if (value == Math.floor(value)) "i" else "f", num(value))
            return@buildString
        }
        val mine = local?.unlocked.orEmpty().filter { (name, time) -> steam?.resets?.get(name)?.let { time <= it } != true }
        for (d in schema.achievements) {
            val time = steam?.unlocked?.get(d.name) ?: mine[d.name]
            val p = d.progress
            line(
                "a", d.name, if (time != null) "1" else "0", (time ?: 0L).toString(), if (d.hidden) "1" else "0",
                text(d.displayName, "english"), text(d.description, "english"),
                p?.stat.orEmpty(), p?.let { num(it.min) }.orEmpty(), p?.let { num(it.max) }.orEmpty(),
            )
        }
        for (s in schema.stats) {
            val here = local?.stats?.entries?.firstOrNull { it.key.equals(s.name, ignoreCase = true) }?.value
            val value = listOfNotNull(steam?.stats?.get(s.name), here).maxOrNull() ?: s.default
            val type = when (s.type) { StatType.INT -> "i"; StatType.FLOAT -> "f"; StatType.AVGRATE -> "a" }
            line("s", s.name, type, num(value))
        }
    }

    private fun <T> read(file: File, parse: (JSONObject) -> T): T? = try {
        if (file.isFile) parse(JSONObject(file.readText())) else null
    } catch (t: Throwable) {
        LauncherLog.log("achievements: could not read ${file.name}: ${t.message}")
        null
    }

    private fun write(file: File, json: JSONObject) {
        file.parentFile?.mkdirs()
        val part = File(file.path + ".part")
        part.writeText(json.toString())
        move(part, file)
    }

    private fun move(from: File, to: File) {
        Files.move(from.toPath(), to.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING)
    }

    // ── from Steam ─────────────────────────────────────────────────────

    /**
     * The schema from getUserStats' KeyValues: { stats: { <id>: { name, type,
     * bits: { <n>: { name, bit, display: { name, desc, hidden, icon,
     * icon_gray }, progress } } } } }. Texts are either one string or one per
     * language; the single string is taken as English.
     */
    fun parseSchema(appId: Int, root: KeyValue): Schema {
        val achievements = ArrayList<Def>()
        val stats = ArrayList<StatDef>()
        val schemaStats = root["stats"]
        if (schemaStats == KeyValue.INVALID) return Schema(appId, emptyList(), emptyList())
        for (stat in schemaStats.children) {
            val id = stat.name?.toIntOrNull() ?: continue
            val bits = stat["bits"]
            val type = stat["type"].value.orEmpty().uppercase()
            if (bits != KeyValue.INVALID && bits.children.isNotEmpty() || type in BLOCK_TYPES) {
                for (entry in bits.children) {
                    val name = entry["name"].value?.takeIf { it.isNotEmpty() } ?: continue
                    val bit = entry["bit"].value?.toIntOrNull() ?: entry.name?.toIntOrNull() ?: continue
                    if (bit !in 0..31) continue
                    val display = entry["display"]
                    achievements += Def(
                        name = name,
                        block = id,
                        bit = bit,
                        displayName = texts(display["name"]),
                        description = texts(display["desc"]),
                        hidden = display["hidden"].value.let { it == "1" || it.equals("true", ignoreCase = true) },
                        icon = display["icon"].value?.takeIf { it.isNotEmpty() },
                        iconGray = (display["icon_gray"].value ?: display["icongray"].value)?.takeIf { it.isNotEmpty() },
                        progress = progressOf(entry["progress"]),
                    )
                }
            } else {
                val statType = when (type) {
                    "INT", "1" -> StatType.INT
                    "FLOAT", "2" -> StatType.FLOAT
                    "AVGRATE", "3" -> StatType.AVGRATE
                    else -> continue
                }
                val name = stat["name"].value?.takeIf { it.isNotEmpty() } ?: continue
                val default = (stat["default"].value ?: stat["Default"].value)?.toDoubleOrNull() ?: 0.0
                stats += StatDef(id, name, statType, default)
            }
        }
        achievements.sortWith(compareBy({ it.block }, { it.bit }))
        return Schema(appId, achievements, stats)
    }

    private val BLOCK_TYPES = setOf("ACHIEVEMENTS", "4", "STAT_TYPE_BITS")

    private fun texts(kv: KeyValue): Map<String, String> = when {
        kv == KeyValue.INVALID -> emptyMap()
        kv.children.isEmpty() -> kv.value?.takeIf { it.isNotEmpty() }?.let { mapOf("english" to it) }.orEmpty()
        else -> kv.children.mapNotNull { c -> c.name?.let { n -> c.value?.let { n to it } } }.toMap()
    }

    private fun progressOf(kv: KeyValue): Progress? {
        if (kv == KeyValue.INVALID) return null
        val value = kv["value"]
        if (value["operation"].value?.equals("statvalue", ignoreCase = true) != true) return null
        val stat = value["operand1"].value?.takeIf { it.isNotEmpty() } ?: return null
        val min = kv["min_val"].value?.toDoubleOrNull() ?: 0.0
        val max = kv["max_val"].value?.toDoubleOrNull() ?: return null
        return if (max > min) Progress(stat, min, max) else null
    }

    /**
     * What Steam says the account has, from getUserStats' stat values (stat
     * id to raw 32-bit value) and achievement blocks (block id to the unlock
     * time of each bit). Unlocked is the live bit, never the time alone.
     */
    fun steamState(
        schema: Schema,
        account: String,
        values: Map<Int, Int>,
        unlockTimes: Map<Int, List<Int>>,
        now: Long = System.currentTimeMillis(),
        rejected: Map<String, Double> = emptyMap(),
    ): SteamState {
        val unlocked = HashMap<String, Long>()
        val resets = HashMap<String, Long>()
        for (d in schema.achievements) {
            val live = (values[d.block] ?: 0) and (1 shl d.bit) != 0
            val time = unlockTimes[d.block]?.getOrNull(d.bit)?.toLong()?.and(0xFFFFFFFFL) ?: 0L
            if (live) unlocked[d.name] = time
            else if (time > 0) resets[d.name] = time
        }
        val stats = schema.stats.associate { s ->
            s.name to (values[s.id]?.let { decode(s.type, it) } ?: s.default)
        }
        return SteamState(account, now, unlocked, resets, stats, rejected)
    }

    // ── the queue ──────────────────────────────────────────────────────

    /**
     * Unlocks on this device that Steam does not have yet: [local]'s, when it
     * is [steam]'s account's (or no account's yet), for achievements in the
     * schema, minus those recorded before Steam reset them.
     */
    fun pending(schema: Schema, steam: SteamState, local: LocalState?): Map<String, Long> {
        if (local == null || (local.account != null && local.account != steam.account)) return emptyMap()
        return local.unlocked.filter { (name, time) ->
            name !in steam.unlocked && schema.def(name) != null && !(steam.resets[name]?.let { time <= it } ?: false)
        }
    }

    /**
     * Int and float stats this device has raised past Steam's value, and that
     * Steam has not refused. Only ever upward: the game started from the
     * higher of the two (game.txt), so a lower value here is an older one.
     */
    fun pendingStats(schema: Schema, steam: SteamState, local: LocalState?): Map<StatDef, Double> {
        if (local == null || (local.account != null && local.account != steam.account)) return emptyMap()
        val out = LinkedHashMap<StatDef, Double>()
        for ((name, value) in local.stats) {
            val def = schema.stat(name) ?: continue
            if (def.type == StatType.AVGRATE) continue
            if (value <= (steam.stats[def.name] ?: def.default) || steam.rejected[def.name] == value) continue
            out[def] = value
        }
        return out
    }

    /**
     * What to store: every achievement block as Steam has it now ([live], stat
     * id to raw value) with the [unlocks]' bits set, and the [stats]. A block
     * is sent whole, so its other bits are written as they already are.
     */
    fun storeValues(schema: Schema, live: Map<Int, Int>, unlocks: Collection<String>, stats: Map<StatDef, Double>): Map<Int, Int> {
        val out = LinkedHashMap<Int, Int>()
        for (name in unlocks) {
            val d = schema.def(name) ?: continue
            out[d.block] = (out[d.block] ?: live[d.block] ?: 0) or (1 shl d.bit)
        }
        for ((def, value) in stats) out[def.id] = encode(def.type, value)
        return out
    }

    private fun decode(type: StatType, raw: Int): Double =
        if (type == StatType.INT) raw.toDouble() else java.lang.Float.intBitsToFloat(raw).toDouble()

    private fun encode(type: StatType, value: Double): Int =
        if (type == StatType.INT) value.toLong().toInt() else java.lang.Float.floatToRawIntBits(value.toFloat())

    // ── for the screens ────────────────────────────────────────────────

    data class Entry(
        val def: Def,
        val unlocked: Boolean,
        /** Unix seconds; 0 when unknown. */
        val unlockedAt: Long,
        /** Unlocked on this device and not on Steam yet. */
        val waiting: Boolean,
        /** Current and maximum, for an achievement with a progress bar, while locked. */
        val progress: Pair<Double, Double>?,
        /** Share of players who have it, 0..100, if Steam publishes it. */
        val globalPercent: Double?,
    )

    data class View(val schema: Schema, val steam: SteamState?, val entries: List<Entry>) {
        val unlocked: Int get() = entries.count { it.unlocked }
        val waiting: Int get() = entries.count { it.waiting }
    }

    /** Everything the screens show for [game], from disk only. Null when its schema was never fetched. */
    fun view(context: Context, game: Game, account: String?): View? {
        val dir = dir(context, game)
        val schema = readSchema(dir) ?: return null
        return view(schema, steamFor(dir, account), readLocal(dir), readGlobal(dir), account)
    }

    fun view(schema: Schema, steam: SteamState?, local: LocalState?, global: Map<String, Double>, account: String?): View {
        val mine = local?.takeIf { it.account == null || it.account == account }
        val waiting = when {
            steam != null -> pending(schema, steam, mine)
            else -> mine?.unlocked.orEmpty()
        }
        val stats = HashMap<String, Double>().apply {
            steam?.stats?.let(::putAll)
            mine?.stats?.forEach { (k, v) -> schema.stat(k)?.let { put(it.name, maxOf(v, get(it.name) ?: v)) } }
        }
        val entries = schema.achievements.map { d ->
            val onSteam = steam?.unlocked?.get(d.name)
            val here = waiting[d.name]
            val unlocked = onSteam != null || here != null
            Entry(
                def = d,
                unlocked = unlocked,
                unlockedAt = onSteam?.takeIf { it > 0 } ?: here ?: 0L,
                waiting = onSteam == null && here != null,
                progress = d.progress?.takeIf { !unlocked }?.let { p ->
                    val v = stats[schema.stat(p.stat)?.name ?: p.stat] ?: return@let null
                    (v - p.min).coerceIn(0.0, p.max - p.min) to (p.max - p.min)
                },
                globalPercent = global[d.name],
            )
        }
        return View(schema, steam, entries)
    }

    /** [texts] in [language], else English, else any. */
    fun text(texts: Map<String, String>, language: String): String =
        texts[language]?.takeIf { it.isNotBlank() } ?: texts["english"]?.takeIf { it.isNotBlank() }
            ?: texts.values.firstOrNull { it.isNotBlank() }.orEmpty()

    /** Steam's name for the device's language. Steam's own list; English when it has none. */
    fun steamLanguage(locale: java.util.Locale = java.util.Locale.getDefault()): String {
        val lang = locale.language
        val tag = locale.toLanguageTag()
        return when {
            lang == "zh" -> if (locale.script == "Hant" || locale.country in setOf("TW", "HK", "MO")) "tchinese" else "schinese"
            lang == "pt" -> if (locale.country == "BR") "brazilian" else "portuguese"
            lang == "es" -> if (locale.country.isNotEmpty() && locale.country != "ES") "latam" else "spanish"
            else -> STEAM_LANGUAGES[lang] ?: STEAM_LANGUAGES[tag] ?: "english"
        }
    }

    private val STEAM_LANGUAGES = mapOf(
        "ar" to "arabic", "bg" to "bulgarian", "cs" to "czech", "da" to "danish", "de" to "german",
        "el" to "greek", "en" to "english", "fi" to "finnish", "fr" to "french", "hu" to "hungarian",
        "id" to "indonesian", "it" to "italian", "ja" to "japanese", "ko" to "koreana", "nb" to "norwegian",
        "no" to "norwegian", "nl" to "dutch", "pl" to "polish", "ro" to "romanian", "ru" to "russian",
        "sv" to "swedish", "th" to "thai", "tr" to "turkish", "uk" to "ukrainian", "vi" to "vietnamese",
    )

    /** The CDN URL of icon [file] of [appId]. */
    fun iconUrl(appId: Int, file: String): String =
        "https://cdn.akamai.steamstatic.com/steamcommunity/public/images/apps/$appId/$file"

    // ── JSON ───────────────────────────────────────────────────────────

    private fun schemaToJson(s: Schema) = JSONObject().apply {
        put("appId", s.appId)
        put("achievements", JSONArray().apply {
            for (d in s.achievements) put(JSONObject().apply {
                put("name", d.name); put("block", d.block); put("bit", d.bit)
                put("displayName", JSONObject(d.displayName)); put("description", JSONObject(d.description))
                put("hidden", d.hidden)
                d.icon?.let { put("icon", it) }
                d.iconGray?.let { put("iconGray", it) }
                d.progress?.let { p -> put("progress", JSONObject().put("stat", p.stat).put("min", p.min).put("max", p.max)) }
            })
        })
        put("stats", JSONArray().apply {
            for (st in s.stats) put(JSONObject().put("id", st.id).put("name", st.name).put("type", st.type.name).put("default", st.default))
        })
    }

    private fun schemaFromJson(o: JSONObject): Schema {
        val defs = o.getJSONArray("achievements").let { a ->
            (0 until a.length()).map { i ->
                val d = a.getJSONObject(i)
                Def(
                    name = d.getString("name"), block = d.getInt("block"), bit = d.getInt("bit"),
                    displayName = strings(d.optJSONObject("displayName")), description = strings(d.optJSONObject("description")),
                    hidden = d.optBoolean("hidden"), icon = d.optString("icon").takeIf { it.isNotEmpty() },
                    iconGray = d.optString("iconGray").takeIf { it.isNotEmpty() },
                    progress = d.optJSONObject("progress")?.let { Progress(it.getString("stat"), it.getDouble("min"), it.getDouble("max")) },
                )
            }
        }
        val stats = o.getJSONArray("stats").let { a ->
            (0 until a.length()).map { i ->
                val st = a.getJSONObject(i)
                StatDef(st.getInt("id"), st.getString("name"), StatType.valueOf(st.getString("type")), st.getDouble("default"))
            }
        }
        return Schema(o.getInt("appId"), defs, stats)
    }

    private fun steamToJson(s: SteamState) = JSONObject().apply {
        put("account", s.account); put("fetchedAt", s.fetchedAt)
        put("unlocked", JSONObject(s.unlocked)); put("resets", JSONObject(s.resets))
        put("stats", JSONObject(s.stats)); put("rejected", JSONObject(s.rejected))
    }

    private fun steamFromJson(o: JSONObject) = SteamState(
        account = o.getString("account"), fetchedAt = o.getLong("fetchedAt"),
        unlocked = longs(o.optJSONObject("unlocked")), resets = longs(o.optJSONObject("resets")),
        stats = doubles(o.optJSONObject("stats")), rejected = doubles(o.optJSONObject("rejected")),
    )

    private fun localToJson(s: LocalState) = JSONObject().apply {
        s.account?.let { put("account", it) }
        put("unlocked", JSONObject(s.unlocked)); put("stats", JSONObject(s.stats))
    }

    private fun localFromJson(o: JSONObject) = LocalState(
        account = o.optString("account").takeIf { it.isNotEmpty() },
        unlocked = longs(o.optJSONObject("unlocked")),
        stats = doubles(o.optJSONObject("stats")),
    )

    private fun strings(o: JSONObject?): Map<String, String> =
        o?.keys()?.asSequence()?.associateWith { o.getString(it) }.orEmpty()

    private fun longs(o: JSONObject?): Map<String, Long> =
        o?.keys()?.asSequence()?.associateWith { o.getLong(it) }.orEmpty()

    private fun doubles(o: JSONObject?): Map<String, Double> =
        o?.keys()?.asSequence()?.associateWith { o.getDouble(it) }.orEmpty()
}
