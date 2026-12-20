using Mono.Cecil;
using Mono.Cecil.Cil;

namespace BundleSurgery;

// patch-game <assembly-dir> [--module <name>]... [--plugin <dll>]...
//
// IL patches, applied to a game's staged assemblies before IL2CPP converts
// them. Two kinds, run in that order:
//
//   * shared modules (core/unity/il-patches/<name>/, compiled into this tool):
//     fixes that are not about one game -- an engine line's bug, a middleware
//     library on Android, a Windows API -- chosen by the engine line
//     (core/unity/engines/<line>.json "ilPatches") and the game's game.json
//     ("ilPatches.core"). Each implements IIlPatchModule.
//   * the game's own (games/<name>/il-patches/), compiled into an assembly of
//     their own (GamePatches.csproj) that the APK carries with the game and
//     this loads as a plugin. Each implements IGamePatches.
//
// So a game's patches are not part of this tool: changing them changes
// that game's assets and nothing else, and this tool names no game.
public interface IGamePatches
{
    void Apply(GamePatchContext context);
}

/// <summary>A shared IL patch, selected by name.</summary>
public interface IIlPatchModule
{
    /// <summary>The name a game.json or engine line selects it by: its folder under core/unity/il-patches.</summary>
    string Name { get; }

    void Apply(GamePatchContext context);
}

public sealed class GamePatchContext(string assemblyDir)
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
    /// Every assembly in the directory that the game brought rather than the
    /// class library: what a shared module looks through when it cannot know
    /// which of a game's assemblies has what it fixes.
    /// </summary>
    public IEnumerable<string> GameAssemblies() =>
        Directory.EnumerateFiles(AssemblyDir, "*.dll")
            .Select(Path.GetFileName)
            .Where(n => n != null && !IsClassLibrary(n!))
            .Select(n => n!)
            .OrderBy(n => n, StringComparer.Ordinal);

    static bool IsClassLibrary(string name) =>
        name is "mscorlib.dll" or "netstandard.dll" || name.StartsWith("System", StringComparison.Ordinal) ||
        name.StartsWith("Mono.", StringComparison.Ordinal) || name.StartsWith("UnityEngine", StringComparison.Ordinal) ||
        name.StartsWith("Unity.", StringComparison.Ordinal);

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
public static class Il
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

    /// <summary>The local an ldloc-family instruction loads, or null.</summary>
    public static VariableDefinition? LocalLoaded(MethodDefinition method, Instruction? load)
    {
        if (load == null) return null;
        var locals = method.Body.Variables;
        return load.OpCode.Code switch
        {
            Code.Ldloc_0 => locals.ElementAtOrDefault(0),
            Code.Ldloc_1 => locals.ElementAtOrDefault(1),
            Code.Ldloc_2 => locals.ElementAtOrDefault(2),
            Code.Ldloc_3 => locals.ElementAtOrDefault(3),
            Code.Ldloc or Code.Ldloc_S => load.Operand as VariableDefinition,
            _ => null,
        };
    }

    /// <summary>Replaces a method's whole body with what <paramref name="emit"/> writes.</summary>
    public static void Replace(MethodDefinition method, Action<ILProcessor> emit)
    {
        var body = method.Body;
        body.Instructions.Clear();
        body.ExceptionHandlers.Clear();
        body.Variables.Clear();
        emit(body.GetILProcessor());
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
    public static IReadOnlyDictionary<string, IIlPatchModule> Modules { get; } =
        typeof(IIlPatchModule).Assembly.GetTypes()
            .Where(t => t.IsClass && !t.IsAbstract && typeof(IIlPatchModule).IsAssignableFrom(t))
            .Select(t => (IIlPatchModule)Activator.CreateInstance(t)!)
            .ToDictionary(p => p.Name, StringComparer.Ordinal);

    public static int Run(string[] args)
    {
        var assemblyDir = args[1];
        var modules = new List<string>();
        var plugins = new List<string>();
        for (int i = 2; i < args.Length; i++)
        {
            switch (args[i])
            {
                case "--module" when i + 1 < args.Length: modules.Add(args[++i]); break;
                case "--plugin" when i + 1 < args.Length: plugins.Add(args[++i]); break;
                default:
                    Console.Error.WriteLine($"  ✗ patch-game: unexpected argument {args[i]}");
                    return 2;
            }
        }
        if (!Directory.Exists(assemblyDir))
        {
            Console.Error.WriteLine($"  ✗ no assembly directory {assemblyDir}");
            return 1;
        }
        var unknown = modules.Where(m => !Modules.ContainsKey(m)).ToList();
        if (unknown.Count > 0)
        {
            Console.Error.WriteLine($"  ✗ no IL patch module {string.Join(", ", unknown)} (have: {string.Join(", ", Modules.Keys.Order(StringComparer.Ordinal))})");
            return 2;
        }

        var context = new GamePatchContext(assemblyDir);
        foreach (var name in modules)
        {
            int before = context.Applied.Count;
            Modules[name].Apply(context);
            if (context.Applied.Count == before) Console.Error.WriteLine($"  ✗ module {name} changed nothing");
        }
        foreach (var plugin in plugins)
        {
            // Into the default context, where this tool and Mono.Cecil already
            // are: the plugin was built against both and must bind to these
            // copies, not load its own.
            var assembly = System.Reflection.Assembly.LoadFrom(Path.GetFullPath(plugin));
            var found = assembly.GetTypes()
                .Where(t => t.IsClass && !t.IsAbstract && typeof(IGamePatches).IsAssignableFrom(t))
                .ToList();
            if (found.Count == 0)
            {
                Console.Error.WriteLine($"  ✗ {Path.GetFileName(plugin)} has no IGamePatches");
                return 2;
            }
            foreach (var t in found) ((IGamePatches)Activator.CreateInstance(t, nonPublic: true)!).Apply(context);
        }
        if (context.Applied.Count == 0)
        {
            Console.Error.WriteLine("  no patch applied");
            return 1;
        }
        Console.Error.WriteLine($"  patched: {string.Join(", ", context.Applied)}");
        return 0;
    }
}