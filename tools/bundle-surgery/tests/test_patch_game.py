from pathlib import Path
import subprocess
import tempfile
import unittest


class PatchGameTests(unittest.TestCase):
    tool = Path(__file__).parent.parent / "bin" / "Release" / "net8.0" / "BundleSurgery.dll"

    def run_tool(self, *args):
        return subprocess.run(["dotnet", str(self.tool), "patch-game", *args], capture_output=True, text=True)

    def test_unknown_module_is_refused_and_names_the_shared_ones(self):
        with tempfile.TemporaryDirectory(prefix="patch-game-test-") as directory:
            result = self.run_tool(directory, "--module", "no-such-module")
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertIn("no IL patch module no-such-module", result.stderr)
        self.assertIn("screen-resolutions", result.stderr)

    def test_module_without_assemblies_applies_nothing(self):
        with tempfile.TemporaryDirectory(prefix="patch-game-test-") as directory:
            result = self.run_tool(directory, "--module", "windows-imports")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("no patch applied", result.stderr)

    def test_unexpected_argument_is_refused(self):
        with tempfile.TemporaryDirectory(prefix="patch-game-test-") as directory:
            result = self.run_tool(directory, "some-game-id")
        self.assertEqual(result.returncode, 2, result.stderr)


if __name__ == "__main__":
    unittest.main()
