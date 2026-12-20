using Mono.Cecil;
using Mono.Cecil.Cil;

namespace BundleSurgery;

// stub-missing <assembly-dir> <reference-dir>: gives every type and member the
// staged assemblies use, and their own engine assemblies do not have, a
// definition that throws NotSupportedException when it runs.
//
// A desktop game is compiled against the desktop engine, and the Android
// engine assemblies it is converted against lack some of that API (Unity
// 2017.4: UnityEngine.MovieTexture and WWW.GetMovieTexture). A Unity build
// runs UnityLinker, which writes exactly these stubs into the engine
// assemblies; il2cpp itself stops at the first reference it cannot resolve
// ("Failed to resolve type reference"). This pipeline does not run the
// linker, so this is that one step of it.
//
// A missing type's shape -- its base type, whether it is a value type -- is
// read from the same type in <reference-dir>, the depot's own (desktop)
// assemblies; members take their signatures from the references themselves.
// Only definitions are added: nothing that already resolves is touched, and a
// second run finds nothing to do.
internal static class StubMissing
{
    sealed class Resolver : BaseAssemblyResolver
    {
        readonly Dictionary<string, AssemblyDefinition> loaded = new(StringComparer.OrdinalIgnoreCase);
        public void Add(AssemblyDefinition a) => loaded[a.Name.Name] = a;
        public override AssemblyDefinition Resolve(AssemblyNameReference name) =>
            loaded.TryGetValue(name.Name, out var a) ? a : base.Resolve(name);
    }

