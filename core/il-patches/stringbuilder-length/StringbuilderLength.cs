using Mono.Cecil;
using Mono.Cecil.Cil;
using Mono.Cecil.Rocks;
using static BundleSurgery.Il;

namespace BundleSurgery.IlPatches;

// stringbuilder-length: String::get_Length called on a StringBuilder
// becomes StringBuilder::get_Length.
//
// Some obfuscators (string-literal encryption) emit a call to
// String::get_Length on a StringBuilder. Mono happens to read the right
// field and runs it; IL2CPP's generated C++ does not compile. Retargeted
// wherever the receiver is a StringBuilder local.
internal sealed class StringBuilderLengthModule : IIlPatchModule
{
    public string Name => "stringbuilder-length";

    public void Apply(GamePatchContext context)
    {
        foreach (var file in context.GameAssemblies())
            context.Patch(file, module =>
            {
                if (StringBuilderLength(module) is int n and > 0) context.Report($"{file}: StringBuilder.Length fixed ({n} site(s))");
            });
    }

    static int StringBuilderLength(ModuleDefinition module)
    {
        MethodReference? builderLength = null;
        int n = 0;
        foreach (var method in module.GetTypes().SelectMany(t => t.Methods).Where(m => m.HasBody))
        {
            foreach (var call in method.Body.Instructions)
            {
                if (call.OpCode != OpCodes.Call && call.OpCode != OpCodes.Callvirt) continue;
                if (call.Operand is not MethodReference m || m.FullName != "System.Int32 System.String::get_Length()") continue;
                var local = LocalLoaded(method, call.Previous);
                if (local?.VariableType.FullName != "System.Text.StringBuilder") continue;
                if (builderLength == null)
                {
                    builderLength = new MethodReference("get_Length", module.TypeSystem.Int32, local.VariableType) { HasThis = true };
                    builderLength = module.ImportReference(builderLength);
                }
                call.OpCode = OpCodes.Callvirt;
                call.Operand = builderLength;
                n++;
            }
        }
        return n;
    }
}
