using Mono.Cecil;
using Mono.Cecil.Cil;
using Mono.Cecil.Rocks;
using static BundleSurgery.Il;

namespace BundleSurgery.Games.CultOfTheLamb;

// Cult of the Lamb's IL patches: `bundle-surgery patch-game cultofthelamb
// <assembly-dir>`, run on the staged assemblies before IL2CPP converts them.
//
// Compiled into bundle-surgery (see its csproj) but kept here, with the game.
// The calls they insert go to the game's runtime assembly, CotlAndroid.Runtime,
// compiled from games/cultofthelamb/patches and staged beside the game's own.
// Bump the converter's patch version whenever these change, so built devices
// convert again.
internal sealed class CultOfTheLambPatches : IGamePatches
{
    const string Runtime = "CotlAndroid.Runtime";
    const int RewiredAndroid = 7, RewiredIl2Cpp = 2;
    const int RewiredWindows = 1, RewiredMac = 4, RewiredMono = 0;

    public string GameId => "cultofthelamb";

    GamePatchContext context = null!;

    public void Apply(GamePatchContext context)
    {
        this.context = context;
        context.Patch("Assembly-CSharp.dll", module =>
        {
            if (RewiredPlatform(module)) context.Report("Rewired runs as Android");
            if (Resolutions(module)) context.Report("resolutions from the window");
            if (SettingsCancel(module)) context.Report("settings close even if saving fails");
            if (Videos(module)) context.Report("videos from the depot");
            if (SkipIntro(module)) context.Report("intro can be skipped");
        });
        context.Patch("FMODUnity.dll", module =>
        {
            if (BankFolder(module)) context.Report("FMOD banks from the depot");
        });
        context.Patch("DOGames.Threading.dll", module =>
        {
            if (DispatchThreadIdle(module)) context.Report("Spine dispatch thread sleeps when idle");
        });
        context.Patch("LeTai.TranslucentImage.dll", module =>
        {
            if (TranslucentBlurOnDemand(module)) context.Report("UI blur only while a translucent panel is shown");
        });
        context.Patch("UnityFx.Outline.dll", module =>
        {
            if (OutlineWithoutDepth(module)) context.Report("outlines without the depth texture in performance mode");
        });
    }

    MethodReference? RuntimeMethod(ModuleDefinition module, string type, string name) =>
        context.AssemblyMethod(module, Runtime, type, name);

    // Rewired picks its input backend from the platform it was built for;
    // told Android/IL2CPP, it reads Unity's Android joystick input.
    static bool RewiredPlatform(ModuleDefinition module)
    {
        var method = Method(module, "Rewired.InputManager", "DetectPlatform");
        if (method == null)
        {
            Console.Error.WriteLine("  ✗ Rewired.InputManager.DetectPlatform not found");
            return false;
        }
        bool changed = false;
        foreach (var store in method.Body.Instructions.Where(i => i.OpCode == OpCodes.Stfld && i.Operand is FieldReference).ToList())
        {
            var field = ((FieldReference)store.Operand).Name;
            var value = store.Previous;
            if (field == "platform" && Constant(value) is RewiredWindows or RewiredMac)
                changed |= SetConstant(method, value, RewiredAndroid);
            else if (field == "scriptingBackend" && Constant(value) == RewiredMono)
                changed |= SetConstant(method, value, RewiredIl2Cpp);
        }
        return changed;
    }

    bool Resolutions(ModuleDefinition module)
    {
        var method = Method(module, "ScreenUtilities", "GetAvailableResolutions");
        if (method == null)
        {
            Console.Error.WriteLine("  ✗ ScreenUtilities.GetAvailableResolutions not found");
            return false;
        }
        var get = RuntimeMethod(module, "CotlAndroid.Resolutions", "Get");
        if (get == null) return false;

        bool changed = false;
        foreach (var call in method.Body.Instructions.Where(i => i.OpCode == OpCodes.Call && i.Operand is MethodReference m &&
                     m.Name == "get_resolutions" && m.DeclaringType.FullName == "UnityEngine.Screen"))
        {
            call.Operand = get;
            changed = true;
        }
        return changed;
    }

