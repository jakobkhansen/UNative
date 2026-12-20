"""Cult of the Lamb's settings, read through core's Settings (core/unity/patches/base).

The launcher writes game-settings.txt as key=value lines (SettingsStore.exportForGame)
and the runtime reads perf_overlay, performance_mode and skip_intro from it. This
compiles core's reader on the desktop and checks it against what the launcher writes.
"""
from pathlib import Path
import glob
import os
import subprocess
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[4]


def player_managed():
    """Unity's Android player assemblies; only compiled against, never run."""
    wanted = os.environ.get("UNATIVE_PLAYER")
    if wanted:
        return Path(wanted)
    cache = Path.home() / ".cache" / "unative"
    for name in ["unity-player-2022.3.62f2", "unity-player"] + sorted(
            Path(p).name for p in glob.glob(str(cache / "unity-player-*"))):
        managed = cache / name / "android" / "Variations" / "il2cpp" / "Managed"
        if (managed / "UnityEngine.CoreModule.dll").is_file():
            return managed
    raise unittest.SkipTest("no Unity player module; run make player")


class LauncherSettingsTests(unittest.TestCase):
    def test_launcher_contract(self):
        with tempfile.TemporaryDirectory(prefix="cotl-settings-test-") as directory:
            root = Path(directory)
            settings = REPO / "core" / "unity" / "patches" / "base" / "Settings.cs"
            core = player_managed() / "UnityEngine.CoreModule.dll"
            (root / "Test.csproj").write_text(
                '<Project Sdk="Microsoft.NET.Sdk"><PropertyGroup><TargetFramework>net8.0</TargetFramework>'
                '<OutputType>Exe</OutputType><ImplicitUsings>enable</ImplicitUsings><Nullable>disable</Nullable>'
                '</PropertyGroup><ItemGroup>'
                f'<Compile Include="{settings}" />'
                f'<Reference Include="UnityEngine.CoreModule"><HintPath>{core}</HintPath></Reference>'
                '</ItemGroup></Project>'
            )
            (root / "Program.cs").write_text("""
using UNative;
static void Check(bool value, string message) {
    if (!value) throw new Exception(message);
}
static Dictionary<string, string> Read(string text) => Settings.Parse(text.Split('\\n'));
static bool On(Dictionary<string, string> values, string key, bool fallback = false) =>
    values.TryGetValue(key, out var v) ? Settings.IsTrue(v) : fallback;

// What SettingsStore.exportForGame writes for Cult of the Lamb.
var launched = Read("perf_overlay=true\\nperf_overlay_mode=detailed\\nskip_intro=false\\nperformance_mode=true\\ndirect_present=true\\n");
Check(On(launched, "perf_overlay"), "Overlay setting lost");
Check(On(launched, "performance_mode"), "Performance mode setting lost");
Check(!On(launched, "skip_intro", true), "Skip intro setting lost");
Check(launched["perf_overlay_mode"] == "detailed", "Overlay mode lost");

var empty = Read("");
Check(empty.Count == 0, "Empty settings produced values");
Check(!On(empty, "performance_mode"), "Missing performance mode did not default off");
Check(!On(empty, "skip_intro"), "Missing skip intro did not default off");
Check(!On(empty, "perf_overlay"), "Missing overlay did not default off");

var messy = Read(" other=true\\r\\n perf_overlay = true \\r\\nbroken\\r\\n=true\\r\\nskip_intro=1\\r\\n");
Check(On(messy, "perf_overlay"), "Whitespace or carriage returns broke a setting");
Check(On(messy, "skip_intro"), "1 is not on");
Check(!messy.ContainsKey("") && !messy.ContainsKey("broken"), "A line without a key was read");
Check(!On(messy, "performance_mode"), "Settings leaked between keys");

var repeated = Read("perf_overlay=true\\nperf_overlay=false\\n");
Check(!On(repeated, "perf_overlay"), "A repeated key did not keep its last value");

foreach (var off in new[] { "false", "0", "True", "yes", "on", "maybe", "" })
    Check(!Settings.IsTrue(off), "'" + off + "' read as on");
Console.WriteLine("Launcher settings checks passed");
""")
            build = subprocess.run(["dotnet", "build", str(root / "Test.csproj"), "-c", "Release", "--nologo", "-v", "quiet",
                                    "-nodeReuse:false", "-p:UseSharedCompilation=false"],
                                   capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            run = subprocess.run(["dotnet", str(root / "bin" / "Release" / "net8.0" / "Test.dll")],
                                 capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn("checks passed", run.stdout)


if __name__ == "__main__":
    unittest.main()
