package dev.unitynative.launcher

import android.view.KeyEvent
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder

class GamepadKeysTest {
    @get:Rule val temp = TemporaryFolder()

    private val gamepad = mapOf(
        KeyEvent.KEYCODE_BUTTON_L1 to 304,
        KeyEvent.KEYCODE_BUTTON_R1 to 303,
        KeyEvent.KEYCODE_BUTTON_L2 to 308,
        KeyEvent.KEYCODE_BUTTON_R2 to 307,
        KeyEvent.KEYCODE_BUTTON_SELECT to 19,
    )

    // A synthetic library: filler around key tables laid out like the player's,
    // one int per Android keycode, holding the KeyCode it is translated to.
    private fun library(tables: Int = 1, edit: (MutableMap<Int, Int>) -> Unit = {}): File {
        val entries = mutableMapOf<Int, Int>()
        for (i in 0..25) entries[KeyEvent.KEYCODE_A + i] = 'a'.code + i
        for (i in 0..9) entries[KeyEvent.KEYCODE_0 + i] = '0'.code + i
        entries[KeyEvent.KEYCODE_ALT_LEFT] = 308
        entries[KeyEvent.KEYCODE_ALT_RIGHT] = 307
        entries[KeyEvent.KEYCODE_SHIFT_LEFT] = 304
        entries[KeyEvent.KEYCODE_SHIFT_RIGHT] = 303
        entries[KeyEvent.KEYCODE_SPACE] = 32
        entries[KeyEvent.KEYCODE_ENTER] = 13
        entries[KeyEvent.KEYCODE_ESCAPE] = 27
        entries.putAll(gamepad)
        edit(entries)

        val bytes = ByteBuffer.allocate(4096 * (tables + 1)).order(ByteOrder.LITTLE_ENDIAN)
        for (i in 0 until bytes.capacity() / 4) bytes.putInt(4 * i, i * 7 + 1)
        repeat(tables) { t ->
            val table = 4096 * t + 1024
            for (key in 1..161) bytes.putInt(table + 4 * key, entries[key] ?: 0)
        }
        return temp.newFile().apply { writeBytes(bytes.array()) }
    }

    private fun entry(file: File, key: Int, table: Int = 1024): Int =
        ByteBuffer.wrap(file.readBytes()).order(ByteOrder.LITTLE_ENDIAN).getInt(table + 4 * key)

    @Test fun clearsTheGamepadEntriesAndNothingElse() {
        val lib = library()
        val before = lib.readBytes()

        assertEquals(GamepadKeys.Outcome.CLEARED, GamepadKeys.unbind(lib))

        val after = lib.readBytes()
        for (key in gamepad.keys) {
            assertEquals(0, entry(lib, key))
            for (b in 0 until 4) before[1024 + 4 * key + b] = 0
        }
        assertArrayEquals(before, after)
        assertEquals(304, entry(lib, KeyEvent.KEYCODE_SHIFT_LEFT))
    }

    @Test fun aSecondRunChangesNothing() {
        val lib = library()
        GamepadKeys.unbind(lib)
        val once = lib.readBytes()

        assertEquals(GamepadKeys.Outcome.ALREADY_CLEAR, GamepadKeys.unbind(lib))
        assertArrayEquals(once, lib.readBytes())
    }

    @Test fun finishesAPartlyClearedTable() {
        val lib = library { it[KeyEvent.KEYCODE_BUTTON_L1] = 0 }

        assertEquals(GamepadKeys.Outcome.CLEARED, GamepadKeys.unbind(lib))
        for (key in gamepad.keys) assertEquals(0, entry(lib, key))
    }

    @Test fun leavesAnUnfamiliarTableAlone() {
        val lib = library { it[KeyEvent.KEYCODE_BUTTON_R2] = 42 }
        val before = lib.readBytes()

        assertEquals(GamepadKeys.Outcome.UNEXPECTED, GamepadKeys.unbind(lib))
        assertArrayEquals(before, lib.readBytes())
    }

    @Test fun needsExactlyOneTable() {
        for (lib in listOf(library(tables = 0), library(tables = 2), library { it[KeyEvent.KEYCODE_Q] = 0 })) {
            val before = lib.readBytes()
            assertEquals(GamepadKeys.Outcome.NOT_FOUND, GamepadKeys.unbind(lib))
            assertArrayEquals(before, lib.readBytes())
        }
    }
}
