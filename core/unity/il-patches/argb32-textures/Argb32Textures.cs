using Mono.Cecil;
using Mono.Cecil.Cil;
using Mono.Cecil.Rocks;
using static BundleSurgery.Il;

namespace BundleSurgery.IlPatches;

// argb32-textures: textures made at runtime as ARGB32 are made as RGBA32.
//
// An engine-line fix (core/unity/engines/<line>.json "ilPatches"): the player's
// Vulkan upload of ARGB32 pixels puts the channels in the wrong places, so a
// texture a game fills with SetPixels shows wrong colours and, worse, wrong
// alpha (a fog or mask texture then hides everything). The same pixels as
// RGBA32 upload as they are, and SetPixels is format-agnostic. Every
// `new Texture2D(w, h, TextureFormat.ARGB32, mipmap)` gets RGBA32.
internal sealed class Argb32TexturesModule : IIlPatchModule
{
    public string Name => "argb32-textures";

    public void Apply(GamePatchContext context)
    {
        foreach (var file in context.GameAssemblies())
            context.Patch(file, module =>
            {
                if (RgbaTextures(module) is int n and > 0) context.Report($"{file}: {n} runtime texture(s) made RGBA32");
            });
    }

    static int RgbaTextures(ModuleDefinition module)
    {
        const int ARGB32 = 5, RGBA32 = 4;
        int n = 0;
        foreach (var method in module.GetTypes().SelectMany(t => t.Methods).Where(m => m.HasBody))
        {
            foreach (var ctor in method.Body.Instructions.Where(i => i.OpCode == OpCodes.Newobj && i.Operand is MethodReference m &&
                         m.DeclaringType.FullName == "UnityEngine.Texture2D" && m.Parameters.Count == 4 &&
                         m.Parameters[2].ParameterType.FullName == "UnityEngine.TextureFormat"))
            {
                var format = ctor.Previous?.Previous;
                if (format == null || Constant(format) != ARGB32) continue;
                format.OpCode = OpCodes.Ldc_I4;
                format.Operand = RGBA32;
                n++;
            }
        }
        return n;
    }
}
