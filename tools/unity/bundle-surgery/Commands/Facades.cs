using System.Reflection.Metadata;
using System.Reflection.PortableExecutable;

namespace BundleSurgery;

// add-facades: copy into a staged assembly directory every facade assembly
// (netstandard, System.Runtime, ...) that the assemblies there reference,
// directly or through another facade, and that is not there yet.
internal static class Facades
{
    public static int Add(string assemblyDir, string facadesDir)
    {
        var present = new HashSet<string>(
            Directory.GetFiles(assemblyDir, "*.dll").Select(Path.GetFileNameWithoutExtension)!,
            StringComparer.OrdinalIgnoreCase);
        var available = Directory.GetFiles(facadesDir, "*.dll")
            .ToDictionary(p => Path.GetFileNameWithoutExtension(p), StringComparer.OrdinalIgnoreCase);

        var queue = new Queue<string>(Directory.GetFiles(assemblyDir, "*.dll"));
        var added = new List<string>();
        while (queue.Count > 0)
        {
            foreach (var name in References(queue.Dequeue()))
            {
                if (present.Contains(name) || !available.TryGetValue(name, out var facade)) continue;
                var dest = Path.Combine(assemblyDir, Path.GetFileName(facade));
                File.Copy(facade, dest, overwrite: true);
                present.Add(name);
                added.Add(name);
                queue.Enqueue(dest);
            }
        }
        added.Sort(StringComparer.Ordinal);
        Console.Error.WriteLine($"  {added.Count} facade(s) added: {string.Join(", ", added)}");
        return 0;
    }

    static List<string> References(string path)
    {
        using var stream = File.OpenRead(path);
        using var pe = new PEReader(stream);
        if (!pe.HasMetadata) return new List<string>();
        var md = pe.GetMetadataReader();
        return md.AssemblyReferences.Select(h => md.GetString(md.GetAssemblyReference(h).Name)).ToList();
    }
}
