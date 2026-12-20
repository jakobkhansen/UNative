using Mono.Cecil;
using Mono.Cecil.Cil;
using Mono.Cecil.Rocks;
using static BundleSurgery.Il;

namespace BundleSurgery.IlPatches;

// windows-imports: P/Invokes into Windows' own user-interface libraries
// answer as no-ops.
//
// Desktop games call user32 and friends for window and cursor handling --
// clipping the cursor, moving and resizing the window, finding a monitor.
// None of it means anything on Android, and each call throws
// DllNotFoundException out of the method that makes it (often a Start() or
// an options menu). Every such import in the game's assemblies becomes an
// ordinary method that does nothing: out parameters zeroed, the result the
// type's default (false, 0, IntPtr.Zero). Only the libraries below, never
// kernel32 or a game's own plugins, whose absence a port has to decide on.
internal sealed class WindowsImportsModule : IIlPatchModule
{
    static readonly HashSet<string> WindowsLibraries = new(StringComparer.OrdinalIgnoreCase)
    {
        "user32", "gdi32", "shell32", "dwmapi", "imm32", "winmm", "shcore",
    };

    public string Name => "windows-imports";

    public void Apply(GamePatchContext context)
    {
        foreach (var file in context.GameAssemblies())
            context.Patch(file, module =>
            {
                if (NoWindowsApi(module) is int n and > 0) context.Report($"{file}: {n} Windows UI import(s) answer as no-ops");
            });
    }

    internal static int NoWindowsApi(ModuleDefinition module)
    {
        int n = 0;
        foreach (var method in module.GetTypes().SelectMany(t => t.Methods).ToList())
        {
            if (!method.IsPInvokeImpl || method.PInvokeInfo == null) continue;
            var library = method.PInvokeInfo.Module.Name;
            var name = library.EndsWith(".dll", StringComparison.OrdinalIgnoreCase) ? library[..^4] : library;
            if (!WindowsLibraries.Contains(name)) continue;
            // In this order: Cecil's PInvokeInfo setter turns PInvokeImpl back on.
            method.PInvokeInfo = null;
            method.IsPInvokeImpl = false;
            method.IsPreserveSig = false;
            method.ImplAttributes = MethodImplAttributes.IL | MethodImplAttributes.Managed;
            method.Body = new MethodBody(method);
            var il = method.Body.GetILProcessor();
            foreach (var p in method.Parameters.Where(p => p.IsOut && p.ParameterType is ByReferenceType))
            {
                il.Emit(OpCodes.Ldarg, p);
                il.Emit(OpCodes.Initobj, ((ByReferenceType)p.ParameterType).ElementType);
            }
            if (method.ReturnType.MetadataType != MetadataType.Void)
            {
                var result = new VariableDefinition(method.ReturnType);
                method.Body.Variables.Add(result);
                method.Body.InitLocals = true;
                il.Emit(OpCodes.Ldloca, result);
                il.Emit(OpCodes.Initobj, method.ReturnType);
                il.Emit(OpCodes.Ldloc, result);
            }
            il.Emit(OpCodes.Ret);
            n++;
        }
        return n;
    }
}
