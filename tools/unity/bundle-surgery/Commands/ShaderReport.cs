using AssetsTools.NET;
using AssetsTools.NET.Extra;
using static BundleSurgery.Surgery;

namespace BundleSurgery;

internal static class ShaderReport
{
    public static int Run(string path, bool programs)
    {
        return programs || !IsBundle(path) ? Programs(path) : Chunks(path);
    }

    /// <summary>
    /// Reports how each shader's compressed blob is divided up.
    ///
    /// The question it exists to answer: does a platform ever have more than
    /// ONE entry in offsets/compressedLengths? Unity's newer shader format
    /// nests those arrays per platform -- offsets[platform][chunk] -- and
    /// StripToVulkanOnly only ever read and rewrote chunk 0. A shader with
    /// more than one chunk therefore kept stale offsets pointing past the end
    /// of the blob it was given, which is not a load failure and not a magenta
    /// error shader: it is a variant that silently renders wrong.
    /// </summary>
    static int Chunks(string path)
    {
        var manager = new AssetsManager();
        manager.LoadClassPackage(ClassDataPath);

        var bundle = manager.LoadBundleFile(path, true);
        manager.LoadClassDatabaseFromPackage(bundle.file.Header.EngineVersion);

        int shaders = 0, multi = 0, noVulkan = 0;
        var mixes = new Dictionary<string, int>();
        foreach (var dirInfo in bundle.file.BlockAndDirInfo.DirectoryInfos)
        {
            if ((dirInfo.Flags & 4) == 0) continue;
            var afile = manager.LoadAssetsFileFromBundle(bundle, dirInfo.Name);
            foreach (var asset in afile.file.GetAssetsOfType(AssetClassID.Shader))
            {
                var bf = manager.GetBaseField(afile, asset);
                if (bf == null) continue;
                var platforms = bf["platforms.Array"];
                if (platforms == null || platforms.AsArray.size == 0) continue;
                shaders++;

                var offsets = bf["offsets.Array"];
                var name = bf["m_ParsedForm"]?["m_Name"]?.AsString ?? "?";

                var counts = new List<string>();
                var platformIds = new List<int>();
                bool any = false;
                bool hasVulkan = false;
                for (int i = 0; i < platforms.AsArray.size; i++)
                {
                    int id = platforms[i].AsInt;
                    platformIds.Add(id);
                    if (id == 18) hasVulkan = true;
                    var inner = offsets[i];
                    int n = (inner.Children.Count > 0 && inner.Children[0].FieldName == "Array")
                        ? inner["Array"].AsArray.size
                        : 1;
                    counts.Add($"{id}:{n}");
                    if (n > 1) any = true;
                }
                if (any)
                {
                    multi++;
                    Console.WriteLine($"  MULTI     {name}  [{string.Join(" ", counts)}]");
                }
                if (!hasVulkan)
                {
                    noVulkan++;
                    Console.WriteLine($"  NO-VULKAN {name}  [{string.Join(" ", counts)}]");
                }

                // The platform set, tallied rather than printed per shader:
                // the question is what a Linux build ships, and 122 identical
                // lines is a worse answer than one line saying "all of them".
                var key = string.Join("+", platformIds);
                mixes.TryGetValue(key, out int seen);
                mixes[key] = seen + 1;
            }
        }
        manager.UnloadAll();
        foreach (var kv in mixes)
            Console.WriteLine($"  platforms [{kv.Key}]: {kv.Value} shader(s)");
        Console.WriteLine($"{shaders} shader(s), {multi} with more than one chunk, {noVulkan} with no Vulkan slice");
        return 0;
    }

    // Per shader: its platforms and how many subprograms of each GPU program
    // type it carries (23/24 Metal, 25 SPIR-V, ...). Run before and after a
    // conversion to see what changed. Works on a bundle or a serialized file.
    static int Programs(string path)
    {
        var manager = NewManager();
        var files = new List<AssetsFileInstance>();
        if (IsBundle(path))
        {
            var bundle = manager.LoadBundleFile(path, true);
            manager.LoadClassDatabaseFromPackage(bundle.file.Header.EngineVersion);
            foreach (var dirInfo in bundle.file.BlockAndDirInfo.DirectoryInfos)
                if ((dirInfo.Flags & 4) != 0) files.Add(manager.LoadAssetsFileFromBundle(bundle, dirInfo.Name));
        }
        else
        {
            var afile = manager.LoadAssetsFile(path);
            manager.LoadClassDatabaseFromPackage(afile.file.Metadata.UnityVersion);
            files.Add(afile);
        }

        int shaders = 0;
        foreach (var afile in files)
        {
            Console.WriteLine($"{afile.name}: target platform {afile.file.Metadata.TargetPlatform}");
            foreach (var info in afile.file.GetAssetsOfType(AssetClassID.Shader))
            {
                var bf = manager.GetBaseField(afile, info);
                if (bf == null) continue;
                shaders++;
                var platforms = bf["platforms"]["Array"].Children.Select(c => c.AsUInt).ToList();
                var byType = new SortedDictionary<int, int>();
                foreach (var subShader in bf["m_ParsedForm"]["m_SubShaders"]["Array"].Children)
                    foreach (var pass in subShader["m_Passes"]["Array"].Children)
                        foreach (var stage in new[] { "progVertex", "progFragment", "progGeometry", "progHull", "progDomain" })
                        {
                            var prog = pass[stage];
                            if (prog.IsDummy) continue;
                            foreach (var list in prog["m_PlayerSubPrograms"]["Array"].Children)
                                foreach (var sp in list["Array"].Children)
                                {
                                    int type = sp["m_GpuProgramType"].AsInt;
                                    byType[type] = byType.GetValueOrDefault(type) + 1;
                                }
                        }
                Console.WriteLine($"  {bf["m_ParsedForm"]["m_Name"].AsString}  fallback {bf["m_ParsedForm"]["m_FallbackName"].AsString}  platforms [{string.Join(",", platforms)}]  subprograms {string.Join(" ", byType.Select(kv => $"{kv.Key}:{kv.Value}"))}");
            }
        }
        manager.UnloadAll();
        Console.WriteLine($"{shaders} shader(s)");
        return 0;
    }
}
