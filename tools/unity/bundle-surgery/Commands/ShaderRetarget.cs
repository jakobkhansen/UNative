using AssetsTools.NET;
using AssetsTools.NET.Extra;
using static BundleSurgery.Surgery;

namespace BundleSurgery;

// Shader recompilation: for a depot whose shaders are Metal (or D3D11), each
// program is recompiled to Vulkan SPIR-V through libshadertool ($SHADERTOOL)
// and every serialized file is stamped as Android. `vulkan-shaders` does one
// serialized file or bundle; `retarget-tree --convert-shaders` a whole
// Addressables tree, optionally keeping each shader bundle's original in an
// --originals tree so that a later converter fix can start from it again.
internal static class ShaderRetarget
{
    static bool ConvertShaders(AssetsManager manager, AssetsFileInstance afile, ShaderStats stats)
    {
        var shaders = afile.file.GetAssetsOfType(AssetClassID.Shader)
            .Select(info => (info, field: manager.GetBaseField(afile, info)))
            .Where(s => s.field != null)
            .ToList();
        if (shaders.Count == 0) return false;

        // The Blend Modes plugin ships framebuffer-fetch variants that only
        // its iOS path selects, alongside Grab variants that every other
        // platform uses. Vulkan has no framebuffer fetch here, so each
        // Framebuffer shader is replaced by its Grab sibling from the same
        // file, keeping the asset's identity and name.
        var byName = shaders.Where(s => s.field["m_ParsedForm"]["m_Name"].AsString.StartsWith("Hidden/BlendModes/", StringComparison.Ordinal) &&
                s.field["m_ParsedForm"]["m_Name"].AsString.Contains("/Grab", StringComparison.Ordinal))
            .ToDictionary(s => s.field["m_ParsedForm"]["m_Name"].AsString, s => s.info);
        for (int i = 0; i < shaders.Count; i++)
        {
            var (info, field) = shaders[i];
            string name = field["m_ParsedForm"]["m_Name"].AsString;
            if (!name.StartsWith("Hidden/BlendModes/", StringComparison.Ordinal) || !name.Contains("/Framebuffer", StringComparison.Ordinal))
                continue;
            string alternative = name.Replace("/Framebuffer", "/Grab", StringComparison.Ordinal);
            if (!byName.TryGetValue(alternative, out var replacement))
                throw new InvalidDataException($"No Vulkan-compatible Grab alternative for {name}");
            var copy = manager.GetBaseField(afile, replacement);
            copy["m_ParsedForm"]["m_Name"].AsString = name;
            copy["m_Name"].AsString = name;
            shaders[i] = (info, copy);
        }
        ShaderTool.EnsureLoaded();
        var changed = new bool[shaders.Count];
        Parallel.For(0, shaders.Count, k => changed[k] = ShaderConverter.Convert(shaders[k].field, stats));
        for (int k = 0; k < shaders.Count; k++)
            if (changed[k]) shaders[k].info.SetNewData(shaders[k].field);
        return changed.Any(c => c);
    }

    public static int VulkanShaders(string inputPath, string outputPath)
    {
        var stats = new ShaderStats();
        var clock = System.Diagnostics.Stopwatch.StartNew();
        bool wrote = IsBundle(inputPath)
            ? RetargetOne(inputPath, outputPath, stats, null)
            : ConvertAssetsFile(inputPath, outputPath, stats);
        if (!wrote && !string.Equals(Path.GetFullPath(inputPath), Path.GetFullPath(outputPath), StringComparison.Ordinal))
            File.Copy(inputPath, outputPath, overwrite: true);
        Console.Error.WriteLine($"  {Path.GetFileName(inputPath)}: {stats.Summary()} in {clock.Elapsed.TotalSeconds:N1}s");
        foreach (var e in stats.TopErrors(10)) Console.Error.WriteLine($"    ✗ {e}");
        return stats.Failed == 0 ? 0 : 1;
    }

    static bool ConvertAssetsFile(string inputPath, string outputPath, ShaderStats stats)
    {
        var manager = NewManager();
        var afile = manager.LoadAssetsFile(inputPath);
        manager.LoadClassDatabaseFromPackage(afile.file.Metadata.UnityVersion);
        if (!ConvertShaders(manager, afile, stats))
        {
            manager.UnloadAll();
            return false;
        }
        var tempPath = outputPath + ".tmp";
        using (var fs = File.Create(tempPath))
        using (var writer = new AssetsFileWriter(fs))
            afile.file.Write(writer);
        manager.UnloadAll();
        Replace(tempPath, outputPath);
        return true;
    }

