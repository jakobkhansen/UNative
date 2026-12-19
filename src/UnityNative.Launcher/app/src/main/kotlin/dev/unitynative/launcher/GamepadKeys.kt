package dev.unitynative.launcher

import android.view.KeyEvent
import java.io.File
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.IntBuffer

/**
 * Stops the gamepad's shoulder buttons, triggers and Select from also pressing
 * keyboard keys.
 *
 * Unity's Android player passes every key event through a table from Android
 * keycodes to Unity KeyCodes, gamepad buttons included, besides reporting them
 * as joystick buttons. So L1, R1, L2, R2 and Select arrive twice: as joystick
 * buttons 4, 5, 6, 7 and 11, and as LeftShift, RightShift, LeftAlt, RightAlt
 * and Pause. A game that reads the keyboard alongside the gamepad sees both:
 * Cult of the Lamb's Rewired keyboard map binds Left Shift to the heavy
 * attack, so LB started a heavy attack instead of using the relic it is bound
 * to. No desktop player does this.
 *
 * The recipe step engine-patch:gamepad-keys sets those five entries of the
 * game's installed libunity.so to KeyCode.None. It is the table the player
 * reads when the Input Manager's Use Physical Keys is on. The table is found
 * by the entries every copy of it has, and only Unity's own values are
 * overwritten; the downloaded module stays as Unity published it, so a game
 * whose recipe does not have the step gets the engine unchanged.
 */
object GamepadKeys {
    /** Part of the installation signature, so that a change reaches built installs. */
    const val VERSION = 1

    enum class Outcome { CLEARED, ALREADY_CLEAR, NOT_FOUND, UNEXPECTED }

    // Android keycode -> the Unity KeyCode the player gives it.
    private val GAMEPAD = mapOf(
        KeyEvent.KEYCODE_BUTTON_L1 to 304,     // LeftShift
        KeyEvent.KEYCODE_BUTTON_R1 to 303,     // RightShift
        KeyEvent.KEYCODE_BUTTON_L2 to 308,     // LeftAlt
        KeyEvent.KEYCODE_BUTTON_R2 to 307,     // RightAlt
        KeyEvent.KEYCODE_BUTTON_SELECT to 19,  // Pause
    )

    private val ANCHORS: Map<Int, Int> = buildMap {
        for (i in 0..25) put(KeyEvent.KEYCODE_A + i, 'a'.code + i)
        for (i in 0..9) put(KeyEvent.KEYCODE_0 + i, '0'.code + i)
        put(KeyEvent.KEYCODE_ALT_LEFT, 308)
        put(KeyEvent.KEYCODE_ALT_RIGHT, 307)
        put(KeyEvent.KEYCODE_SHIFT_LEFT, 304)
        put(KeyEvent.KEYCODE_SHIFT_RIGHT, 303)
        put(KeyEvent.KEYCODE_SPACE, 32)
        put(KeyEvent.KEYCODE_ENTER, 13)
    }

    fun unbind(libunity: File): Outcome {
        val ints = ByteBuffer.wrap(libunity.readBytes()).order(ByteOrder.LITTLE_ENDIAN).asIntBuffer()
        val table = find(ints) ?: return Outcome.NOT_FOUND
        val set = GAMEPAD.filterKeys { ints[table + it] != 0 }
        if (set.isEmpty()) return Outcome.ALREADY_CLEAR
        if (set.any { (key, unity) -> ints[table + key] != unity }) return Outcome.UNEXPECTED
        RandomAccessFile(libunity, "rw").use { file ->
            for (key in set.keys) {
                file.seek(4L * (table + key))
                file.writeInt(0)
            }
            file.fd.sync()
        }
        return Outcome.CLEARED
    }

    /**
     * Index, in ints, of where keycode 0's entry would be, if exactly one table
     * matches. The array is 4-byte aligned in memory, and so in the file too.
     */
    private fun find(ints: IntBuffer): Int? {
        val span = maxOf(ANCHORS.keys.max(), GAMEPAD.keys.max()) + 1
        var found: Int? = null
        for (i in KeyEvent.KEYCODE_A until ints.limit()) {
            if (ints[i] != 'a'.code) continue
            val table = i - KeyEvent.KEYCODE_A
            if (table + span > ints.limit() || ANCHORS.any { (key, unity) -> ints[table + key] != unity }) continue
            if (found != null) return null
            found = table
        }
        return found
    }
}
