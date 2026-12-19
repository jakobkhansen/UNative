// The base of the launcher's Compose screens: gamepad buttons in, the theme on.
//
// Every key goes through dispatchKeyEvent first, which gives a screen its own
// meaning for A, X and Y ([onPadButton]) before Compose sees anything. What a
// screen does not claim is passed on, with BUTTON_A turned into the centre key
// that Compose's focus system clicks with, and BUTTON_B made Back.

package dev.unitynative.launcher

import android.view.KeyEvent
import androidx.activity.ComponentActivity

abstract class PadActivity : ComponentActivity() {

    /** Keys whose down this screen consumed, so their up is consumed too. */
    private val claimed = HashSet<Int>()

    /** A screen's own meaning for a button, on its press. True if it acted. */
    protected open fun onPadButton(button: PadButton): Boolean = false

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        val code = event.keyCode
        val button = PadKeys.buttonFor(code)
        if (button != null && code != KeyEvent.KEYCODE_BACK) {
            when (event.action) {
                KeyEvent.ACTION_DOWN -> {
                    if (code in claimed) return true
                    if (event.repeatCount == 0 && onPadButton(button)) {
                        claimed += code
                        return true
                    }
                }
                KeyEvent.ACTION_UP -> if (claimed.remove(code)) return true
            }
        }
        if (code == KeyEvent.KEYCODE_BUTTON_B) {
            if (event.action == KeyEvent.ACTION_UP && !event.isCanceled) onBackPressedDispatcher.onBackPressed()
            return true
        }
        val translated = PadKeys.translate(code)
        if (translated != null) {
            return super.dispatchKeyEvent(
                KeyEvent(
                    event.downTime, event.eventTime, event.action, translated, event.repeatCount,
                    event.metaState, event.deviceId, event.scanCode, event.flags, event.source,
                ),
            )
        }
        return super.dispatchKeyEvent(event)
    }
}