    // The converting counterpart of VulkanSlice.RetargetTree, with the same
    // one-process, parallel, resumable shape and the same progress lines.
    public static int RetargetTree(string srcRoot, string dstRoot, string? originalsRoot)
    {
        srcRoot = Path.GetFullPath(srcRoot);
        dstRoot = Path.GetFullPath(dstRoot);
        if (originalsRoot != null) originalsRoot = Path.GetFullPath(originalsRoot);

        bool inPlace = string.Equals(srcRoot, dstRoot, StringComparison.Ordinal);

        var inputs = Directory.GetFiles(srcRoot, "*.bundle", SearchOption.AllDirectories);
        if (inputs.Length == 0)
        {
            Console.Error.WriteLine($"  ✗ no bundles under {srcRoot}");
            return 1;
        }

        Console.Error.WriteLine($"  {inputs.Length} bundle(s) → {(inPlace ? "in place" : dstRoot)}");

        int done = 0, skipped = 0, failed = 0;
        var errors = new System.Collections.Concurrent.ConcurrentBag<string>();
        var stats = new ShaderStats();
        var sw = System.Diagnostics.Stopwatch.StartNew();

        Parallel.ForEach(inputs, new ParallelOptions { MaxDegreeOfParallelism = Environment.ProcessorCount }, input =>
        {
            var rel = Path.GetRelativePath(srcRoot, input);
            var output = inPlace ? input : Path.Combine(dstRoot, rel);
            if (!inPlace) Directory.CreateDirectory(Path.GetDirectoryName(output)!);

            if (!inPlace && File.Exists(output) && new FileInfo(output).Length > 0)
            {
                Interlocked.Increment(ref skipped);
            }
            else
            {
                try
                {
                    var original = originalsRoot == null ? null : Path.Combine(originalsRoot, rel);
                    if (RetargetOne(input, output, stats, original)) Interlocked.Increment(ref done);
                    else Interlocked.Increment(ref skipped);
                }
                catch (Exception e)
                {
                    Interlocked.Increment(ref failed);
                    errors.Add($"{rel}: {e.Message}");
                }
            }

            int n = done + skipped + failed;
            if (n % 100 == 0)
                Console.Error.WriteLine($"  {n} / {inputs.Length}  ({sw.Elapsed.TotalSeconds:N0}s)");
        });

        sw.Stop();
        Console.Error.WriteLine($"  shaders: {stats.Summary()}");
        foreach (var e in stats.TopErrors(10)) Console.Error.WriteLine($"    ✗ {e}");
        Console.Error.WriteLine($"  {done} retargeted, {skipped} already Android or present, {failed} failed  in {sw.Elapsed.TotalSeconds:N0}s");
        foreach (var e in errors.Take(10)) Console.Error.WriteLine($"    ✗ {e}");
        return failed > 0 || stats.Failed > 0 ? 1 : 0;
    }

    // The single-bundle body of RetargetTree: recompile each shader for
    // Vulkan and stamp every inner serialized file as Android. Returns false if
    // the bundle needed nothing done, in which case nothing is written -- that
    // is what lets an in-place run be idempotent and safely resumable.
    //
    // When an original exists it is the input, so every run converts from the
    // depot's own shaders; the first in-place conversion of a bundle saves it.
    // Bundles without shaders are retargeted at the byte level, and converted
    // ones are repacked with the source's block layout and compression.
    static bool RetargetOne(string inputPath, string outputPath, ShaderStats stats, string? originalPath)
    {
        if (originalPath != null && File.Exists(originalPath)) inputPath = originalPath;
        bool inPlace = string.Equals(Path.GetFullPath(inputPath), Path.GetFullPath(outputPath), StringComparison.Ordinal);
        var manager = NewManager();
        var bundle = manager.LoadBundleFile(inputPath, false);
        manager.LoadClassDatabaseFromPackage(bundle.file.Header.EngineVersion);
        var files = bundle.file.BlockAndDirInfo.DirectoryInfos
            .Where(d => (d.Flags & 4) != 0)
            .Select(d => (dir: d, afile: manager.LoadAssetsFileFromBundle(bundle, d.Name)))
            .ToList();

        if (!files.Any(f => f.afile.file.GetAssetsOfType(AssetClassID.Shader).Count > 0))
        {
            manager.UnloadAll();
            if (!inPlace) File.Copy(inputPath, outputPath, overwrite: true);
            return UnityFsBundle.Retarget(outputPath, AndroidBuildTarget);
        }

        bool changedAnything = false, convertedShaders = false;
        foreach (var (dirInfo, afile) in files)
        {
            bool anyChange = ConvertShaders(manager, afile, stats);
            convertedShaders |= anyChange;
            if (afile.file.Metadata.TargetPlatform != AndroidBuildTarget)
            {
                afile.file.Metadata.TargetPlatform = AndroidBuildTarget;
                anyChange = true;
            }
            if (anyChange)
            {
                dirInfo.SetNewData(afile.file);
                changedAnything = true;
            }
        }

        if (!changedAnything)
        {
            manager.UnloadAll();
            if (!inPlace) File.Copy(inputPath, outputPath, overwrite: true);
            return false;
        }

        UnityFsBundle layout;
        using (var fs = File.OpenRead(inputPath))
            layout = UnityFsBundle.Read(fs);
        var rawPath = outputPath + ".raw.tmp";
        using (var fs = File.Create(rawPath))
        using (var writer = new AssetsFileWriter(fs))
            bundle.file.Write(writer);
        // Release the source handle before replacing it: an in-place run has
        // input and output pointing at the same file.
        manager.UnloadAll();
        var tempPath = outputPath + ".tmp";
        UnityFsBundle.Pack(rawPath, layout, tempPath);
        File.Delete(rawPath);
        if (convertedShaders && inPlace && originalPath != null && !File.Exists(originalPath))
        {
            Directory.CreateDirectory(Path.GetDirectoryName(originalPath)!);
            File.Copy(inputPath, originalPath + ".tmp", overwrite: true);
            Replace(originalPath + ".tmp", originalPath);
        }
        Replace(tempPath, outputPath);
        return true;
    }
}
