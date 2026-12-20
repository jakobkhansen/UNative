using AssetsTools.NET;
using AssetsTools.NET.Extra;

namespace BundleSurgery;

// The Vulkan slice: for a depot that already ships Vulkan SPIR-V (a Linux
// build), each shader is cut down to that one platform and every serialized
// file is stamped as Android. No shader is recompiled. This is the Silksong
// path: `extract-vulkan-android` for one file, `retarget-tree` (without
// --convert-shaders) for a whole Addressables tree.
internal static class VulkanSlice
{
    // Retargets an entire bundle tree in one process.
    //
    // The per-bundle work is fast, but starting a .NET process and loading the
    // class database is not: measured per-bundle cost is ~1.1 s almost
    // regardless of size, so a 4 KB bundle costs as much as a 131 MB one.
    // Across the ~2000 bundles a game ships that is over half an hour of pure
    // startup, which matters a great deal when this eventually has to run on a
    // phone.
    //
    // Doing the whole tree in one process removes that overhead entirely, and
    // lets the work run in parallel across cores. Output is written to a
    // temporary file and moved into place, and existing outputs are skipped,
    // so an interrupted run resumes rather than restarting -- worth having for
    // a multi-gigabyte job.
    public static int RetargetTree(string srcRoot, string dstRoot, bool allFiles = false, bool inlineTextures = false)
    {
        srcRoot = Path.GetFullPath(srcRoot);
        dstRoot = Path.GetFullPath(dstRoot);

        // In-place is the normal mode on a phone, where there is no room for a
        // second copy of a multi-gigabyte content tree.
        bool inPlace = string.Equals(srcRoot, dstRoot, StringComparison.Ordinal);

        // Recursive on purpose: a shipped Addressables tree groups content
        // into subdirectories (scenes, atlases, ...), and processing only the
        // top level silently leaves that content targeted at the wrong
        // platform, to fail at load time rather than here.
        //
        // An Addressables tree names its bundles *.bundle and keeps other
        // files beside them; --all-files is for a plain tree of AssetBundles
        // built without extensions, where every file is one.
        var inputs = Directory.GetFiles(srcRoot, allFiles ? "*" : "*.bundle", SearchOption.AllDirectories)
            .Where(p => !p.EndsWith(".tmp", StringComparison.Ordinal)).ToArray();
        if (inputs.Length == 0)
        {
            Console.Error.WriteLine($"  ✗ no bundles under {srcRoot}");
            return 1;
        }

        Console.Error.WriteLine($"  {inputs.Length} bundle(s) → {(inPlace ? "in place" : dstRoot)}");

        int done = 0, skipped = 0, failed = 0;
        var errors = new System.Collections.Concurrent.ConcurrentBag<string>();
        var sw = System.Diagnostics.Stopwatch.StartNew();

        Parallel.ForEach(inputs, new ParallelOptions { MaxDegreeOfParallelism = Environment.ProcessorCount }, input =>
        {
            var rel = Path.GetRelativePath(srcRoot, input);
            var output = inPlace ? input : Path.Combine(dstRoot, rel);
            if (!inPlace) Directory.CreateDirectory(Path.GetDirectoryName(output)!);

            // An out-of-place run resumes by skipping outputs that already
            // exist. An in-place run cannot do that, and does not need to:
            // RetargetOne is a no-op on a bundle that is already Android, so
            // re-running is safe and cheap either way.
            if (!inPlace && File.Exists(output) && new FileInfo(output).Length > 0)
            {
                Interlocked.Increment(ref skipped);
            }
            else
            {
                try
                {
                    // Each bundle gets its own AssetsManager: they hold per-file
                    // state and are not safe to share across threads.
                    if (RetargetOne(input, output, inlineTextures)) Interlocked.Increment(ref done);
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
        Console.Error.WriteLine($"  {done} retargeted, {skipped} already Android or present, {failed} failed  in {sw.Elapsed.TotalSeconds:N0}s");
        foreach (var e in errors.Take(10)) Console.Error.WriteLine($"    ✗ {e}");
        return failed > 0 ? 1 : 0;
    }

    // The single-bundle body of RetargetTree: strip each shader to its Vulkan
    // slice and stamp every inner serialized file as Android. Returns false if
    // the bundle needed nothing done, in which case nothing is written -- that
    // is what lets an in-place run be idempotent and safely resumable.
    //
    // Kept separate from ExtractVulkanAndroid so the batch path stays quiet:
    // printing a line per bundle across thousands of files is just noise.
    static bool RetargetOne(string inputPath, string outputPath, bool inlineTextures)
    {
        const int ANDROID_BUILD_TARGET = 13;

        var manager = new AssetsManager();
        manager.LoadClassPackage(Surgery.ClassDataPath);

        var bundle = manager.LoadBundleFile(inputPath, true);
        manager.LoadClassDatabaseFromPackage(bundle.file.Header.EngineVersion);
        bool changedAnything = false;
        var inlinedStreams = new HashSet<string>(StringComparer.Ordinal);
        var source = InlineTextures.BundleSource(bundle.file);

        foreach (var dirInfo in bundle.file.BlockAndDirInfo.DirectoryInfos)
        {
            if ((dirInfo.Flags & 4) == 0) continue;
            var afile = manager.LoadAssetsFileFromBundle(bundle, dirInfo.Name);
            bool anyChange = inlineTextures && InlineTextures.Inline(manager, afile, source, inlinedStreams) > 0;

            foreach (var asset in afile.file.GetAssetsOfType(AssetClassID.Shader))
            {
                var bf = manager.GetBaseField(afile, asset);
                if (bf == null) continue;
                if (StripToVulkanOnly(bf))
                {
                    asset.SetNewData(bf);
                    anyChange = true;
                }
            }

            if (afile.file.Metadata.TargetPlatform != ANDROID_BUILD_TARGET)
            {
                afile.file.Metadata.TargetPlatform = ANDROID_BUILD_TARGET;
                anyChange = true;
            }
            if (anyChange)
            {
                dirInfo.SetNewData(afile.file);
                changedAnything = true;
            }
        }

        // Once its textures are inline nothing reads a .resS node: on the
        // engines that need inlining, textures are all that stream from one.
        foreach (var dirInfo in bundle.file.BlockAndDirInfo.DirectoryInfos)
        {
            if (inlinedStreams.Any(p => p.EndsWith("/" + dirInfo.Name, StringComparison.Ordinal) || p == dirInfo.Name))
                dirInfo.SetRemoved();
        }

        if (!changedAnything && string.Equals(inputPath, outputPath, StringComparison.Ordinal))
        {
            manager.UnloadAll();
            return false;
        }

        var tempPath = outputPath + ".tmp";
        using (var fs = File.Create(tempPath))
        using (var writer = new AssetsFileWriter(fs))
            bundle.file.Write(writer);
        // Release the source handle before replacing it: an in-place run has
        // input and output pointing at the same file.
        manager.UnloadAll();
        if (File.Exists(outputPath)) File.Delete(outputPath);
        File.Move(tempPath, outputPath);
        return true;
    }

    public static int ExtractVulkanAndroid(string inputPath, string outputPath)
    {
        const int ANDROID_BUILD_TARGET = 13;
        const int LINUX64_BUILD_TARGET = 24;

        var manager = new AssetsManager();
        manager.LoadClassPackage(Surgery.ClassDataPath);

        bool isBundle = !inputPath.EndsWith(".assets", StringComparison.OrdinalIgnoreCase);
        if (!isBundle)
        {
            // .assets file path — process the single file.
            var afile = manager.LoadAssetsFile(inputPath);
            manager.LoadClassDatabaseFromPackage(afile.file.Metadata.UnityVersion);
            int shadersProcessed = 0, shadersSkipped = 0;
            foreach (var asset in afile.file.GetAssetsOfType(AssetClassID.Shader))
            {
                var bf = manager.GetBaseField(afile, asset);
                if (bf == null) continue;
                if (StripToVulkanOnly(bf))
                {
                    asset.SetNewData(bf);
                    shadersProcessed++;
                }
                else shadersSkipped++;
            }
            // Update Android BuildTarget
            afile.file.Metadata.TargetPlatform = ANDROID_BUILD_TARGET;
            using var fs = File.Create(outputPath);
            using var writer = new AssetsFileWriter(fs);
            afile.file.Write(writer);
            Console.Error.WriteLine($"  {Path.GetFileName(inputPath)}: {shadersProcessed} stripped, {shadersSkipped} skipped, BuildTarget→Android");
            return 0;
        }

        var bundle = manager.LoadBundleFile(inputPath, true);
        manager.LoadClassDatabaseFromPackage(bundle.file.Header.EngineVersion);
        int totalShaders = 0, totalSkipped = 0;
        var modifiedAfiles = new HashSet<AssetsFileInstance>();
        foreach (var dirInfo in bundle.file.BlockAndDirInfo.DirectoryInfos)
        {
            if ((dirInfo.Flags & 4) == 0) continue;
            var afile = manager.LoadAssetsFileFromBundle(bundle, dirInfo.Name);
            bool anyChange = false;
            foreach (var asset in afile.file.GetAssetsOfType(AssetClassID.Shader))
            {
                var bf = manager.GetBaseField(afile, asset);
                if (bf == null) continue;
                if (StripToVulkanOnly(bf))
                {
                    asset.SetNewData(bf);
                    totalShaders++;
                    anyChange = true;
                }
                else totalSkipped++;
            }
            // Update BuildTarget Linux→Android on every inner serialized file.
            if (afile.file.Metadata.TargetPlatform == LINUX64_BUILD_TARGET ||
                afile.file.Metadata.TargetPlatform != ANDROID_BUILD_TARGET)
            {
                afile.file.Metadata.TargetPlatform = ANDROID_BUILD_TARGET;
                anyChange = true;
            }
            if (anyChange)
            {
                dirInfo.SetNewData(afile.file);
                modifiedAfiles.Add(afile);
            }
        }

        Console.Error.WriteLine($"  {Path.GetFileName(inputPath)}: {totalShaders} stripped, {totalSkipped} skipped");

        // Always write — even if no shaders changed, we want the BuildTarget bump.
        var tempPath = outputPath + ".tmp";
        using (var fs = File.Create(tempPath))
        using (var writer = new AssetsFileWriter(fs))
            bundle.file.Write(writer);
        if (File.Exists(outputPath)) File.Delete(outputPath);
        File.Move(tempPath, outputPath);
        return 0;
    }

    // Mutate the shader's blob arrays to keep only the Vulkan (platform 18)
    // slice. Returns false if the shader has no Vulkan slice (caller should
    // pass-through the original).
    static bool StripToVulkanOnly(AssetTypeValueField bf)
    {
        var platformsArr = bf["platforms.Array"];
        if (platformsArr.AsArray.size == 0) return false;

        // Find the slot whose value is 18 (vulkan).
        int vulkanIdx = -1;
        for (int i = 0; i < platformsArr.AsArray.size; i++)
        {
            if (platformsArr[i].AsInt == 18) { vulkanIdx = i; break; }
        }
        if (vulkanIdx < 0) return false;

        // Read the per-platform arrays. Each array's element is either a
        // direct uint or a wrapper (`.Array[0]`) depending on the asset type.
        uint ReadVal(AssetTypeValueField outer, int idx)
        {
            var inner = outer[idx];
            if (inner.Children.Count > 0 && inner.Children[0].FieldName == "Array")
                return inner["Array"][0].AsUInt;
            return inner.AsUInt;
        }
        void SetVal(AssetTypeValueField outer, int idx, uint v)
        {
            var inner = outer[idx];
            if (inner.Children.Count > 0 && inner.Children[0].FieldName == "Array")
                inner["Array"][0].AsUInt = v;
            else
                inner.AsUInt = v;
        }

        var offsetsArr = bf["offsets.Array"];
        var compressedLengthsArr = bf["compressedLengths.Array"];
        var decompressedLengthsArr = bf["decompressedLengths.Array"];

        uint vulkanOffset = ReadVal(offsetsArr, vulkanIdx);
        uint vulkanCompressedLen = ReadVal(compressedLengthsArr, vulkanIdx);
        uint vulkanDecompressedLen = ReadVal(decompressedLengthsArr, vulkanIdx);

        // Extract the Vulkan slice from the shared compressedBlob.
        var compressedBlob = bf["compressedBlob.Array"].AsByteArray;
        var vulkanSlice = new byte[vulkanCompressedLen];
        Array.Copy(compressedBlob, (int)vulkanOffset, vulkanSlice, 0, (int)vulkanCompressedLen);

        // Reduce platforms[] to a single element holding 18, and rewrite the
        // per-platform arrays accordingly. AssetTypeValueField doesn't expose
        // a clean array-truncate, but moving the desired element to slot[0]
        // and shortening size = 1 via array AsArray.size works for primitive
        // arrays.
        if (vulkanIdx != 0)
        {
            // Copy the values down to slot[0].
            platformsArr[0].AsInt = platformsArr[vulkanIdx].AsInt;
            SetVal(offsetsArr, 0, ReadVal(offsetsArr, vulkanIdx));
            SetVal(compressedLengthsArr, 0, ReadVal(compressedLengthsArr, vulkanIdx));
            SetVal(decompressedLengthsArr, 0, ReadVal(decompressedLengthsArr, vulkanIdx));
        }
        SetVal(offsetsArr, 0, 0); // The slice starts at byte 0 of the new blob.
        // Resize down to 1 element. AssetTypeArrayInformation.size works for
        // primitive int/uint arrays — the writer truncates to that size.
        var pa = platformsArr.AsArray; pa.size = 1; platformsArr.AsArray = pa;
        var oa = offsetsArr.AsArray; oa.size = 1; offsetsArr.AsArray = oa;
        var ca = compressedLengthsArr.AsArray; ca.size = 1; compressedLengthsArr.AsArray = ca;
        var da = decompressedLengthsArr.AsArray; da.size = 1; decompressedLengthsArr.AsArray = da;
        // Also truncate the Children list so the serializer doesn't try to
        // write the stale extra elements.
        platformsArr.Children = new List<AssetTypeValueField> { platformsArr.Children[0] };
        offsetsArr.Children = new List<AssetTypeValueField> { offsetsArr.Children[0] };
        compressedLengthsArr.Children = new List<AssetTypeValueField> { compressedLengthsArr.Children[0] };
        decompressedLengthsArr.Children = new List<AssetTypeValueField> { decompressedLengthsArr.Children[0] };

        bf["compressedBlob.Array"].AsByteArray = vulkanSlice;
        return true;
    }
}
