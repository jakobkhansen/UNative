from pathlib import Path
import subprocess
import tempfile
import unittest


class NativeExportTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.workspace = tempfile.TemporaryDirectory(prefix="native-export-test-")
        cls.root = Path(cls.workspace.name)
        cls.tool = Path(__file__).parent.parent / "bin" / "Release" / "net8.0" / "BundleSurgery.dll"
        project = cls.root / "Fixture.csproj"
        project.write_text(
            '<Project Sdk="Microsoft.NET.Sdk"><PropertyGroup>'
            '<TargetFramework>net8.0</TargetFramework>'
            '<OutputType>Library</OutputType></PropertyGroup></Project>'
        )
        (cls.root / "Fixture.cs").write_text("""
using System.Runtime.InteropServices;
public class Fixture {
    [DllImport("probe", EntryPoint = "probe_zeta")]
    public static extern int Last();
    [DllImport("probe", EntryPoint = "probe_zeta")]
    public static extern int Alias();
    [DllImport("other", EntryPoint = "ignore_me")]
    public static extern int OtherLibrary();
    [DllImport("invalid", EntryPoint = "not-an-assembler-name")]
    public static extern int Invalid();
    public class Nested {
        [DllImport("probe", EntryPoint = "probe_alpha")]
        public static extern int First();
    }
}
""")
        subprocess.run(["dotnet", "build", str(project), "-c", "Release", "--nologo", "-v", "quiet"],
                       check=True, capture_output=True, text=True)
        cls.assemblies = cls.root / "bin" / "Release" / "net8.0"

    @classmethod
    def tearDownClass(cls):
        cls.workspace.cleanup()

    def run_tool(self, library, output):
        return subprocess.run(
            ["dotnet", str(self.tool), "native-exports", str(self.assemblies), library, str(output)],
            capture_output=True, text=True,
        )

    def test_nested_imports_sorted_and_deduplicated(self):
        output = self.root / "valid" / "exports.inc"
        first = self.run_tool("probe", output)
        self.assertEqual(first.returncode, 0, first.stderr)
        expected = b"X(probe_alpha, 0)\nX(probe_zeta, 1)\n"
        self.assertEqual(output.read_bytes(), expected)
        second = self.run_tool("probe", output)
        self.assertEqual(second.returncode, 0, second.stderr)
        self.assertEqual(output.read_bytes(), expected)

    def test_invalid_symbol_is_not_written(self):
        output = self.root / "invalid.inc"
        result = self.run_tool("invalid", output)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("assembler identifier", result.stderr)
        self.assertFalse(output.exists())

    def test_missing_library_is_not_success(self):
        output = self.root / "missing.inc"
        result = self.run_tool("missing", output)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("No imports", result.stderr)
        self.assertFalse(output.exists())


if __name__ == "__main__":
    unittest.main()