    bool SettingsCancel(ModuleDefinition module)
    {
        var method = Method(module, "Lamb.UI.SettingsMenu.UISettingsMenuController", "OnCancelButtonInput");
        if (method == null)
        {
            Console.Error.WriteLine("  ✗ UISettingsMenuController.OnCancelButtonInput not found");
            return false;
        }
        var body = method.Body;
        var save = body.Instructions.FirstOrDefault(i => (i.OpCode == OpCodes.Call || i.OpCode == OpCodes.Callvirt) &&
                                                         i.Operand is MethodReference m && m.Name == "SaveAndApply");
        if (save == null || save.Previous?.OpCode != OpCodes.Ldarg_0 || save.Next == null || body.ExceptionHandlers.Count > 0)
        {
            Console.Error.WriteLine("  ✗ UISettingsMenuController.OnCancelButtonInput has an unexpected shape");
            return false;
        }
        var report = RuntimeMethod(module, "CotlAndroid.Guard", "Report");
        if (report == null) return false;

        body.SimplifyMacros();
        var il = body.GetILProcessor();
        var after = save.Next;
        var leave = il.Create(OpCodes.Leave, after);
        var handler = il.Create(OpCodes.Call, report);
        var leaveHandler = il.Create(OpCodes.Leave, after);
        il.InsertAfter(save, leave);
        il.InsertAfter(leave, handler);
        il.InsertAfter(handler, leaveHandler);
        body.ExceptionHandlers.Add(new ExceptionHandler(ExceptionHandlerType.Catch)
        {
            TryStart = save.Previous,
            TryEnd = handler,
            HandlerStart = handler,
            HandlerEnd = after,
            CatchType = new TypeReference("System", "Exception", module, module.TypeSystem.CoreLibrary),
        });
        body.OptimizeMacros();
        return true;
    }

    bool BankFolder(ModuleDefinition module)
    {
        var method = Method(module, "FMODUnity.PlatformAndroid", "StaticGetBankFolder");
        if (method == null)
        {
            Console.Error.WriteLine("  ✗ FMODUnity.PlatformAndroid.StaticGetBankFolder not found");
            return false;
        }
        var folder = RuntimeMethod(module, "CotlAndroid.StreamingAssets", "Folder");
        if (folder == null) return false;

        var body = method.Body;
        body.Instructions.Clear();
        body.ExceptionHandlers.Clear();
        body.Variables.Clear();
        var il = body.GetILProcessor();
        il.Append(il.Create(OpCodes.Call, folder));
        il.Append(il.Create(OpCodes.Ret));
        return true;
    }

    bool Videos(ModuleDefinition module)
    {
        var reads = module.GetType("MMTools.MMVideoPlayer")?.Methods.Where(method => method.HasBody)
            .SelectMany(method => method.Body.Instructions)
            .Where(i => i.OpCode == OpCodes.Call && i.Operand is MethodReference m &&
                        m.Name == "get_streamingAssetsPath" && m.DeclaringType.FullName == "UnityEngine.Application")
            .ToList();
        if (reads == null || reads.Count == 0)
        {
            Console.Error.WriteLine("  ✗ MMTools.MMVideoPlayer does not read Application.streamingAssetsPath");
            return false;
        }
        var folder = RuntimeMethod(module, "CotlAndroid.StreamingAssets", "Folder");
        if (folder == null) return false;

        foreach (var read in reads) read.Operand = folder;
        return true;
    }

    bool SkipIntro(ModuleDefinition module)
    {
        var splash = module.GetType("LoadMainMenu")?.NestedTypes.FirstOrDefault(t => t.Name.Contains("RunSplashScreens"))
            ?.Methods.FirstOrDefault(m => m.Name == "MoveNext" && m.HasBody);
        if (splash == null)
        {
            Console.Error.WriteLine("  ✗ LoadMainMenu.RunSplashScreens not found");
            return false;
        }
        var body = splash.Body;
        var fonts = body.Instructions.Where(i => i.OpCode == OpCodes.Call && i.Operand is MethodReference m &&
            m.Name == "SetupFonts" && m.DeclaringType.FullName == "I2.Loc.LocalizationManager").ToList();
        var transitions = body.Instructions.Where(i => i.OpCode == OpCodes.Call && i.Operand is MethodReference m &&
            m.Name == "Play" && m.DeclaringType.FullName == "MMTools.MMTransition").ToList();
        var menu = transitions.Count == 1 ? ConstantArguments(transitions[0]) : null;
        if (fonts.Count != 1 || menu == null || body.ExceptionHandlers.Count > 0)
        {
            Console.Error.WriteLine("  ✗ LoadMainMenu.RunSplashScreens has an unexpected shape");
            return false;
        }
        var skip = RuntimeMethod(module, "CotlAndroid.Intro", "Skip");
        if (skip == null) return false;

        body.SimplifyMacros();
        var il = body.GetILProcessor();
        var check = il.Create(OpCodes.Call, skip);
        il.InsertAfter(fonts[0], check);
        il.InsertAfter(check, il.Create(OpCodes.Brtrue, menu));
        body.OptimizeMacros();
        return true;
    }

