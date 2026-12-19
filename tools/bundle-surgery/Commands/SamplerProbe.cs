using AssetsTools.NET;
using AssetsTools.NET.Extra;

namespace BundleSurgery;

static class SamplerProbe
{
    public static int Run(string path)
    {
        var manager = new AssetsManager();
        manager.LoadClassPackage(Surgery.ClassDataPath);
        var file = manager.LoadAssetsFile(path);
        manager.LoadClassDatabaseFromPackage(file.file.Metadata.UnityVersion);
        int shaders = 0;
        foreach (var info in file.file.GetAssetsOfType(AssetClassID.Shader))
        {
            var shader = manager.GetBaseField(file, info);
            int platform = shader["platforms"]["Array"].Children.FindIndex(p => p.AsUInt == 18);
            if (platform < 0) continue;
            var table = ShaderConverter.ReadTable(shader, platform);
            var found = new HashSet<string>();
            foreach (var subShader in shader["m_ParsedForm"]["m_SubShaders"]["Array"].Children)
            foreach (var pass in subShader["m_Passes"]["Array"].Children)
            foreach (string stage in new[] { "progVertex", "progFragment" })
            {
                var program = pass[stage];
                if (program.IsDummy) continue;
                var lists = program["m_ParameterBlobIndices"]["Array"].Children;
                var subs = program["m_PlayerSubPrograms"]["Array"].Children;
                for (int li = 0; li < lists.Count; li++)
                for (int si = 0; si < lists[li]["Array"].Children.Count; si++)
                {
                    if (subs[li]["Array"].Children[si]["m_GpuProgramType"].AsInt != 25) continue;
                    var index = lists[li]["Array"].Children[si];
                    if (index.AsUInt == uint.MaxValue) continue;
                    var model = new ParamModel();
                    model.AddBlob(table[(int)index.AsUInt]);
                    foreach (var sampler in model.InlineSamplers)
                        found.Add($"sampler index=0x{sampler.Key:x8} state=0x{sampler.Value:x8}");
                    foreach (var texture in model.Textures)
                        if (texture.Value.Sampler != -1)
                            found.Add($"texture {texture.Value.Name} index=0x{texture.Key:x8} sampler=0x{texture.Value.Sampler:x8}");
                }
            }
            shaders++;
            foreach (string item in found) Console.WriteLine($"{shader["m_ParsedForm"]["m_Name"].AsString}: {item}");
        }
        manager.UnloadAll();
        Console.WriteLine($"{shaders} Vulkan shaders inspected");
        return 0;
    }
}
