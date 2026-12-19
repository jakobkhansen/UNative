using Mono.Cecil;
using System.Text;
using System.Text.RegularExpressions;

namespace BundleSurgery;

static class NativeExports
{
    public static int Run(string assemblyDir, string library, string output)
    {
        var names = new SortedSet<string>(StringComparer.Ordinal);
        foreach (string path in Directory.EnumerateFiles(assemblyDir, "*.dll").Order())
        {
            using var module = ModuleDefinition.ReadModule(path);
            foreach (var type in Types(module.Types))
            foreach (var method in type.Methods)
            {
                var import = method.PInvokeInfo;
                if (import == null || import.Module.Name != library) continue;
                string name = import.EntryPoint;
                if (!Regex.IsMatch(name, @"^[A-Za-z_][A-Za-z0-9_]*$"))
                    throw new InvalidDataException($"Entry point cannot be represented by an assembler identifier: {name}");
                names.Add(name);
            }
        }
        if (names.Count == 0) throw new InvalidDataException($"No imports of {library} found in {assemblyDir}");
        Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(output))!);
        var text = new StringBuilder();
        int index = 0;
        foreach (string name in names) text.Append("X(").Append(name).Append(", ").Append(index++).Append(")\n");
        string temporary = output + ".part";
        File.WriteAllText(temporary, text.ToString(), new UTF8Encoding(false));
        File.Move(temporary, output, overwrite: true);
        Console.WriteLine($"generated {names.Count} native entry points for {library}");
        return 0;
    }

    static IEnumerable<TypeDefinition> Types(IEnumerable<TypeDefinition> types)
    {
        foreach (var type in types)
        {
            yield return type;
            foreach (var nested in Types(type.NestedTypes)) yield return nested;
        }
    }
}
