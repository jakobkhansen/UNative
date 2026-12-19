package dev.unitynative.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class BuildStatusTest {

    private val running = BuildStatus.Status(
        gameId = "cultofthelamb",
        state = BuildStatus.State.RUNNING,
        step = 2,
        count = 2,
        title = "Building Cult of the Lamb",
        sub = "converting",
        fraction = 0.42f,
        detail = "Assembly-CSharp",
        pid = 4242,
        startedAt = 1_766_180_000_000L,
        updatedAt = 1_766_180_060_000L,
    )

    @Test fun aStatusSurvivesTheFile() {
        assertEquals(running, BuildStatus.parse(BuildStatus.toJson(running)))
        val failed = running.copy(state = BuildStatus.State.FAILED, message = "the build process could not be started: \"x\"\nnewline", fraction = -1f)
        assertEquals(failed, BuildStatus.parse(BuildStatus.toJson(failed)))
    }

    @Test fun anythingElseInTheFileIsNoStatus() {
        assertNull(BuildStatus.parse(""))
        assertNull(BuildStatus.parse("{\"gameId\": \"x\""))
        assertNull(BuildStatus.parse("{\"gameId\": \"x\", \"state\": \"exploded\"}"))
        assertNull(BuildStatus.parse("{\"state\": \"running\"}"))
        // Never written; only ever worked out by a reader.
        assertNull(BuildStatus.parse("{\"gameId\": \"x\", \"state\": \"interrupted\"}"))
        // The minimum: everything else has a default.
        assertEquals(
            BuildStatus.Status("x", BuildStatus.State.CANCELLED),
            BuildStatus.parse("{\"gameId\": \"x\", \"state\": \"cancelled\"}"),
        )
    }

    @Test fun aRunningBuildWhosePorterHasGoneWasInterrupted() {
        val alive = BuildStatus.resolve(running) { it == 4242 }
        assertEquals(BuildStatus.State.RUNNING, alive.state)
        val dead = BuildStatus.resolve(running) { false }
        assertEquals(BuildStatus.State.INTERRUPTED, dead.state)
        assertEquals(running.title, dead.title)
        // A finished build's porter is meant to be gone.
        val done = running.copy(state = BuildStatus.State.SUCCEEDED)
        assertEquals(done, BuildStatus.resolve(done) { false })
    }

    @Test fun percentagesGainADecimalBelowTen() {
        assertEquals("", BuildStatus.percent(-1f))
        assertEquals("0.0%", BuildStatus.percent(0f))
        assertEquals("4.2%", BuildStatus.percent(0.042f))
        assertEquals("42%", BuildStatus.percent(0.42f))
        assertEquals("100%", BuildStatus.percent(1f))
    }

    @Test fun theDetailLineLeavesOutWhatTheTitleAlreadySays() {
        assertEquals("42%   converting   Assembly-CSharp", running.detailLine)
        assertEquals("", running.copy(sub = "Building Cult of the Lamb", fraction = -1f, detail = "").detailLine)
        assertEquals("cleaning up", running.copy(title = "", sub = "cleaning up", fraction = -1f, detail = "").headline)
    }

    @Test fun theNotificationSaysWhichStepAndHowFar() {
        assertEquals("Building Cult of the Lamb · 42%   converting   Assembly-CSharp", BuildNotificationText.progress(running))
        assertEquals("Starting", BuildNotificationText.progress(BuildStatus.Status("x", BuildStatus.State.RUNNING, title = "Starting")))
        assertEquals("Step 2 of 2", BuildNotificationText.stepLabel(running))
        assertNull(BuildNotificationText.stepLabel(running.copy(step = 0)))
    }

    @Test fun theLastNotificationSaysHowItWent() {
        val game = Game.parse(
            """{"schema": 1, "id": "cultofthelamb", "name": "Cult of the Lamb", "dataDir": "x_Data", "recipe": ["acquire"]}""",
            emptyList(),
        )
        assertEquals("Porting Cult of the Lamb", BuildNotificationText.progressTitle(game))
        assertEquals("Cult of the Lamb is ready to play", BuildNotificationText.resultTitle(game, BuildStatus.State.SUCCEEDED))
        assertEquals("Porting Cult of the Lamb failed", BuildNotificationText.resultTitle(game, BuildStatus.State.FAILED))
        assertNull(BuildNotificationText.resultTitle(game, BuildStatus.State.CANCELLED))
    }
}
