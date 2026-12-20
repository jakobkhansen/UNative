from pathlib import Path
import subprocess
import tempfile
import unittest


class ShaderKeywordTests(unittest.TestCase):
    def test_metal_keywords_are_collected_without_a_precomputed_mask(self):
        with tempfile.TemporaryDirectory(prefix="shader-keywords-test-") as directory:
            root = Path(directory)
            project = (Path(__file__).parent.parent / "BundleSurgery.csproj").resolve()
            (root / "Test.csproj").write_text(
                '<Project Sdk="Microsoft.NET.Sdk"><PropertyGroup><TargetFramework>net8.0</TargetFramework>'
                '<OutputType>Exe</OutputType><ImplicitUsings>enable</ImplicitUsings>'
                '</PropertyGroup><ItemGroup><ProjectReference Include="' + str(project) +
                '" /></ItemGroup></Project>'
            )
            (root / "Program.cs").write_text("""
using System.Reflection;
using AssetsTools.NET;

static AssetTypeValueField Node(string name, params AssetTypeValueField[] children) => new() {
    TemplateField = new AssetTypeTemplateField { Name = name },
    Children = children.ToList(),
};
static AssetTypeValueField Number(string name, int value) {
    var node = Node(name);
    node.Value = new AssetTypeValue(value);
    return node;
}
static AssetTypeValueField Keyword(int value) {
    var node = Node("data");
    node.Value = new AssetTypeValue((ushort)value);
    return node;
}
static AssetTypeValueField Program(int type, int keyword) =>
    Node("data", Number("m_GpuProgramType", type),
        Node("m_KeywordIndices", Node("Array", Keyword(keyword))));

var shaderType = Type.GetType("BundleSurgery.ShaderConverter, BundleSurgery", true);
var job = shaderType.GetNestedType("Job", BindingFlags.NonPublic);
var known = job.GetMethod("Known", BindingFlags.Static | BindingFlags.NonPublic);
var stage = Node("stage", Node("m_SerializedKeywordStateMask", Node("Array", Keyword(1))));
var lists = new List<AssetTypeValueField> {
    Node("list", Node("Array", Program(15, 2), Program(23, 7), Program(24, 11), Program(25, 99))),
};
var result = (HashSet<int>)known.Invoke(null, new object[] { stage, lists });
if (!result.SetEquals(new[] { 1, 2, 7, 11 }))
    throw new Exception("Source keywords were dropped: " + string.Join(",", result));
var groupName = shaderType.GetMethod("ConstantBufferGroupName", BindingFlags.Static | BindingFlags.NonPublic);
foreach (var (name, expected) in new[] {
    ("UnityDrawCallInfo", "UnityDrawCallInfo"),
    ("UnityInstancing_PerDraw0", "UnityInstancing_PerDraw0"),
    ("VGlobals", "VGlobals123"),
    ("FGlobals", "PGlobals123"),
    ("UnityStereoGlobals", "UnityStereoGlobals123"),
}) {
    if ((string)groupName.Invoke(null, new object[] { name, (uint)123 }) != expected)
        throw new Exception("Changed an engine-owned constant-buffer name: " + name);
}
Console.WriteLine("Source keyword coverage passed");
""")
            build = subprocess.run(["dotnet", "build", str(root / "Test.csproj"), "-c", "Release", "--nologo", "-v", "quiet"],
                                   capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            run = subprocess.run(["dotnet", str(root / "bin" / "Release" / "net8.0" / "Test.dll")],
                                 capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn("coverage passed", run.stdout)


if __name__ == "__main__":
    unittest.main()
