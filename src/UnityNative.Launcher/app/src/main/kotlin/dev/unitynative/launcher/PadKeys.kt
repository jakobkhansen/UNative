// Gamepad buttons, as the launcher's screens read them.
//
// The face buttons are named by position, Xbox style, which is what Android's
// KEYCODE_BUTTON_* constants mean: A confirms, B goes back, and X and Y are
// each screen's shortcuts (Home: Y opens the focused game's page, X opens
// Settings). A keyboard's Enter and a remote's centre key count as A.

package dev.unitynative.launcher

import android.view.KeyEvent

enum class PadButton { A, B, X, Y }

object PadKeys {
    fun buttonFor(keyCode: Int): PadButton? = when (keyCode) {
        KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_DPAD_CENTER,
        KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER -> PadButton.A
        KeyEvent.KEYCODE_BUTTON_B -> PadButton.B
        KeyEvent.KEYCODE_BUTTON_X -> PadButton.X
        KeyEvent.KEYCODE_BUTTON_Y -> PadButton.Y
        else -> null
    }

    /**
     * What a gamepad key is turned into before Compose sees it, or null to
     * leave it alone. Compose clicks on the centre key and Enter but knows
     * nothing of BUTTON_A, so A becomes the centre key; B is handled as Back
     * by [PadActivity] itself.
     */
    fun translate(keyCode: Int): Int? = when (keyCode) {
        KeyEvent.KEYCODE_BUTTON_A -> KeyEvent.KEYCODE_DPAD_CENTER
        else -> null
    }
}
