using AssetsTools.NET;
using AssetsTools.NET.Extra;
using static BundleSurgery.Surgery;

namespace BundleSurgery;

// Version stamps and the player settings in globalgamemanagers.
internal static class GameManagers
{
    // Rewrites the Unity version string stamped into a SerializedFile's metadata.
    //
    // A game built on an internal Unity branch stamps a version like
    // "6000.0.50f1-uum-100966-branch1" into every serialized file it writes.
    // A stock Unity player of the same numeric version refuses to load that
    // data outright:
    //
    //   Invalid serialized file version. File: ".../globalgamemanagers".
    //   Expected version: 6000.0.50f1. Actual version: 6000.0.50f1-uum-100966-branch1.
    //
    // The version is a NUL-terminated string sitting near the start of the
    // metadata, so shortening it shifts every following field and every object
    // offset. It cannot be patched in place — the file has to be re-serialized,
    // which is what AssetsFile.Write does.
    public static int SetUnityVersion(string inputPath, string newVersion)
    {
        var manager = NewManager();
        bool isBundle = IsBundle(inputPath);
        var tempPath = inputPath + ".tmp";

        if (isBundle)
        {
            var bundle = manager.LoadBundleFile(inputPath, true);
            manager.LoadClassDatabaseFromPackage(bundle.file.Header.EngineVersion);
            foreach (var dirInfo in bundle.file.BlockAndDirInfo.DirectoryInfos)
            {
                if ((dirInfo.Flags & 4) == 0) continue;
                var inner = manager.LoadAssetsFileFromBundle(bundle, dirInfo.Name);
                inner.file.Metadata.UnityVersion = newVersion;
                dirInfo.SetNewData(inner.file);
            }
            bundle.file.Header.EngineVersion = newVersion;
            using (var fs = File.Create(tempPath))
            using (var writer = new AssetsFileWriter(fs))
                bundle.file.Write(writer);
        }
        else
        {
            var afile = manager.LoadAssetsFile(inputPath);
            manager.LoadClassDatabaseFromPackage(afile.file.Metadata.UnityVersion);
            var old = afile.file.Metadata.UnityVersion;
            if (old == newVersion)
            {
                Console.Error.WriteLine($"  {Path.GetFileName(inputPath)}: already {newVersion}");
                manager.UnloadAll();
                return 0;
            }
            afile.file.Metadata.UnityVersion = newVersion;
            using (var fs = File.Create(tempPath))
            using (var writer = new AssetsFileWriter(fs))
                afile.file.Write(writer);
            Console.Error.WriteLine($"  {Path.GetFileName(inputPath)}: '{old}' -> '{newVersion}'");
        }

        manager.UnloadAll();
        Replace(tempPath, inputPath);
        return 0;
    }

    // Rewrites BuildSettings for a different runtime platform.
    //
    // A *built* player does not carry the editor's per-platform
    // m_BuildTargetGraphicsAPIs table — Unity resolves it at build time and
    // stores the result as BuildSettings.m_GraphicsAPIs. A Linux build leaves
    // [17 OpenGLCore, 21 Vulkan] there, a Windows one Direct3D and a macOS one
    // Metal; on Android none of those but Vulkan exists, and the player
    // aborts at startup with "Unable to initialize the Unity Engine Graphics
    // API" even though the Adreno driver loaded. Narrowing the list to [21]
    // gives the engine the one API Android actually provides.
    //
    // GraphicsDeviceType ids: 2=Direct3D11, 8=GLES2, 11=GLES3, 16=Metal,
    // 17=OpenGLCore, 21=Vulkan.
    public static int SetGraphicsApis(string path, string idsCsv)
    {
        var ids = idsCsv.Split(',', StringSplitOptions.RemoveEmptyEntries)
                        .Select(s => int.Parse(s.Trim())).ToArray();

        var (manager, afile, info) = LoadAsset(path, (int)AssetClassID.BuildSettings);
        var bf = manager.GetBaseField(afile, info);
        var arr = bf["m_GraphicsAPIs"]["Array"];

        var before = arr.Children.Select(c => c.AsInt).ToArray();
        arr.Children.Clear();
        foreach (var id in ids)
        {
            var el = ValueBuilder.DefaultValueFieldFromArrayTemplate(arr);
            el.AsInt = id;
            arr.Children.Add(el);
        }

        info.SetNewData(bf);
        WriteInPlace(manager, afile, path);
        Console.Error.WriteLine($"  m_GraphicsAPIs: [{string.Join(", ", before)}] -> [{string.Join(", ", ids)}]");
        return 0;
    }

    // BuildSettings carries its own copy of the engine version, separate from
    // the SerializedFile metadata that set-unity-version rewrites. Both have to
    // agree or the player rejects the data.
    public static int SetBuildVersion(string path, string newVersion)
    {
        var (manager, afile, info) = LoadAsset(path, (int)AssetClassID.BuildSettings);
        var bf = manager.GetBaseField(afile, info);
        var old = bf["m_Version"].AsString;
        bf["m_Version"].AsString = newVersion;
        info.SetNewData(bf);
        WriteInPlace(manager, afile, path);
        Console.Error.WriteLine($"  BuildSettings.m_Version: '{old}' -> '{newVersion}'");
        return 0;
    }

    // Every graphics tier's camera HDR format. A desktop build usually picks
    // FP16; R11G11B10 (2) halves the bandwidth of the HDR target and its
    // post-processing chain, which on a phone is most of their cost.
    public static int SetHdrMode(string path, string modeText)
    {
        int mode = int.Parse(modeText);
        var (manager, afile, info) = LoadAsset(path, (int)AssetClassID.GraphicsSettings);
        var bf = manager.GetBaseField(afile, info);
        var before = new List<int>();
        foreach (var tier in new[] { "m_TierSettings_Tier1", "m_TierSettings_Tier2", "m_TierSettings_Tier3" })
        {
            var field = bf[tier]["hdrMode"];
            if (field.IsDummy) throw new InvalidOperationException($"GraphicsSettings.{tier}.hdrMode not found");
            before.Add(field.AsInt);
            field.AsInt = mode;
        }
        info.SetNewData(bf);
        WriteInPlace(manager, afile, path);
        Console.Error.WriteLine($"  GraphicsSettings hdrMode: [{string.Join(", ", before)}] -> {mode}");
        return 0;
    }
}