    bool DispatchThreadIdle(ModuleDefinition module)
    {
        var worker = Method(module, "DispatchThread", "ThreadFunction");
        var dispatch = Method(module, "DispatchThread", "Dispatch");
        if (worker == null || dispatch == null)
        {
            Console.Error.WriteLine("  ✗ DispatchThread.ThreadFunction or Dispatch not found");
            return false;
        }
        var yields = worker.Body.Instructions.Where(i => i.OpCode == OpCodes.Call && i.Operand is MethodReference m &&
            m.Name == "Yield" && m.DeclaringType.FullName == "System.Threading.Thread").ToList();
        var enqueues = dispatch.Body.Instructions.Where(i => i.OpCode == OpCodes.Callvirt && i.Operand is MethodReference m &&
            m.Name == "Enqueue" && m.DeclaringType.Name == "ConcurrentQueue`1").ToList();
        var returns = dispatch.Body.Instructions.Where(i => i.OpCode == OpCodes.Ret).ToList();
        if (yields.Count != 1 || yields[0].Next?.OpCode != OpCodes.Pop ||
            enqueues.Count != 1 || returns.Count != 1 || enqueues[0].Next != returns[0])
        {
            Console.Error.WriteLine("  ✗ DispatchThread has an unexpected shape");
            return false;
        }
        var wait = RuntimeMethod(module, "CotlAndroid.DispatchIdle", "Wait");
        var wake = RuntimeMethod(module, "CotlAndroid.DispatchIdle", "Wake");
        if (wait == null || wake == null) return false;

        yields[0].Operand = wait;
        dispatch.Body.GetILProcessor().InsertBefore(returns[0], Instruction.Create(OpCodes.Call, wake));
        return true;
    }

    bool TranslucentBlurOnDemand(ModuleDefinition module)
    {
        const string imageType = "LeTai.Asset.TranslucentImage.TranslucentImage";
        var image = Method(module, imageType, "LateUpdate");
        var render = Method(module, "LeTai.Asset.TranslucentImage.TranslucentImageSource", "OnRenderImage");
        var getSource = module.GetType(imageType)?.Methods.FirstOrDefault(m => m.Name == "get_source" && m.IsStatic);
        if (image == null || render == null || getSource == null || render.Parameters.Count != 2 ||
            image.Body.ExceptionHandlers.Count > 0 || render.Body.ExceptionHandlers.Count > 0)
        {
            Console.Error.WriteLine("  ✗ TranslucentImage has an unexpected shape");
            return false;
        }
        var used = RuntimeMethod(module, "CotlAndroid.TranslucentBlur", "Used");
        var skip = RuntimeMethod(module, "CotlAndroid.TranslucentBlur", "Skip");
        var getColor = InheritedGetter(module.GetType(imageType), "get_color");
        if (used == null || skip == null) return false;
        if (getColor == null)
        {
            Console.Error.WriteLine("  ✗ TranslucentImage has no color getter");
            return false;
        }

        var il = image.Body.GetILProcessor();
        var first = image.Body.Instructions[0];
        il.InsertBefore(first, il.Create(OpCodes.Call, getSource));
        il.InsertBefore(first, il.Create(OpCodes.Ldarg_0));
        il.InsertBefore(first, il.Create(OpCodes.Ldarg_0));
        il.InsertBefore(first, il.Create(OpCodes.Callvirt, module.ImportReference(getColor)));
        il.InsertBefore(first, il.Create(OpCodes.Call, used));

        var body = render.Body;
        body.SimplifyMacros();
        var rl = body.GetILProcessor();
        var start = body.Instructions[0];
        rl.InsertBefore(start, rl.Create(OpCodes.Ldarg_0));
        rl.InsertBefore(start, rl.Create(OpCodes.Ldarg_1));
        rl.InsertBefore(start, rl.Create(OpCodes.Ldarg_2));
        rl.InsertBefore(start, rl.Create(OpCodes.Call, skip));
        rl.InsertBefore(start, rl.Create(OpCodes.Brfalse, start));
        rl.InsertBefore(start, rl.Create(OpCodes.Ret));
        body.OptimizeMacros();
        return true;
    }

    bool OutlineWithoutDepth(ModuleDefinition module)
    {
        var clear = Method(module, "UnityFx.Outline.OutlineRenderer", "RenderObjectClear");
        if (clear == null || clear.Parameters.Count != 1 || clear.Parameters[0].ParameterType.Name != "OutlineRenderFlags")
        {
            Console.Error.WriteLine("  ✗ UnityFx.Outline.OutlineRenderer.RenderObjectClear has an unexpected shape");
            return false;
        }
        var flags = RuntimeMethod(module, "CotlAndroid.PerformanceMode", "OutlineFlags");
        if (flags == null) return false;

        var il = clear.Body.GetILProcessor();
        clear.Body.SimplifyMacros();
        var first = clear.Body.Instructions[0];
        il.InsertBefore(first, il.Create(OpCodes.Ldarg, clear.Parameters[0]));
        il.InsertBefore(first, il.Create(OpCodes.Call, flags));
        il.InsertBefore(first, il.Create(OpCodes.Starg, clear.Parameters[0]));
        clear.Body.OptimizeMacros();
        return true;
    }
}
