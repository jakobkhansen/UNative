using Mono.Cecil;
using Mono.Cecil.Cil;

namespace BundleSurgery;

// patch-game <gameId> <assembly-dir>: a game's own IL patches, applied to its
// staged assemblies before IL2CPP converts them.
//
// The patches are not part of this tool's source. Each game keeps them in
// games/<name>/il-patches/*.cs, the csproj compiles them in, and they register
// themselves by implementing IGamePatches -- so this file, and the rest of the
// tool, names no game.
internal interface IGamePatches
{
    /// <summary>The game's id, as in its game.json ("ilPatches").</summary>
    string GameId { get; }

    void Apply(GamePatchContext context);
}

internal sealed class GamePatchContext(string assemblyDir)
{
    public string AssemblyDir { get; } = Path.GetFullPath(assemblyDir);
    public List<string> Applied { get; } = new();

    /// <summary>
    /// Loads <paramref name="file"/> from the assembly directory and runs
    /// <paramref name="patch"/> on it. The patch reports what it changed with
    /// <see cref="Report"/>; the assembly is written back only if it did. A
    /// missing assembly is logged and skipped.
    /// </summary>
    public void Patch(string file, Action<ModuleDefinition> patch)
    {
        var path = Path.Combine(AssemblyDir, file);
        if (!File.Exists(path))
        {
            Console.Error.WriteLine($"  ✗ {file} not found");
            return;
        }
        int before = Applied.Count;
        using (var resolver = new DefaultAssemblyResolver())
        {
            resolver.AddSearchDirectory(AssemblyDir);
            using var module = ModuleDefinition.ReadModule(path, new ReaderParameters { AssemblyResolver = resolver, InMemory = true });
            patch(module);
            if (Applied.Count == before) return;
            module.Write(path + ".tmp");
        }
        File.Move(path + ".tmp", path, overwrite: true);
    }

    public void Report(string description) => Applied.Add(description);

    /// <summary>
    /// A static method of one of the port's own assemblies, staged beside the
    /// game's, imported into <paramref name="module"/> so a patch can call it.
    /// </summary>
    public MethodReference? AssemblyMethod(ModuleDefinition module, string assembly, string type, string name)
    {
        var path = Path.Combine(AssemblyDir, assembly + ".dll");
        if (!File.Exists(path))
        {
            Console.Error.WriteLine($"  ✗ {assembly}.dll is not among the assemblies");
            return null;
        }
        using var source = ModuleDefinition.ReadModule(path);
        var method = source.GetType(type)?.Methods.FirstOrDefault(m => m.Name == name);
        if (method == null)
        {
            Console.Error.WriteLine($"  ✗ {type}.{name} not found in {assembly}");
            return null;
        }
        return module.ImportReference(method);
    }
}

// Cecil helpers that patches of any game need.
internal static class Il
{
    public static MethodDefinition? Method(ModuleDefinition module, string type, string name) =>
        module.GetType(type)?.Methods.FirstOrDefault(m => m.Name == name && m.HasBody);

    public static MethodDefinition? InheritedGetter(TypeDefinition? type, string name)
    {
        for (var t = type; t != null; t = t.BaseType?.Resolve())
        {
            var method = t.Methods.FirstOrDefault(m => m.Name == name && !m.IsStatic && !m.HasParameters);
            if (method != null) return method;
        }
        return null;
    }

    /// <summary>The int32 an instruction loads, if it loads a constant.</summary>
    public static int? Constant(Instruction? i)
    {
        if (i == null) return null;
        if (i.OpCode == OpCodes.Ldc_I4_M1) return -1;
        if (i.OpCode.Code >= Code.Ldc_I4_0 && i.OpCode.Code <= Code.Ldc_I4_8) return i.OpCode.Code - Code.Ldc_I4_0;
        if (i.OpCode == OpCodes.Ldc_I4_S) return (sbyte)i.Operand;
        if (i.OpCode == OpCodes.Ldc_I4) return (int)i.Operand;
        return null;
    }

    /// <summary>Makes a constant-loading instruction load <paramref name="to"/> instead.</summary>
    public static bool SetConstant(MethodDefinition method, Instruction value, int to)
    {
        var replacement = method.Body.GetILProcessor().Create(OpCodes.Ldc_I4, to);
        value.OpCode = replacement.OpCode;
        value.Operand = replacement.Operand;
        return true;
    }

    /// <summary>
    /// The first instruction of a call whose arguments are all constants, so a
    /// branch can jump straight to the call; null if any argument is not.
    /// </summary>
    public static Instruction? ConstantArguments(Instruction call)
    {
        var start = call;
        for (int n = 0; n < ((MethodReference)call.Operand).Parameters.Count; n++)
        {
            start = start.Previous;
            if (start == null) return null;
            var code = start.OpCode.Code;
            if (code != Code.Ldstr && (code < Code.Ldnull || code > Code.Ldc_R8)) return null;
        }
        return start;
    }
}

internal static class PatchGame
{
    public static IReadOnlyDictionary<string, IGamePatches> Registered { get; } =
        typeof(IGamePatches).Assembly.GetTypes()
            .Where(t => t.IsClass && !t.IsAbstract && typeof(IGamePatches).IsAssignableFrom(t))
            .Select(t => (IGamePatches)Activator.CreateInstance(t)!)
            .ToDictionary(p => p.GameId, StringComparer.Ordinal);

    public static int Run(string gameId, string assemblyDir)
    {
        if (!Registered.TryGetValue(gameId, out var patches))
        {
            var known = Registered.Keys.Order(StringComparer.Ordinal).ToList();
            Console.Error.WriteLine($"  ✗ no IL patches for game \"{gameId}\" (have: {(known.Count == 0 ? "none" : string.Join(", ", known))})");
            return 2;
        }
        if (!Directory.Exists(assemblyDir))
        {
            Console.Error.WriteLine($"  ✗ no assembly directory {assemblyDir}");
            return 1;
        }
        var context = new GamePatchContext(assemblyDir);
        patches.Apply(context);
        if (context.Applied.Count == 0)
        {
            Console.Error.WriteLine("  no patch applied");
            return 1;
        }
        Console.Error.WriteLine($"  patched: {string.Join(", ", context.Applied)}");
        return 0;
    }
}
