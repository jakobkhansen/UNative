from pathlib import Path
import subprocess
import tempfile
import unittest


class PatchGameTests(unittest.TestCase):
    tool = Path(__file__).parent.parent / "bin" / "Release" / "net8.0" / "BundleSurgery.dll"

    def run_tool(self, *args):
        return subprocess.run(["dotnet", str(self.tool), "patch-game", *args], capture_output=True, text=True)

    def test_unknown_game_is_refused_and_names_the_registered_ones(self):
        with tempfile.TemporaryDirectory(prefix="patch-game-test-") as directory:
            result = self.run_tool("no-such-game", directory)
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertIn('no IL patches for game "no-such-game"', result.stderr)
        self.assertIn("cultofthelamb", result.stderr)

    def test_registered_game_without_its_assemblies_applies_nothing(self):
        with tempfile.TemporaryDirectory(prefix="patch-game-test-") as directory:
            result = self.run_tool("cultofthelamb", directory)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("no patch applied", result.stderr)


if __name__ == "__main__":
    unittest.main()
