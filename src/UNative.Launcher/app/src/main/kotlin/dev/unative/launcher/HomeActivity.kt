// HomeActivity -- the app's front door: every game, as a row of covers.
//
// Built for a handheld held in both hands. The D-pad (or stick) moves between
// the covers, and the focused one is lifted, titled and painted behind the
// whole screen. A plays it straight away -- through GameLauncher, the same path
// as the game page's Play -- or, for a game that is not ported yet, opens its
// page, where porting starts -- and so does A on a game being ported in the
// background, whose card carries a spinner and whose title line says how far
// the build has got (BuildStatus). Y opens the focused game's page, X opens
// Settings (its glyph sits on the cog, top right), and B leaves. Touch works too: a tap on a cover opens its page.
//
// Search and the filter sit top right, with Settings. Search narrows the row by
// name as you type; the filter cycles All / Ready / Not ported.

package dev.unative.launcher

import android.content.Intent
import android.os.Bundle
import androidx.activity.compose.BackHandler
import androidx.activity.compose.setContent
import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.Crossfade
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.expandHorizontally
import androidx.compose.animation.shrinkHorizontally
import androidx.compose.animation.togetherWith
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.interaction.collectIsFocusedAsState
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Check
import androidx.compose.material.icons.filled.List
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.Search
import androidx.compose.material.icons.filled.Settings
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.withFrameNanos
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.scale
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.platform.LocalSoftwareKeyboardController
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.zIndex
import androidx.lifecycle.lifecycleScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

class HomeActivity : PadActivity() {

    private lateinit var launcher: GameLauncher

    /** The game whose card has, or last had, focus. */
    private var focusedGame by mutableStateOf<Game?>(null)

    /** Whether a card has focus right now, as opposed to the menu or search. */
    private var cardFocused by mutableStateOf(false)

    /**
     * Each visible game's [GameStatus.of], read again on every resume. Empty
     * until the first read is done: the full check hashes the app's tools,
     * so it is made off the main thread, and no status is shown until then
     * rather than a quick one that may be wrong.
     */
    private var states by mutableStateOf<Map<String, GameState>>(emptyMap())

