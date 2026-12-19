// The app's front door: every game this launcher can port, and the accounts
// they are fetched with.
//
// Picking a game makes it the current one (Games.select) and hands over to
// SetupActivity, which is the per-game flow it always was -- it ports the game
// if it is not built yet, and forwards to LauncherActivity's Play screen once
// it is. Steam and GOG sign-ins are the app's, not a game's: one sign-in
// serves every game the account owns.

package dev.unitynative.launcher

import android.app.Activity
import android.content.Intent
import android.graphics.BitmapFactory
import android.graphics.Color
import android.graphics.Typeface
import android.os.Bundle
import android.util.TypedValue
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import java.io.File

class GamesActivity : Activity() {

    private lateinit var list: LinearLayout
    private lateinit var steamButton: Button
    private lateinit var gogButton: Button

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(buildUi())
        // "Launch on open" was a setting of the one-game app: opening it from
        // its icon went straight into the game. It still does, into the game
        // played last, as long as that one is built.
        val fromIcon = savedInstanceState == null && intent?.action == Intent.ACTION_MAIN
        if (fromIcon && SettingsStore(this).autoLaunch && isPorted(Games.current)) {
            openGame(Games.current, fromIcon = true)
        }
    }

    override fun onResume() {
        super.onResume()
        refresh()
    }

    private fun refresh() {
        val steam = TokenStore(this).read() != null
        steamButton.text = if (steam) "Steam: signed in" else "Sign in to Steam"
        val gog = GogAuth.isSignedIn(this)
        gogButton.text = if (gog) "GOG: signed in" else "Sign in to GOG"

        list.removeAllViews()
        for (game in Games.visible()) list.addView(card(game))
    }

    /**
     * Whether [game] has a finished build. The installation marker alone, not
     * the full check SetupActivity makes (engine, dex, depot): that one is
     * made when the game is opened, and this is a label on a list.
     */
    private fun isPorted(game: Game): Boolean =
        File(Games.internalDir(this, game), "pkg/.built").isFile

    private fun openGame(game: Game, fromIcon: Boolean = false) {
        Games.select(this, game.id)
        LauncherLog.log("games: opening ${game.id}")
        val intent = Intent(this, SetupActivity::class.java)
        // SetupActivity reads ACTION_MAIN as "the app was just opened", which
        // is what lets it go on into the game when auto-launch is set.
        if (fromIcon) intent.action = Intent.ACTION_MAIN
        startActivity(intent)
    }

    // ── UI ─────────────────────────────────────────────────────────────────

    private fun buildUi(): View {
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(BACKGROUND)
            setPadding(dp(28), dp(28), dp(28), dp(28))
        }
        root.addView(text("Unity Native", 30f, Color.WHITE, bold = true))
        root.addView(text("Native Android ports of your own Unity PC games, built on this device.", 14f, MUTED).apply {
            setPadding(0, dp(6), 0, dp(20))
        })

        val accounts = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        steamButton = secondaryButton { startActivity(Intent(this, LoginActivity::class.java)) }
        gogButton = secondaryButton { startActivity(Intent(this, GogLoginActivity::class.java)) }
        accounts.addView(steamButton, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
            marginEnd = dp(10)
        })
        accounts.addView(gogButton, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        root.addView(accounts)

        root.addView(text("Games", 18f, Color.WHITE, bold = true).apply { setPadding(0, dp(24), 0, dp(10)) })
        list = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(list)

        val quiet = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.END
        }
        quiet.addView(quietButton("View logs") { startActivity(Intent(this, LogActivity::class.java)) })
        root.addView(quiet, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))

        return ScrollView(this).apply {
            isFillViewport = true
            setBackgroundColor(BACKGROUND)
            addView(root, ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        }
    }

    private fun card(game: Game): View {
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(14), dp(14), dp(14), dp(14))
            isClickable = true
            isFocusable = true
            setOnClickListener { openGame(game) }
            // The cards are what a gamepad moves between.
            background = android.graphics.drawable.GradientDrawable().apply {
                setColor(CARD)
                cornerRadius = dp(10).toFloat()
            }
            foreground = resources.getDrawable(R.drawable.focus_on_dark, theme)
        }
        icon(game)?.let { bmp ->
            row.addView(ImageView(this).apply { setImageBitmap(bmp) }, LinearLayout.LayoutParams(dp(64), dp(64)).apply {
                marginEnd = dp(16)
            })
        }
        val texts = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        texts.addView(text(game.name, 18f, Color.WHITE, bold = true))
        val status = if (isPorted(game)) "Ready to play" else "Not ported yet"
        val by = if (game.developer.isNotEmpty()) "${game.developer} · " else ""
        texts.addView(text(by + status, 13f, MUTED).apply { setPadding(0, dp(4), 0, 0) })
        row.addView(texts, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        return LinearLayout(this).apply {
            setPadding(0, 0, 0, dp(10))
            addView(row, LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        }
    }

    private fun icon(game: Game) = runCatching {
        assets.open("${game.assetDir}/icon.png").use { BitmapFactory.decodeStream(it) }
    }.getOrNull()

    private fun secondaryButton(onClick: () -> Unit) = Button(this).apply {
        setOnClickListener { onClick() }
        backgroundTintList = android.content.res.ColorStateList.valueOf(Color.parseColor("#B4AEB2"))
        setTextColor(BACKGROUND)
        setPadding(paddingLeft, dp(14), paddingRight, dp(14))
    }

    private fun quietButton(label: String, onClick: () -> Unit) = Button(this).apply {
        text = label
        setOnClickListener { onClick() }
        backgroundTintList = android.content.res.ColorStateList.valueOf(Color.TRANSPARENT)
        setTextColor(Color.parseColor("#7A6E71"))
        textSize = 13f
        setPadding(0, dp(10), 0, 0)
    }

    private fun text(s: String, sp: Float, colour: Int, bold: Boolean = false) =
        TextView(this).apply {
            text = s
            setTextColor(colour)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, sp)
            if (bold) setTypeface(typeface, Typeface.BOLD)
        }

    private fun dp(v: Int) = (v * resources.displayMetrics.density).toInt()

    private companion object {
        val BACKGROUND = Color.parseColor("#0D0A0B")
        val CARD = Color.parseColor("#1C1618")
        val MUTED = Color.parseColor("#B5A9AC")
    }
}
