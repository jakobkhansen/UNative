import os
from pathlib import Path
import subprocess
import tempfile
import unittest


class MetalShaderTests(unittest.TestCase):
    def test_source_lowering_and_native_resource_layout(self):
        if not os.environ.get("SHADERTOOL"):
            self.skipTest("Set SHADERTOOL to the host shader compiler library")
        with tempfile.TemporaryDirectory(prefix="metal-shader-test-") as directory:
            root = Path(directory)
            sources = Path(__file__).parent.parent.resolve() / "Shaders"
            (root / "Test.csproj").write_text(
                '<Project Sdk="Microsoft.NET.Sdk"><PropertyGroup><TargetFramework>net8.0</TargetFramework>'
                '<OutputType>Exe</OutputType><ImplicitUsings>enable</ImplicitUsings><Nullable>enable</Nullable>'
                '</PropertyGroup><ItemGroup>'
                f'<Compile Include="{sources / "MetalShader.cs"}" />'
                f'<Compile Include="{sources / "ShaderTool.cs"}" />'
                '</ItemGroup></Project>'
            )
            (root / "Program.cs").write_text("""
using System.Text;
using BundleSurgery;

static void Check(bool condition, string message)
{
    if (!condition) throw new Exception(message);
}
var vertex = new MetalShader(@"
#include <metal_stdlib>
using namespace metal;
struct VGlobals_Type { float lead__; float3 direction; float tail; };
struct VertexIn { float4 position [[attribute(0)]]; };
struct VertexOut { float4 position [[position]]; float2 uv [[user(TEXCOORD0)]]; };
vertex VertexOut draw(constant VGlobals_Type& VGlobals [[buffer(0)]], VertexIn input [[stage_in]])
{
    VertexOut output;
    output.position = input.position + float4(VGlobals.direction * VGlobals.lead__, VGlobals.tail);
    output.uv = input.position.xy;
    return output;
}");
var fragment = new MetalShader(@"
#include <metal_stdlib>
using namespace metal;
struct FragmentIn { float2 uv [[user(TEXCOORD0)]]; };
struct FragmentOut { float4 color [[color(0)]]; };
fragment FragmentOut draw(texture2d<float, access::sample> image__ [[texture(0)]], FragmentIn input [[stage_in]])
{
    constexpr sampler sampler_Linear_Clamp(filter::linear,mip_filter::nearest,address::clamp_to_edge);
    FragmentOut output;
    output.color = image__.sample(sampler_Linear_Clamp, input.uv);
    return output;
}");
var locations = MetalShader.Locations(vertex, fragment);
Check(MetalShader.MissingVaryings(vertex, fragment).Length == 0, "Compatible interfaces were rejected");
var pair = ShaderTool.Compile(
    Encoding.UTF8.GetBytes(vertex.Translate(locations, 0)),
    Encoding.UTF8.GetBytes(fragment.Translate(locations, 1)), hlsl: true);
Check(pair.Vertex.Length > 0 && pair.Fragment.Length > 0, "No compiled programs");
var image = pair.Resources.Single(r => r.Kind == ResourceKind.SampledImage);
Check(image.Name == "image__", "GLSL name sanitization changed a Unity texture property");
Check(image.Sampler == "sampler_Linear_Clamp", "The explicit sampler was lost");
Check(image.Set == 0, "Textures are not in Unity's texture descriptor set");
Check(MetalShader.SamplerState(fragment.InlineSamplers[image.Sampler]) == 0x55, "Linear clamp state is wrong");
Check(MetalShader.SamplerState("filter::linear,mip_filter::nearest,address::repeat") == 1, "Linear repeat state is wrong");
var uniform = pair.Resources.Single(r => r.Kind == ResourceKind.UniformBuffer);
Check(uniform.Name == "VGlobals", "Uniform buffer name is wrong");
Check(uniform.Set == 1, "Uniforms are not in Unity's constant-buffer descriptor set");
var members = uniform.Members[0].ToDictionary(m => m.Path, m => m.Offset);
Check(members["lead__"] == 0 && members["direction"] == 16 && members["tail"] == 28,
      "The typed uniform block was not correctly relaid out to std140");
var renamedVertex = new MetalShader(vertex.Source.Replace("lead__", "differentProperty"));
var renamedFragment = new MetalShader(fragment.Source.Replace("image__", "differentTexture"));
var renamedPair = ShaderTool.Compile(
    Encoding.UTF8.GetBytes(renamedVertex.Translate(locations, 0)),
    Encoding.UTF8.GetBytes(renamedFragment.Translate(locations, 1)), hlsl: true);
Check(!pair.Vertex.SequenceEqual(renamedPair.Vertex),
      "Different uniform properties produce the same shader/cache identity");
Check(!pair.Fragment.SequenceEqual(renamedPair.Fragment),
      "Different texture properties produce the same shader/cache identity");
var instancedVertex = new MetalShader(@"
#include <metal_stdlib>
using namespace metal;
constant bool has_base_vertex_instance [[function_constant(4)]];
struct Instance_Type { float4 offset; };
struct UnityInstancing_Test_Type { Instance_Type instances[2]; };
struct UnityDrawCallInfo_Type { int unity_BaseInstanceID; int unity_InstanceCount; };
struct InstancedIn { float4 position [[attribute(0)]]; };
struct InstancedOut { float4 position [[position]]; float2 uv [[user(TEXCOORD0)]]; };
vertex InstancedOut draw(uint id [[instance_id]],
    uint base [[base_instance, function_constant(has_base_vertex_instance)]],
    constant Instance_Type* UnityInstancing_Test [[buffer(0)]],
    constant UnityDrawCallInfo_Type& UnityDrawCallInfo [[buffer(1)]],
    InstancedIn input [[stage_in]])
{
    if (has_base_vertex_instance) id = id - base;
    InstancedOut output;
    output.position = input.position + UnityInstancing_Test[id + uint(UnityDrawCallInfo.unity_BaseInstanceID)].offset;
    output.uv = input.position.xy;
    return output;
}");
var instancedHlsl = instancedVertex.Translate(MetalShader.Locations(instancedVertex, fragment), 0);
Check(instancedHlsl.Contains("has_base_vertex_instance = false"), "Optional Metal base-instance path was enabled");
var sharedFragment = new MetalShader(fragment.Source
    .Replace("using namespace metal;", "using namespace metal; struct UnityDrawCallInfo_Type { int unity_BaseInstanceID; int unity_InstanceCount; };")
    .Replace("fragment FragmentOut draw(", "fragment FragmentOut draw(constant UnityDrawCallInfo_Type& UnityDrawCallInfo [[buffer(1)]], ")
    .Replace("output.color = ", "output.color = float(UnityDrawCallInfo.unity_InstanceCount) * "));
var instanced = ShaderTool.Compile(Encoding.UTF8.GetBytes(instancedHlsl),
    Encoding.UTF8.GetBytes(sharedFragment.Translate(locations, 1)), hlsl: true);
Check(instanced.Vertex.Length > 0 && instanced.Inputs.Count == 1,
      "Instancing introduced a synthetic vertex attribute or required an unsupported device feature");
Check((instanced.Flags & CompiledPair.FlexibleInstancing) != 0,
      "The two-element instancing array was not made runtime-specializable");
Check(instanced.Resources.Single(r => r.Name == "UnityInstancing_Test").BlockSize == 32,
      "The shader's safe fallback capacity inflated the CPU-side instancing metadata");
var drawInfo = instanced.Resources.Single(r => r.Name == "UnityDrawCallInfo");
Check(drawInfo.Stages == 0x0c && drawInfo.Set == 1, "Draw-call info is not shared by both shader stages");
var incompatible = new MetalShader(fragment.Source.Replace("user(TEXCOORD0)", "user(TEXCOORD1)"));
Check(MetalShader.MissingVaryings(vertex, incompatible).SequenceEqual(new[] { "TEXCOORD1" }),
      "A missing source varying was accepted");
Console.WriteLine("Metal resource, layout, sampler and interface checks passed");
""")
            build = subprocess.run(["dotnet", "build", str(root / "Test.csproj"), "-c", "Release", "--nologo", "-v", "quiet"],
                                   capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            run = subprocess.run(["dotnet", str(root / "bin" / "Release" / "net8.0" / "Test.dll")],
                                 capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn("checks passed", run.stdout)


if __name__ == "__main__":
    unittest.main()
