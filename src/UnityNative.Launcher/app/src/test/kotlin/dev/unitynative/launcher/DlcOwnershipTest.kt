package dev.unitynative.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

/** The file DlcOwnership writes and the Steam stub reads. */
class DlcOwnershipTest {
    @get:Rule val temp = TemporaryFolder()
    private val file: File get() = File(temp.root, "owned-dlc.txt")

    @Test fun onlyGamesThatSayDlcHaveTheirOwnershipChecked() {
        assertTrue(DlcOwnership.isUsedBy(TestGames.load(File(TestGames.repo, "games/cultofthelamb"))))
        assertFalse(DlcOwnership.isUsedBy(TestGames.load(File(TestGames.repo, "games/silksong"))))
    }

    @Test fun readsPicsDlcListLeniently() {
        assertEquals(setOf(2015880, 2331540, 3840050), DlcOwnership.parseIds("2015880, 2331540,3840050,,x,-5,0"))
        assertEquals(emptySet<Int>(), DlcOwnership.parseIds(null))
    }

    @Test fun writesTheAccountThenOneSortedIdPerLine() {
        DlcOwnership.write(file, "someone", setOf(3840050, 2015880))
        assertEquals("account=someone\n2015880\n3840050\n", file.readText())
        assertEquals("someone", DlcOwnership.accountOf(file))
        assertFalse(File(file.path + ".part").exists())
    }

    @Test fun owningNoneIsStillAnAnswerForTheAccount() {
        DlcOwnership.write(file, "someone", setOf(2015880))
        DlcOwnership.write(file, "someone", emptySet())
        assertEquals("account=someone\n", file.readText())
        assertEquals("someone", DlcOwnership.accountOf(file))
    }

    @Test fun anAccountNameCannotAddLines() {
        assertThrows(IllegalArgumentException::class.java) {
            DlcOwnership.write(file, "someone\n2015880", emptySet())
        }
        assertFalse(file.exists())
    }

    @Test fun noFileIsNoAccount() {
        assertNull(DlcOwnership.accountOf(file))
    }
}
