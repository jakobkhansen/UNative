// The Home screen's search box and filter, as plain functions so they can be
// tested without a screen.

package dev.unitynative.launcher

/** The Home screen's filter chip, cycled in this order. */
enum class HomeFilter {
    ALL, READY, NOT_PORTED;

    fun next(): HomeFilter = entries[(ordinal + 1) % entries.size]
}

object GameSearch {

    /**
     * Lower case, with everything but letters and digits turned into single
     * spaces: "Hollow Knight: Silksong" and "hollow knight silksong" are the
     * same title to somebody typing with a gamepad.
     */
    fun normalize(s: String): String =
        s.lowercase().split(Regex("[^\\p{L}\\p{N}]+")).filter { it.isNotEmpty() }.joinToString(" ")

    /** Every word of [query] appears in the game's name or short name. A blank query matches all. */
    fun matches(game: Game, query: String): Boolean {
        val words = normalize(query).split(' ').filter { it.isNotEmpty() }
        if (words.isEmpty()) return true
        val haystack = normalize(game.name + " " + game.shortName)
        return words.all { it in haystack }
    }

    /**
     * The games to show for [query] and [filter], in their catalog order.
     * "Not ported" is everything without a finished build, a port in progress
     * included.
     */
    fun filter(games: List<Game>, query: String, filter: HomeFilter, state: (Game) -> GameState): List<Game> =
        games.filter { game ->
            matches(game, query) && when (filter) {
                HomeFilter.ALL -> true
                HomeFilter.READY -> state(game) == GameState.READY
                HomeFilter.NOT_PORTED -> state(game) != GameState.READY
            }
        }
}
