package dev.unitynative.launcher

import org.json.JSONObject
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.IOException

class EnginePatchesTest {
    @get:Rule val temp = TemporaryFolder()

    private fun patch(expect: String = "c1470090", replace: String = "48000014") = EnginePatch.parse(
        "2017.4",
        JSONObject(
            """{"version": "2017.4.27f1", "file": "libunity.so", "offset": "0x4",
                "expect": "$expect", "replace": "$replace", "why": "test"}""",
        ),
    )

    @Test fun patchesOnlyTheExpectedBytesAndOnlyOnce() {
        val lib = temp.newFile("libunity.so")
        val original = byteArrayOf(1, 2, 3, 4, 0xc1.toByte(), 0x47, 0x00, 0x90.toByte(), 9)
        lib.writeBytes(original)
        val p = patch()

        assertEquals(EnginePatches.Outcome.APPLIED, EnginePatches.patch(p, lib))
        assertArrayEquals(byteArrayOf(1, 2, 3, 4, 0x48, 0x00, 0x00, 0x14, 9), lib.readBytes())
        assertEquals(EnginePatches.Outcome.ALREADY, EnginePatches.patch(p, lib))

        val other = temp.newFile("other.so")
        other.writeBytes(byteArrayOf(1, 2, 3, 4, 5, 6, 7, 8, 9))
        assertEquals(EnginePatches.Outcome.UNEXPECTED, EnginePatches.patch(p, other))
        assertArrayEquals(byteArrayOf(1, 2, 3, 4, 5, 6, 7, 8, 9), other.readBytes())
    }

    @Test fun refusesAPatchThatChangesTheLength() {
        assertThrows(IOException::class.java) { patch(replace = "4800") }
    }
}
