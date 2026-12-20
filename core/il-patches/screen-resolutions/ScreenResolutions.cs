using Mono.Cecil;
using Mono.Cecil.Cil;
using Mono.Cecil.Rocks;
using static BundleSurgery.Il;

namespace BundleSurgery.IlPatches;

// screen-resolutions: Screen.resolutions is never empty.
//
// On the Android player Screen.resolutions is an empty array, and desktop
// games index into it without looking -- for the options menu's list, a
// "recommended" resolution, the startup size. The exception that follows
// ends whatever method asked, which can be far from the menu: a Start() that
// sets up rendering, say, leaving the game half-initialised.
//
// When the player's list is empty, every read gets the screen's exact
// integer fractions (1/4, 1/3, 1/2 where they divide both sides), smallest
// first, then the screen's own size last (games take the last entry as the
// native one). Choosing one calls Screen.SetResolution, which on Android
// renders at that size and scales it to the screen.
internal sealed class ScreenResolutionsModule : IIlPatchModule
{
    public string Name => "screen-resolutions";

    public void Apply(GamePatchContext context)
    {
        foreach (var file in context.GameAssemblies())
            context.Patch(file, module =>
            {
                if (Resolutions(module) is int n and > 0) context.Report($"{file}: {n} Screen.resolutions read(s) never empty");
            });
    }

    internal static int Resolutions(ModuleDefinition module)
    {
        var reads = module.GetTypes().SelectMany(t => t.Methods).Where(m => m.HasBody)
            .SelectMany(m => m.Body.Instructions)
            .Where(i => i.OpCode == OpCodes.Call && i.Operand is MethodReference m &&
                        m.Name == "get_resolutions" && m.DeclaringType.FullName == "UnityEngine.Screen")
            .ToList();
        if (reads.Count == 0)
        {
            return 0;
        }
        var helper = ResolutionsHelper(module, (MethodReference)reads[0].Operand);
        foreach (var read in reads) read.Operand = helper;
        return reads.Count;
    }

