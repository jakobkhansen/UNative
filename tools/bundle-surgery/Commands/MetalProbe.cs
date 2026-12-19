using AssetsTools.NET;
using AssetsTools.NET.Extra;
using System.Collections.Concurrent;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace BundleSurgery;

static class MetalProbe
{
    public static int Run(string source, string output)
    {
        source = Path.GetFullPath(source);
        output = Path.GetFullPath(output);
        Directory.CreateDirectory(output);
        var inputs = File.Exists(source) ? new[] { source } :
            Directory.EnumerateFiles(source, "*", SearchOption.AllDirectories)
                .Where(p => p.EndsWith(".bundle", StringComparison.OrdinalIgnoreCase) ||
                            p.EndsWith(".assets", StringComparison.OrdinalIgnoreCase) ||
                            Path.GetFileName(p) == "unity_builtin_extra").ToArray();
        var entries = new ConcurrentBag<object>();
        var hashes = new ConcurrentDictionary<string, byte>();
        var errors = new ConcurrentBag<string>();
        int shaders = 0, programs = 0, scanned = 0;
        Parallel.ForEach(inputs, new ParallelOptions { MaxDegreeOfParallelism = 4 }, path =>
        {
            var manager = new AssetsManager();
            try
            {
                manager.LoadClassPackage(Surgery.ClassDataPath);
                var files = new List<AssetsFileInstance>();
                if (path.EndsWith(".bundle", StringComparison.OrdinalIgnoreCase))
                {
                    var bundle = manager.LoadBundleFile(path, true);
                    manager.LoadClassDatabaseFromPackage(bundle.file.Header.EngineVersion);
                    foreach (var directory in bundle.file.BlockAndDirInfo.DirectoryInfos)
                        if ((directory.Flags & 4) != 0)
                            files.Add(manager.LoadAssetsFileFromBundle(bundle, directory.Name));
                }
                else
                {
                    var file = manager.LoadAssetsFile(path);
                    manager.LoadClassDatabaseFromPackage(file.file.Metadata.UnityVersion);
                    files.Add(file);
                }
                foreach (var file in files)
                foreach (var info in file.file.GetAssetsOfType(AssetClassID.Shader))
                {
                    var shader = manager.GetBaseField(file, info);
                    int platform = shader["platforms"]["Array"].Children.FindIndex(c => c.AsUInt == 14);
                    if (platform < 0) continue;
                    Interlocked.Increment(ref shaders);
                    var table = ShaderConverter.ReadTable(shader, platform);
                    for (int index = 0; index < table.Count; index++)
                    {
                        var blob = table[index];
                        if (blob.Length < 8) continue;
                        int type = BitConverter.ToInt32(blob, 4);
                        if (type is not (23 or 24)) continue;
                        var (_, program) = ShaderConverter.ParseEntry(blob);
                        int start = program.AsSpan().IndexOf("#include <metal_stdlib>"u8);
                        if (start < 0)
                            throw new InvalidDataException($"Metal program {index} contains no MSL source");
                        int length = Array.IndexOf(program, (byte)0, start);
                        length = (length < 0 ? program.Length : length) - start;
                        var code = program.AsSpan(start, length).ToArray();
                        string hash = Convert.ToHexString(SHA256.HashData(code)).ToLowerInvariant();
                        if (hashes.TryAdd(hash, 0))
                            File.WriteAllBytes(Path.Combine(output, hash + ".metal"), code);
                        entries.Add(new
                        {
                            file = Path.GetRelativePath(Directory.Exists(source) ? source : Path.GetDirectoryName(source)!, path),
                            asset = info.PathId,
                            shader = shader["m_ParsedForm"]["m_Name"].AsString,
                            index,
                            stage = type == 23 ? "vert" : "frag",
                            hash,
                            bytes = length,
                        });
                        Interlocked.Increment(ref programs);
                    }
                }
            }
            catch (Exception e)
            {
                errors.Add($"{path}: {e.Message}");
            }
            finally
            {
                manager.UnloadAll();
                int done = Interlocked.Increment(ref scanned);
                if (done % 250 == 0) Console.Error.WriteLine($"scanned {done}/{inputs.Length} files");
            }
        });
        using (var writer = new StreamWriter(Path.Combine(output, "manifest.jsonl"), false, new UTF8Encoding(false)))
            foreach (var entry in entries) writer.WriteLine(JsonSerializer.Serialize(entry));
        File.WriteAllLines(Path.Combine(output, "errors.txt"), errors);
        Console.WriteLine(JsonSerializer.Serialize(new { files = scanned, shaders, programs, uniqueSources = hashes.Count, failures = errors.Count }));
        foreach (var error in errors.Take(10)) Console.Error.WriteLine(error);
        return errors.IsEmpty ? 0 : 1;
    }
}