    /** The background build, if one is running; for the badge and the title line. */
    private lateinit var builds: BuildStatusWatcher

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        launcher = GameLauncher(this)
        // Created at startup, because that is when Android 13 asks an app
        // below targetSdk 33 whether it may post notifications: the first
        // activity start after its first channel. A build's notification is
        // the only one this app posts.
        BuildService.ensureChannel(this)
        // A build starting or ending changes a game's state; its progress
        // alone does not, and is read straight from the watcher.
        builds = BuildStatusWatcher(this) { old, new ->
            if (old?.state != new?.state || old?.gameId != new?.gameId) refreshStates()
        }
        setContent { UNativeTheme { HomeScreen() } }
    }

    override fun onResume() {
        super.onResume()
        launcher.onResume()
        refreshStates()
        // Unlocks left waiting by a session played offline go as soon as there is a network.
        val app = applicationContext
        lifecycleScope.launch(Dispatchers.IO) { AchievementSyncJob.scheduleIfWaiting(app) }
    }

    private fun refreshStates() {
        lifecycleScope.launch {
            states = withContext(Dispatchers.IO) {
                Games.visible().associate { it.id to GameStatus.of(this@HomeActivity, it) }
            }
        }
    }

    override fun onPadButton(button: PadButton): Boolean = when (button) {
        PadButton.A -> if (cardFocused) focusedGame?.let { play(it); true } ?: false else false
        PadButton.Y -> focusedGame?.let { openPage(it); true } ?: false
        PadButton.X -> { openSettings(); true }
        PadButton.B -> false
    }

    private var checkingPlay = false

    private fun play(game: Game) {
        if (launcher.busy != null || checkingPlay) return
        checkingPlay = true
        lifecycleScope.launch {
            // The full check, always: the label may still be the one from
            // before this app was updated.
            val state = try {
                withContext(Dispatchers.IO) { GameStatus.of(this@HomeActivity, game) }
            } finally {
                checkingPlay = false
            }
            states = states + (game.id to state)
            if (state != GameState.READY) {
                openPage(game)
                return@launch
            }
            Games.select(this@HomeActivity, game.id)
            LauncherLog.log("home: playing ${game.id}")
            launcher.play()
        }
    }

    private fun openPage(game: Game) {
        Games.select(this, game.id)
        startActivity(Intent(this, GamePageActivity::class.java).putExtra(GamePageActivity.EXTRA_GAME_ID, game.id))
    }

    private fun openSettings() {
        startActivity(Intent(this, SettingsActivity::class.java))
    }

    // ── UI ─────────────────────────────────────────────────────────────

    @Composable
    private fun HomeScreen() {
        var query by remember { mutableStateOf("") }
        var searching by remember { mutableStateOf(false) }
        var filter by remember { mutableStateOf(HomeFilter.ALL) }
        val states = states
        val stateOf = { g: Game -> states[g.id] }
        val games = remember(query, filter, states) {
            GameSearch.filter(Games.visible(), query, filter) { states[it.id] ?: GameState.NOT_PORTED }
        }
        // The title and the art follow a game that is on screen: one the
        // search or filter has just hidden gives way to the first that is left.
        LaunchedEffect(games) {
            if (focusedGame?.let { g -> games.none { it.id == g.id } } != false) {
                focusedGame = games.firstOrNull { it.id == Games.current.id } ?: games.firstOrNull()
                cardFocused = false
            }
        }

        BackHandler(enabled = searching || query.isNotEmpty()) {
            searching = false
            query = ""
        }

        Box(Modifier.fillMaxSize().background(Palette.Background)) {
            Crossfade(targetState = focusedGame, animationSpec = tween(450), label = "hero") { g ->
                HeroBackdrop(g, dim = 0.5f)
            }
            Column(Modifier.fillMaxSize()) {
                TopBar(
                    query = query,
                    onQuery = { query = it },
                    searching = searching,
                    onSearching = { searching = it },
                    filter = filter,
                    onFilter = { filter = it },
                )
                BoxWithConstraints(Modifier.weight(1f).fillMaxWidth()) {
                    val cardHeight = (maxHeight * 0.66f).coerceAtMost(330.dp)
                    if (games.isEmpty()) {
                        Text(
                            stringResource(R.string.home_empty),
                            style = MaterialTheme.typography.titleLarge,
                            color = Palette.Muted,
                            modifier = Modifier.align(Alignment.Center),
                        )
                    } else {
                        Column(Modifier.fillMaxSize(), verticalArrangement = Arrangement.Center) {
                            CardRow(games, stateOf, cardHeight)
                            FocusedTitle(stateOf)
                        }
                    }
                }
                Hints(stateOf)
            }
            BusyPill(Modifier.align(Alignment.TopCenter).padding(top = 72.dp))
        }
    }

    @Composable
    private fun TopBar(
        query: String,
        onQuery: (String) -> Unit,
        searching: Boolean,
        onSearching: (Boolean) -> Unit,
        filter: HomeFilter,
        onFilter: (HomeFilter) -> Unit,
    ) {
        Row(
            Modifier.fillMaxWidth().padding(start = 32.dp, end = 24.dp, top = 16.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(
                stringResource(R.string.home_title),
                style = MaterialTheme.typography.titleLarge,
                color = Palette.Text,
            )
            Spacer(Modifier.weight(1f))
            AnimatedVisibility(searching || query.isNotEmpty(), enter = fadeIn() + expandHorizontally(), exit = fadeOut() + shrinkHorizontally()) {
                SearchField(query, onQuery, onDone = { onSearching(false) })
            }
            Spacer(Modifier.width(10.dp))
            MenuButton(
                label = if (searching || query.isNotEmpty()) null else stringResource(R.string.home_search),
                icon = Icons.Filled.Search,
                onClick = { onSearching(!searching) },
            )
            Spacer(Modifier.width(10.dp))
            MenuButton(
                label = stringResource(
                    when (filter) {
                        HomeFilter.ALL -> R.string.home_filter_all
                        HomeFilter.READY -> R.string.home_filter_ready
                        HomeFilter.NOT_PORTED -> R.string.home_filter_not_ported
                    },
                ),
                icon = Icons.Filled.List,
                onClick = { onFilter(filter.next()) },
            )
            Spacer(Modifier.width(10.dp))
            MenuButton(label = null, icon = Icons.Filled.Settings, onClick = { openSettings() }, pad = "X")
        }
    }

    @Composable
    private fun MenuButton(
        label: String?,
        icon: androidx.compose.ui.graphics.vector.ImageVector,
        onClick: () -> Unit,
        pad: String? = null,
    ) {
        val interaction = remember { MutableInteractionSource() }
        val focused by interaction.collectIsFocusedAsState()
        val shape = RoundedCornerShape(22.dp)
        Row(
            Modifier
                .height(44.dp)
                .clip(shape)
                .background(if (focused) Palette.SurfaceHigh else Palette.Surface.copy(alpha = 0.7f))
                .border(BorderStroke(if (focused) 3.dp else 0.dp, if (focused) Palette.Focus else Color.Transparent), shape)
                .padClickable(interaction) { onClick() }
                .padding(horizontal = 14.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            androidx.compose.material3.Icon(icon, contentDescription = label, tint = Palette.Text, modifier = Modifier.size(22.dp))
            if (label != null) {
                Spacer(Modifier.width(8.dp))
                Text(label, style = MaterialTheme.typography.labelLarge, color = Palette.Text)
            }
            if (pad != null) {
                Spacer(Modifier.width(8.dp))
                PadGlyph(pad)
            }
        }
    }

    @Composable
    private fun SearchField(query: String, onQuery: (String) -> Unit, onDone: () -> Unit) {
        val requester = remember { FocusRequester() }
        val keyboard = LocalSoftwareKeyboardController.current
        var focused by remember { mutableStateOf(false) }
        val shape = RoundedCornerShape(22.dp)
        LaunchedEffect(Unit) {
            withFrameNanos { }
            runCatching { requester.requestFocus() }
            keyboard?.show()
        }
        Box(
            Modifier
                .width(260.dp)
                .height(44.dp)
                .clip(shape)
                .background(Palette.Surface)
                .border(BorderStroke(if (focused) 3.dp else 1.dp, if (focused) Palette.Focus else Palette.Dim), shape)
                .padding(horizontal = 16.dp),
            contentAlignment = Alignment.CenterStart,
        ) {
            if (query.isEmpty()) {
                Text(stringResource(R.string.home_search_hint), color = Palette.Dim, style = MaterialTheme.typography.bodyLarge)
            }
            BasicTextField(
                value = query,
                onValueChange = onQuery,
                singleLine = true,
                textStyle = MaterialTheme.typography.bodyLarge.copy(color = Palette.Text),
                cursorBrush = SolidColor(Palette.Text),
                keyboardOptions = KeyboardOptions(imeAction = ImeAction.Search),
                keyboardActions = KeyboardActions(onSearch = { keyboard?.hide(); onDone() }),
                modifier = Modifier
                    .fillMaxWidth()
                    .focusRequester(requester)
                    .onFocusChanged { focused = it.isFocused },
            )
        }
    }

    @Composable
    private fun CardRow(games: List<Game>, stateOf: (Game) -> GameState?, cardHeight: androidx.compose.ui.unit.Dp) {
        val listState = rememberLazyListState()
        val requesters = remember { HashMap<String, FocusRequester>() }
        val initial = remember { games.indexOfFirst { it.id == Games.current.id }.coerceAtLeast(0) }
        // Focus lands on the game played last, so A plays it again.
        LaunchedEffect(Unit) {
            listState.scrollToItem(initial)
            withFrameNanos { }
            runCatching { requesters[games[initial].id]?.requestFocus() }
        }
        LazyRow(
            state = listState,
            modifier = Modifier.fillMaxWidth().height(cardHeight * 1.14f),
            contentPadding = PaddingValues(horizontal = 48.dp),
            horizontalArrangement = Arrangement.spacedBy(28.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            itemsIndexed(games, key = { _, g -> g.id }) { _, game ->
                val requester = requesters.getOrPut(game.id) { FocusRequester() }
                GameCard(game, stateOf(game), cardHeight, requester)
            }
        }
    }

    @Composable
    private fun GameCard(game: Game, state: GameState?, height: androidx.compose.ui.unit.Dp, requester: FocusRequester) {
        val interaction = remember { MutableInteractionSource() }
        val focused by interaction.collectIsFocusedAsState()
        val lift by animateFloatAsState(if (focused) 1.12f else 1f, tween(220), label = "lift")
        val fade by animateFloatAsState(if (focused) 1f else 0.62f, tween(220), label = "fade")
        val shape = RoundedCornerShape(14.dp)
        Box(
            Modifier
                .zIndex(if (focused) 1f else 0f)
                .height(height)
                .width(height * 2f / 3f)
                .scale(lift)
                .shadow(if (focused) 18.dp else 2.dp, shape)
                .clip(shape)
                .border(BorderStroke(if (focused) 4.dp else 0.dp, if (focused) Palette.Focus else Color.Transparent), shape)
                .focusRequester(requester)
                .onFocusChanged {
                    if (it.isFocused) {
                        focusedGame = game
                        cardFocused = true
                    } else if (focusedGame?.id == game.id) {
                        cardFocused = false
                    }
                }
                .padClickable(interaction) { openPage(game) },
        ) {
            CoverArt(game, Modifier.fillMaxSize())
            Box(Modifier.fillMaxSize().background(Color.Black.copy(alpha = 1f - fade)))
            if (state != null) {
                StatusBadge(state, Modifier.align(Alignment.TopEnd).padding(6.dp))
            }
        }
    }

    /** The card's status at a glance; the words are under the row, for the focused game. */
    @Composable
    private fun StatusBadge(state: GameState, modifier: Modifier) {
        val color = statusColor(state)
        Box(
            modifier
                .size(22.dp)
                .shadow(3.dp, CircleShape)
                .clip(CircleShape)
                .background(Color.Black.copy(alpha = 0.8f))
                .border(1.5.dp, color, CircleShape),
            contentAlignment = Alignment.Center,
        ) {
            when (state) {
                GameState.PORTING -> CircularProgressIndicator(Modifier.size(13.dp), color = color, strokeWidth = 1.5.dp)
                else -> androidx.compose.material3.Icon(
                    when (state) {
                        GameState.READY -> Icons.Filled.Check
                        GameState.UPDATE_NEEDED -> Icons.Filled.Refresh
                        else -> DownloadIcon
                    },
                    contentDescription = statusLabel(state),
                    tint = color,
                    modifier = Modifier.size(14.dp),
                )
            }
        }
    }

    @Composable
    private fun FocusedTitle(stateOf: (Game) -> GameState?) {
        val game = focusedGame
        AnimatedContent(
            targetState = game,
            transitionSpec = { fadeIn(tween(250)) togetherWith fadeOut(tween(150)) },
            label = "title",
            modifier = Modifier.fillMaxWidth().padding(start = 48.dp, top = 14.dp),
        ) { g ->
            if (g == null) {
                Spacer(Modifier.height(56.dp))
            } else {
                Column {
                    Text(
                        g.name,
                        style = MaterialTheme.typography.headlineSmall,
                        color = Palette.Text,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                    val state = stateOf(g)
                    // "Porting… 42%" while the build has a fraction to give.
                    val progress = builds.running?.takeIf { it.gameId == g.id }?.percent.orEmpty()
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        if (state != null) {
                            Text(
                                if (state == GameState.PORTING && progress.isNotEmpty()) {
                                    stringResource(R.string.status_porting_progress, progress)
                                } else {
                                    statusLabel(state)
                                },
                                style = MaterialTheme.typography.bodyLarge,
                                color = statusColor(state),
                            )
                        }
                        if (g.developer.isNotEmpty()) {
                            Text((if (state != null) "  ·  " else "") + g.developer, style = MaterialTheme.typography.bodyLarge, color = Palette.Muted)
                        }
                    }
                }
            }
        }
    }

    @Composable
    private fun statusLabel(state: GameState): String = stringResource(
        when (state) {
            GameState.READY -> R.string.status_ready
            GameState.NOT_PORTED -> R.string.status_not_ported
            GameState.INCOMPLETE -> R.string.status_incomplete
            GameState.PORTING -> R.string.status_porting
            GameState.UPDATE_NEEDED -> R.string.status_update_needed
        },
    )

    private fun statusColor(state: GameState) = when (state) {
        GameState.READY -> Palette.Ready
        GameState.PORTING, GameState.UPDATE_NEEDED -> Palette.Warn
        GameState.NOT_PORTED, GameState.INCOMPLETE -> Palette.Warn
    }

    @Composable
    private fun Hints(stateOf: (Game) -> GameState?) {
        val game = focusedGame
        val a = when {
            !cardFocused || game == null -> R.string.hint_select
            stateOf(game).let { it == null || it == GameState.READY } -> R.string.home_hint_play
            stateOf(game) == GameState.PORTING -> R.string.home_hint_game_page
            stateOf(game) == GameState.UPDATE_NEEDED -> R.string.home_hint_update
            else -> R.string.home_hint_port
        }
        // X is not here: its glyph is on the Settings button, top right.
        ButtonHints(
            listOfNotNull(
                "A" to stringResource(a),
                game?.let { "Y" to stringResource(R.string.home_hint_game_page) },
            ),
            Modifier.padding(start = 24.dp, bottom = 8.dp),
        )
    }

    @Composable
    private fun BusyPill(modifier: Modifier) {
        val busy = launcher.busy
        AnimatedVisibility(busy != null, modifier = modifier, enter = fadeIn(), exit = fadeOut()) {
            Row(
                Modifier
                    .clip(RoundedCornerShape(24.dp))
                    .background(Palette.Surface.copy(alpha = 0.95f))
                    .padding(horizontal = 20.dp, vertical = 12.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                CircularProgressIndicator(Modifier.size(22.dp), color = Palette.Text, strokeWidth = 3.dp)
                Spacer(Modifier.width(14.dp))
                Column {
                    Text(busyLabel(busy), style = MaterialTheme.typography.titleMedium, color = Palette.Text)
                    launcher.progress?.let {
                        Text(it, style = MaterialTheme.typography.bodyMedium, color = Palette.Muted, maxLines = 1, overflow = TextOverflow.Ellipsis, modifier = Modifier.width(420.dp))
                    }
                }
            }
        }
    }
}

@Composable
fun busyLabel(busy: GameLauncher.Busy?): String = stringResource(
    when (busy) {
        GameLauncher.Busy.PULL -> R.string.busy_pull
        GameLauncher.Busy.PUSH -> R.string.busy_push
        GameLauncher.Busy.REPAIR -> R.string.busy_repair
        GameLauncher.Busy.PREPARE, null -> R.string.busy_prepare
    },
)