    // static class UnityNative.IlPatches.Screens
    // {
    //     static Resolution[] android;
    //     public static Resolution[] Resolutions()
    //     {
    //         Resolution[] all = Screen.resolutions;
    //         if (all != null && all.Length > 0) return all;
    //         if (android == null)
    //         {
    //             Resolution screen = Screen.currentResolution;   // first read: before any SetResolution
    //             int w = screen.width, h = screen.height, count = 0, i = 0;
    //             for (int k = 4; k >= 2; k--) if (w % k == 0 && h % k == 0) count++;
    //             android = new Resolution[count + 1];
    //             for (int k = 4; k >= 2; k--)
    //                 if (w % k == 0 && h % k == 0)
    //                 {
    //                     android[i].width = w / k; android[i].height = h / k;
    //                     android[i].refreshRate = screen.refreshRate; i++;
    //                 }
    //             android[i] = screen;
    //         }
    //         return android;
    //     }
    // }
    static MethodDefinition ResolutionsHelper(ModuleDefinition module, MethodReference unityResolutions)
    {
        var existing = module.GetType("UnityNative.IlPatches", "Screens");
        if (existing != null) return existing.Methods.First(m => m.Name == "Resolutions");

        var ts = module.TypeSystem;
        var type = new TypeDefinition("UnityNative.IlPatches", "Screens",
            TypeAttributes.Public | TypeAttributes.Abstract | TypeAttributes.Sealed | TypeAttributes.BeforeFieldInit, ts.Object);
        module.Types.Add(type);

        var array = (ArrayType)unityResolutions.ReturnType;
        var resolution = array.ElementType;
        var current = new MethodReference("get_currentResolution", resolution, unityResolutions.DeclaringType);
        MethodReference Accessor(string name, bool set)
        {
            var m = new MethodReference(name, set ? ts.Void : ts.Int32, resolution) { HasThis = true };
            if (set) m.Parameters.Add(new ParameterDefinition(ts.Int32));
            return m;
        }
        var getWidth = Accessor("get_width", false);
        var getHeight = Accessor("get_height", false);
        var getRefresh = Accessor("get_refreshRate", false);
        var setWidth = Accessor("set_width", true);
        var setHeight = Accessor("set_height", true);
        var setRefresh = Accessor("set_refreshRate", true);

        var cache = new FieldDefinition("android", FieldAttributes.Private | FieldAttributes.Static, array);
        type.Fields.Add(cache);
        var method = new MethodDefinition("Resolutions",
            MethodAttributes.Public | MethodAttributes.Static | MethodAttributes.HideBySig, array);
        type.Methods.Add(method);
        var all = new VariableDefinition(array);
        var screen = new VariableDefinition(resolution);
        var w = new VariableDefinition(ts.Int32);
        var h = new VariableDefinition(ts.Int32);
        var count = new VariableDefinition(ts.Int32);
        var k = new VariableDefinition(ts.Int32);
        var i = new VariableDefinition(ts.Int32);
        foreach (var v in new[] { all, screen, w, h, count, k, i }) method.Body.Variables.Add(v);
        method.Body.InitLocals = true;
        var il = method.Body.GetILProcessor();

        var fallback = il.Create(OpCodes.Ldsfld, cache);
        var built = il.Create(OpCodes.Ldsfld, cache);
        il.Emit(OpCodes.Call, unityResolutions);
        il.Emit(OpCodes.Stloc, all);
        il.Emit(OpCodes.Ldloc, all);
        il.Emit(OpCodes.Brfalse, fallback);
        il.Emit(OpCodes.Ldloc, all);
        il.Emit(OpCodes.Ldlen);
        il.Emit(OpCodes.Conv_I4);
        il.Emit(OpCodes.Brfalse, fallback);
        il.Emit(OpCodes.Ldloc, all);
        il.Emit(OpCodes.Ret);
        il.Append(fallback);
        il.Emit(OpCodes.Brtrue, built);
        il.Emit(OpCodes.Call, current);
        il.Emit(OpCodes.Stloc, screen);
        il.Emit(OpCodes.Ldloca, screen);
        il.Emit(OpCodes.Call, getWidth);
        il.Emit(OpCodes.Stloc, w);
        il.Emit(OpCodes.Ldloca, screen);
        il.Emit(OpCodes.Call, getHeight);
        il.Emit(OpCodes.Stloc, h);

        // for (k = 4; k >= 2; k--) if (w % k == 0 && h % k == 0) <body>
        void ForEachExactFraction(Action body)
        {
            il.Emit(OpCodes.Ldc_I4_4);
            il.Emit(OpCodes.Stloc, k);
            var cond = il.Create(OpCodes.Ldloc, k);
            var next = il.Create(OpCodes.Ldloc, k);
            il.Emit(OpCodes.Br, cond);
            var top = il.Create(OpCodes.Ldloc, w);
            il.Append(top);
            il.Emit(OpCodes.Ldloc, k);
            il.Emit(OpCodes.Rem);
            il.Emit(OpCodes.Brtrue, next);
            il.Emit(OpCodes.Ldloc, h);
            il.Emit(OpCodes.Ldloc, k);
            il.Emit(OpCodes.Rem);
            il.Emit(OpCodes.Brtrue, next);
            body();
            il.Append(next);
            il.Emit(OpCodes.Ldc_I4_1);
            il.Emit(OpCodes.Sub);
            il.Emit(OpCodes.Stloc, k);
            il.Append(cond);
            il.Emit(OpCodes.Ldc_I4_2);
            il.Emit(OpCodes.Bge, top);
        }

        ForEachExactFraction(() =>
        {
            il.Emit(OpCodes.Ldloc, count);
            il.Emit(OpCodes.Ldc_I4_1);
            il.Emit(OpCodes.Add);
            il.Emit(OpCodes.Stloc, count);
        });
        il.Emit(OpCodes.Ldloc, count);
        il.Emit(OpCodes.Ldc_I4_1);
        il.Emit(OpCodes.Add);
        il.Emit(OpCodes.Newarr, resolution);
        il.Emit(OpCodes.Stsfld, cache);
        ForEachExactFraction(() =>
        {
            void Set(MethodReference setter, Action value)
            {
                il.Emit(OpCodes.Ldsfld, cache);
                il.Emit(OpCodes.Ldloc, i);
                il.Emit(OpCodes.Ldelema, resolution);
                value();
                il.Emit(OpCodes.Call, setter);
            }
            Set(setWidth, () => { il.Emit(OpCodes.Ldloc, w); il.Emit(OpCodes.Ldloc, k); il.Emit(OpCodes.Div); });
            Set(setHeight, () => { il.Emit(OpCodes.Ldloc, h); il.Emit(OpCodes.Ldloc, k); il.Emit(OpCodes.Div); });
            Set(setRefresh, () => { il.Emit(OpCodes.Ldloca, screen); il.Emit(OpCodes.Call, getRefresh); });
            il.Emit(OpCodes.Ldloc, i);
            il.Emit(OpCodes.Ldc_I4_1);
            il.Emit(OpCodes.Add);
            il.Emit(OpCodes.Stloc, i);
        });
        il.Emit(OpCodes.Ldsfld, cache);
        il.Emit(OpCodes.Ldloc, i);
        il.Emit(OpCodes.Ldloc, screen);
        il.Emit(OpCodes.Stelem_Any, resolution);
        il.Append(built);
        il.Emit(OpCodes.Ret);
        return method;
    }
}