    public static int Run(string assemblyDir, string referenceDir)
    {
        var resolver = new Resolver();
        resolver.AddSearchDirectory(assemblyDir);
        var assemblies = new Dictionary<string, AssemblyDefinition>(StringComparer.OrdinalIgnoreCase);
        var paths = new Dictionary<AssemblyDefinition, string>();
        foreach (var path in Directory.GetFiles(assemblyDir, "*.dll").Order(StringComparer.Ordinal))
        {
            var a = AssemblyDefinition.ReadAssembly(path, new ReaderParameters { AssemblyResolver = resolver, InMemory = true });
            assemblies[a.Name.Name] = a;
            paths[a] = path;
            resolver.Add(a);
        }
        var references = new Dictionary<string, TypeDefinition>(StringComparer.Ordinal);
        if (Directory.Exists(referenceDir))
        {
            foreach (var path in Directory.GetFiles(referenceDir, "*.dll"))
            {
                try
                {
                    var m = ModuleDefinition.ReadModule(path, new ReaderParameters { InMemory = true });
                    foreach (var t in m.Types) references.TryAdd($"{m.Assembly.Name.Name}|{t.FullName}", t);
                }
                catch (BadImageFormatException) { }
            }
        }

        var changed = new HashSet<AssemblyDefinition>();
        var added = new List<string>();

        // Types first: a missing member is usually on a missing type.
        foreach (var a in assemblies.Values.ToList())
        {
            foreach (var tr in a.MainModule.GetTypeReferences().ToList())
            {
                if (tr.DeclaringType != null || TryResolve(tr) != null) continue;
                if (tr.Scope is not AssemblyNameReference scope || !assemblies.TryGetValue(scope.Name, out var target)) continue;
                var module = target.MainModule;
                if (module.GetType(tr.Namespace, tr.Name) != null) continue;
                references.TryGetValue($"{scope.Name}|{tr.FullName}", out var shape);
                var def = new TypeDefinition(tr.Namespace, tr.Name,
                    TypeAttributes.Public | (shape?.IsValueType == true ? TypeAttributes.Sealed | TypeAttributes.SequentialLayout : TypeAttributes.Class) | TypeAttributes.BeforeFieldInit,
                    shape?.BaseType != null ? module.ImportReference(shape.BaseType) : module.TypeSystem.Object);
                module.Types.Add(def);
                changed.Add(target);
                added.Add($"{scope.Name}: type {tr.FullName}");
            }
        }

        foreach (var a in assemblies.Values.ToList())
        {
            foreach (var mr in a.MainModule.GetMemberReferences().ToList())
            {
                var owner = mr.DeclaringType;
                if (owner == null || owner is TypeSpecification) continue;
                if (TryResolveMember(mr)) continue;
                var type = TryResolve(owner);
                if (type == null || !assemblies.ContainsValue(type.Module.Assembly)) continue;
                var module = type.Module;
                if (mr is MethodReference method)
                {
                    if (method.HasGenericParameters || method.ReturnType.ContainsGenericParameter ||
                        method.Parameters.Any(p => p.ParameterType.ContainsGenericParameter)) continue;
                    if (type.Methods.Any(m => m.Name == method.Name && SameSignature(m, method))) continue;
                    var attrs = MethodAttributes.Public | MethodAttributes.HideBySig;
                    if (!method.HasThis) attrs |= MethodAttributes.Static;
                    if (method.Name is ".ctor" or ".cctor") attrs |= MethodAttributes.SpecialName | MethodAttributes.RTSpecialName;
                    else if (method.Name.StartsWith("get_") || method.Name.StartsWith("set_")) attrs |= MethodAttributes.SpecialName;
                    var def = new MethodDefinition(method.Name, attrs, module.ImportReference(method.ReturnType));
                    foreach (var p in method.Parameters)
                        def.Parameters.Add(new ParameterDefinition(p.Name, p.Attributes, module.ImportReference(p.ParameterType)));
                    var il = def.Body.GetILProcessor();
                    il.Emit(OpCodes.Ldstr, $"{type.FullName}.{method.Name} is not available on this platform");
                    il.Emit(OpCodes.Newobj, NotSupported(module, assemblies));
                    il.Emit(OpCodes.Throw);
                    type.Methods.Add(def);
                }
                else if (mr is FieldReference field)
                {
                    if (field.FieldType.ContainsGenericParameter || type.Fields.Any(f => f.Name == field.Name)) continue;
                    type.Fields.Add(new FieldDefinition(field.Name, FieldAttributes.Public, module.ImportReference(field.FieldType)));
                }
                else continue;
                changed.Add(type.Module.Assembly);
                added.Add($"{type.Module.Assembly.Name.Name}: {mr.FullName}");
            }
        }

        foreach (var a in changed)
        {
            var path = paths[a];
            a.Write(path + ".tmp");
            File.Move(path + ".tmp", path, overwrite: true);
        }
        foreach (var line in added) Console.Error.WriteLine($"  stub {line}");
        Console.Error.WriteLine($"  {added.Count} stub(s) in {changed.Count} assembly/assemblies");
        return 0;
    }

    static TypeDefinition? TryResolve(TypeReference t)
    {
        try { return t.Resolve(); } catch (AssemblyResolutionException) { return null; }
    }

    static bool TryResolveMember(MemberReference m)
    {
        try { return m.Resolve() != null; } catch (AssemblyResolutionException) { return true; }
    }

    static bool SameSignature(MethodDefinition a, MethodReference b) =>
        a.Parameters.Count == b.Parameters.Count && a.HasThis == b.HasThis &&
        a.ReturnType.FullName == b.ReturnType.FullName &&
        a.Parameters.Select(p => p.ParameterType.FullName).SequenceEqual(b.Parameters.Select(p => p.ParameterType.FullName));

    static MethodReference NotSupported(ModuleDefinition module, Dictionary<string, AssemblyDefinition> assemblies)
    {
        var corlib = assemblies.TryGetValue("mscorlib", out var m) ? m.MainModule : null;
        var type = corlib?.GetType("System", "NotSupportedException")
            ?? throw new InvalidOperationException("no System.NotSupportedException among the assemblies");
        var ctor = type.Methods.First(c => c.IsConstructor && !c.IsStatic && c.Parameters.Count == 1 &&
                                           c.Parameters[0].ParameterType.MetadataType == MetadataType.String);
        return module.ImportReference(ctor);
    }
}
