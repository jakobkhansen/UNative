using Mono.Cecil;
using Mono.Cecil.Cil;
using Mono.Cecil.Rocks;
using static BundleSurgery.Il;

namespace BundleSurgery.Games.EnterTheGungeon;

// Enter the Gungeon's IL patches: `bundle-surgery patch-game enterthegungeon
// <assembly-dir>`, run on the staged assemblies before IL2CPP converts them.
//
// Compiled into bundle-surgery (see its csproj) but kept here, with the game.
// This port has no C# patches assembly -- it is .NET 3.5 code built by Unity
// 2017.4, and everything it needs is small enough to write as IL -- so the one
// helper the patches call (UnityNative.Etg.Paths) is added to Assembly-CSharp
// itself.
internal sealed class EnterTheGungeonPatches : IGamePatches
{
    // Set by the shell (GameActivity) to the game's external directory, where
    // the depot is: the launcher downloads or copies the game's data folder
    // to <external>/depot/EtG_Data.
    const string ExternalVariable = "UNITYNATIVE_GAME_EXTERNAL";
    const string DepotStreamingAssets = "/depot/EtG_Data/StreamingAssets";

    public string GameId => "enterthegungeon";

    public void Apply(GamePatchContext context)
    {
        context.Patch("Assembly-CSharp.dll", module =>
        {
            if (StreamingAssets(module) is int n and > 0) context.Report($"StreamingAssets read from the depot ({n} sites)");
            if (InputPlatform(module)) context.Report("InControl sees Android");
            if (NoWindowsApi(module) is int w and > 0) context.Report($"{w} user32 import(s) answer as no-ops");
            if (NoMediaPlayer(module)) context.Report("no wmplayer.exe movie");
            if (StringBuilderLength(module) is int s and > 0) context.Report($"StringBuilder.Length fixed ({s} site(s))");
            if (RgbaTextures(module) is int r and > 0) context.Report($"{r} runtime texture(s) made RGBA32");
            if (PadMenuButtons(module) is int b and > 0) context.Report($"{b} Android pad Menu/View mapping(s) now Start/Back");
            if (PadTriggers(module) is int tr and > 0) context.Report($"{tr} Android pad trigger mapping(s) read L2/R2 as buttons");
            if (Resolutions(module) is int z and > 0) context.Report($"Screen.resolutions never empty ({z} site(s))");
        });
    }

    // Screen.resolutions is empty on the Android player, and the game indexes
    // into it without looking: the options menu's resolution list
    // (BraveOptionsMenuItem.GetAvailableResolutions -> UpdateInfoControl),
    // GameOptions.GetRecommendedResolution and GameManager. The first of those
    // runs from Pixelator.Start (CheckSize -> GameUIRoot.UpdateScale ->
    // dfGUIManager.onResolutionChanged), and its exception ends Start before
    // it starts BackgroundCoroutineProcessor -- the coroutine that clears the
    // fog of war as rooms are seen -- so every level stayed black under the
    // HUD. When the player's list is empty, every read gets the 16:9 integer
    // multiples of the game's 480x270 canvas that fit the screen, smallest
    // first, then the screen's own size if that is not one of them (the game
    // takes the last entry as the native one). Those are what the options
    // menu offers; choosing one calls Screen.SetResolution, which on Android
    // renders at that size and scales it to the screen.
    static int Resolutions(ModuleDefinition module)
    {
        var reads = module.GetTypes().SelectMany(t => t.Methods).Where(m => m.HasBody)
            .SelectMany(m => m.Body.Instructions)
            .Where(i => i.OpCode == OpCodes.Call && i.Operand is MethodReference m &&
                        m.Name == "get_resolutions" && m.DeclaringType.FullName == "UnityEngine.Screen")
            .ToList();
        if (reads.Count == 0)
        {
            Console.Error.WriteLine("  ✗ nothing reads Screen.resolutions");
            return 0;
        }
        var helper = ResolutionsHelper(module, (MethodReference)reads[0].Operand);
        foreach (var read in reads) read.Operand = helper;
        RestoreResolutionOnAndroid(module);
        return reads.Count;
    }

    // GameManager.Awake applies the resolution saved in the options only on
    // Windows, Linux and Metro, so a size chosen on Android lasted until the
    // game was closed. Before Awake logs "Post GameManager.Awake.Resolution",
    // this adds: if (Application.platform == RuntimePlatform.Android)
    // LoadResolutionFromOptions(); -- with every branch that went to that log
    // line going through it.
    static void RestoreResolutionOnAndroid(ModuleDefinition module)
    {
        const int Android = 11;
        var awake = Method(module, "GameManager", "Awake");
        var load = Method(module, "GameManager", "LoadResolutionFromOptions");
        var marker = awake?.Body.Instructions.FirstOrDefault(i => i.OpCode == OpCodes.Ldstr && (string)i.Operand == "Post GameManager.Awake.Resolution");
        var platform = awake?.Body.Instructions.Select(i => i.Operand as MethodReference)
            .FirstOrDefault(m => m != null && m.Name == "get_platform" && m.DeclaringType.FullName == "UnityEngine.Application");
        if (awake == null || load == null || marker == null || platform == null)
        {
            Console.Error.WriteLine("  ✗ GameManager.Awake has an unexpected shape; the resolution is not restored on Android");
            return;
        }
        var il = awake.Body.GetILProcessor();
        var first = il.Create(OpCodes.Call, platform);
        foreach (var i in awake.Body.Instructions.Where(i => i.Operand == marker)) i.Operand = first;
        foreach (var h in awake.Body.ExceptionHandlers)
        {
            if (h.TryEnd == marker) h.TryEnd = first;
            if (h.HandlerEnd == marker) h.HandlerEnd = first;
        }
        il.InsertBefore(marker, first);
        il.InsertBefore(marker, il.Create(OpCodes.Ldc_I4, Android));
        il.InsertBefore(marker, il.Create(OpCodes.Bne_Un, marker));
        il.InsertBefore(marker, il.Create(OpCodes.Call, load));
    }

    // static class UnityNative.Etg.Screens
    // {
    //     static Resolution[] android;
    //     public static Resolution[] Resolutions()
    //     {
    //         Resolution[] all = Screen.resolutions;
    //         if (all != null && all.Length > 0) return all;
    //         if (android == null)
    //         {
    //             Resolution screen = Screen.currentResolution;   // first read: before any SetResolution
    //             int n = Math.Max(1, Math.Min(screen.width / 480, screen.height / 270));
    //             bool exact = screen.width == 480 * n && screen.height == 270 * n;
    //             android = new Resolution[exact ? n : n + 1];
    //             for (int i = 0; i < n; i++)
    //             {
    //                 android[i].width = 480 * (i + 1);
    //                 android[i].height = 270 * (i + 1);
    //                 android[i].refreshRate = screen.refreshRate;
    //             }
    //             if (!exact) android[n] = screen;
    //         }
    //         return android;
    //     }
    // }
    static MethodDefinition ResolutionsHelper(ModuleDefinition module, MethodReference unityResolutions)
    {
        var existing = module.GetType("UnityNative.Etg", "Screens");
        if (existing != null) return existing.Methods.First(m => m.Name == "Resolutions");

        var ts = module.TypeSystem;
        var type = new TypeDefinition("UnityNative.Etg", "Screens",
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
        var n = new VariableDefinition(ts.Int32);
        var i = new VariableDefinition(ts.Int32);
        var exact = new VariableDefinition(ts.Boolean);
        foreach (var v in new[] { all, screen, n, i, exact }) method.Body.Variables.Add(v);
        method.Body.InitLocals = true;
        var il = method.Body.GetILProcessor();

        var fallback = il.Create(OpCodes.Ldsfld, cache);
        var built = il.Create(OpCodes.Ldsfld, cache);
        // all = Screen.resolutions; if (all != null && all.Length > 0) return all;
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
        // if (android == null) { ... }
        il.Append(fallback);
        il.Emit(OpCodes.Brtrue, built);
        il.Emit(OpCodes.Call, current);
        il.Emit(OpCodes.Stloc, screen);
        // n = max(1, min(screen.width / 480, screen.height / 270))
        il.Emit(OpCodes.Ldloca, screen);
        il.Emit(OpCodes.Call, getWidth);
        il.Emit(OpCodes.Ldc_I4, 480);
        il.Emit(OpCodes.Div);
        il.Emit(OpCodes.Stloc, n);
        il.Emit(OpCodes.Ldloca, screen);
        il.Emit(OpCodes.Call, getHeight);
        il.Emit(OpCodes.Ldc_I4, 270);
        il.Emit(OpCodes.Div);
        il.Emit(OpCodes.Stloc, i);
        var keepN = il.Create(OpCodes.Ldloc, n);
        il.Emit(OpCodes.Ldloc, i);
        il.Emit(OpCodes.Ldloc, n);
        il.Emit(OpCodes.Bge, keepN);
        il.Emit(OpCodes.Ldloc, i);
        il.Emit(OpCodes.Stloc, n);
        il.Append(keepN);
        var atLeastOne = il.Create(OpCodes.Ldloca, screen);
        il.Emit(OpCodes.Ldc_I4_1);
        il.Emit(OpCodes.Bge, atLeastOne);
        il.Emit(OpCodes.Ldc_I4_1);
        il.Emit(OpCodes.Stloc, n);
        // exact = screen.width == 480 * n && screen.height == 270 * n
        il.Append(atLeastOne);
        il.Emit(OpCodes.Call, getWidth);
        il.Emit(OpCodes.Ldc_I4, 480);
        il.Emit(OpCodes.Ldloc, n);
        il.Emit(OpCodes.Mul);
        il.Emit(OpCodes.Ceq);
        il.Emit(OpCodes.Ldloca, screen);
        il.Emit(OpCodes.Call, getHeight);
        il.Emit(OpCodes.Ldc_I4, 270);
        il.Emit(OpCodes.Ldloc, n);
        il.Emit(OpCodes.Mul);
        il.Emit(OpCodes.Ceq);
        il.Emit(OpCodes.And);
        il.Emit(OpCodes.Stloc, exact);
        // android = new Resolution[exact ? n : n + 1]
        il.Emit(OpCodes.Ldloc, n);
        il.Emit(OpCodes.Ldc_I4_1);
        il.Emit(OpCodes.Add);
        il.Emit(OpCodes.Ldloc, exact);
        il.Emit(OpCodes.Sub);
        il.Emit(OpCodes.Newarr, resolution);
        il.Emit(OpCodes.Stsfld, cache);
        // for (i = 0; i < n; i++) { android[i].width = 480*(i+1); .height = 270*(i+1); .refreshRate = screen.refreshRate; }
        il.Emit(OpCodes.Ldc_I4_0);
        il.Emit(OpCodes.Stloc, i);
        var loopCond = il.Create(OpCodes.Ldloc, i);
        il.Emit(OpCodes.Br, loopCond);
        var loopBody = il.Create(OpCodes.Ldsfld, cache);
        il.Append(loopBody);
        il.Emit(OpCodes.Ldloc, i);
        il.Emit(OpCodes.Ldelema, resolution);
        il.Emit(OpCodes.Ldc_I4, 480);
        il.Emit(OpCodes.Ldloc, i);
        il.Emit(OpCodes.Ldc_I4_1);
        il.Emit(OpCodes.Add);
        il.Emit(OpCodes.Mul);
        il.Emit(OpCodes.Call, setWidth);
        il.Emit(OpCodes.Ldsfld, cache);
        il.Emit(OpCodes.Ldloc, i);
        il.Emit(OpCodes.Ldelema, resolution);
        il.Emit(OpCodes.Ldc_I4, 270);
        il.Emit(OpCodes.Ldloc, i);
        il.Emit(OpCodes.Ldc_I4_1);
        il.Emit(OpCodes.Add);
        il.Emit(OpCodes.Mul);
        il.Emit(OpCodes.Call, setHeight);
        il.Emit(OpCodes.Ldsfld, cache);
        il.Emit(OpCodes.Ldloc, i);
        il.Emit(OpCodes.Ldelema, resolution);
        il.Emit(OpCodes.Ldloca, screen);
        il.Emit(OpCodes.Call, getRefresh);
        il.Emit(OpCodes.Call, setRefresh);
        il.Emit(OpCodes.Ldloc, i);
        il.Emit(OpCodes.Ldc_I4_1);
        il.Emit(OpCodes.Add);
        il.Emit(OpCodes.Stloc, i);
        il.Append(loopCond);
        il.Emit(OpCodes.Ldloc, n);
        il.Emit(OpCodes.Blt, loopBody);
        // if (!exact) android[n] = screen;
        il.Emit(OpCodes.Ldloc, exact);
        il.Emit(OpCodes.Brtrue, built);
        il.Emit(OpCodes.Ldsfld, cache);
        il.Emit(OpCodes.Ldloc, n);
        il.Emit(OpCodes.Ldloc, screen);
        il.Emit(OpCodes.Stelem_Any, resolution);
        il.Append(built);
        il.Emit(OpCodes.Ret);
        return method;
    }

    // The game builds every path into StreamingAssets from
    // Application.streamingAssetsPath: its asset bundles
    // (ResourceManager.LoadAssetBundle), version.txt, and Wwise's sound banks
    // (AkBasePathGetter, which also File.Exists() its Init.bnk). On Android
    // that is a jar: URL into the package, which System.IO cannot open and
    // the Wwise stand-in cannot read. The files stay in the depot, so every
    // read is pointed there, falling back to Unity's answer when the shell
    // has not said where the depot is.
    static int StreamingAssets(ModuleDefinition module)
    {
        var reads = module.GetTypes().SelectMany(t => t.Methods).Where(m => m.HasBody)
            .SelectMany(m => m.Body.Instructions)
            .Where(i => i.OpCode == OpCodes.Call && i.Operand is MethodReference m &&
                        m.Name == "get_streamingAssetsPath" && m.DeclaringType.FullName == "UnityEngine.Application")
            .ToList();
        if (reads.Count == 0)
        {
            Console.Error.WriteLine("  ✗ nothing reads Application.streamingAssetsPath");
            return 0;
        }
        var original = (MethodReference)reads[0].Operand;
        var helper = PathsHelper(module, original);
        foreach (var read in reads) read.Operand = helper;
        return reads.Count;
    }

    // static class UnityNative.Etg.Paths
    // {
    //     static string streamingAssets;
    //     public static string StreamingAssets()
    //     {
    //         if (streamingAssets == null)
    //         {
    //             string external = Environment.GetEnvironmentVariable(EXTERNAL);
    //             if (!string.IsNullOrEmpty(external) && Directory.Exists(external + DEPOT_STREAMING_ASSETS))
    //                 streamingAssets = external + DEPOT_STREAMING_ASSETS;
    //             else
    //                 streamingAssets = Application.streamingAssetsPath;
    //         }
    //         return streamingAssets;
    //     }
    // }
    static MethodDefinition PathsHelper(ModuleDefinition module, MethodReference unityPath)
    {
        var existing = module.GetType("UnityNative.Etg", "Paths");
        if (existing != null) return existing.Methods.First(m => m.Name == "StreamingAssets");

        var ts = module.TypeSystem;
        var type = new TypeDefinition("UnityNative.Etg", "Paths",
            TypeAttributes.Public | TypeAttributes.Abstract | TypeAttributes.Sealed | TypeAttributes.BeforeFieldInit, ts.Object);
        module.Types.Add(type);
        var field = new FieldDefinition("streamingAssets", FieldAttributes.Private | FieldAttributes.Static, ts.String);
        type.Fields.Add(field);

        var corlib = (AssemblyNameReference)ts.CoreLibrary;
        var environment = new TypeReference("System", "Environment", module, corlib);
        var getVariable = new MethodReference("GetEnvironmentVariable", ts.String, environment);
        getVariable.Parameters.Add(new ParameterDefinition(ts.String));
        var isNullOrEmpty = new MethodReference("IsNullOrEmpty", ts.Boolean, ts.String);
        isNullOrEmpty.Parameters.Add(new ParameterDefinition(ts.String));
        var concat = new MethodReference("Concat", ts.String, ts.String);
        concat.Parameters.Add(new ParameterDefinition(ts.String));
        concat.Parameters.Add(new ParameterDefinition(ts.String));
        var directory = new TypeReference("System.IO", "Directory", module, corlib);
        var exists = new MethodReference("Exists", ts.Boolean, directory);
        exists.Parameters.Add(new ParameterDefinition(ts.String));

        var method = new MethodDefinition("StreamingAssets",
            MethodAttributes.Public | MethodAttributes.Static | MethodAttributes.HideBySig, ts.String);
        type.Methods.Add(method);
        var candidate = new VariableDefinition(ts.String);
        method.Body.Variables.Add(candidate);
        method.Body.InitLocals = true;
        var il = method.Body.GetILProcessor();
        var done = il.Create(OpCodes.Ldsfld, field);
        var fallback = il.Create(OpCodes.Call, unityPath);
        il.Emit(OpCodes.Ldsfld, field);
        il.Emit(OpCodes.Brtrue, done);
        il.Emit(OpCodes.Ldstr, ExternalVariable);
        il.Emit(OpCodes.Call, module.ImportReference(getVariable));
        il.Emit(OpCodes.Stloc, candidate);
        il.Emit(OpCodes.Ldloc, candidate);
        il.Emit(OpCodes.Call, module.ImportReference(isNullOrEmpty));
        il.Emit(OpCodes.Brtrue, fallback);
        il.Emit(OpCodes.Ldloc, candidate);
        il.Emit(OpCodes.Ldstr, DepotStreamingAssets);
        il.Emit(OpCodes.Call, module.ImportReference(concat));
        il.Emit(OpCodes.Stloc, candidate);
        il.Emit(OpCodes.Ldloc, candidate);
        il.Emit(OpCodes.Call, module.ImportReference(exists));
        il.Emit(OpCodes.Brfalse, fallback);
        il.Emit(OpCodes.Ldloc, candidate);
        il.Emit(OpCodes.Stsfld, field);
        il.Emit(OpCodes.Br, done);
        il.Append(fallback);
        il.Emit(OpCodes.Stsfld, field);
        il.Append(done);
        il.Emit(OpCodes.Ret);
        return method;
    }

    // InControl reads InputManager.Platform from the Windows registry, and off
    // Windows that is a string like " 64BIT BUILD 0": no device profile then
    // matches, because the Android ones look for "ANDROID" in it. Its own
    // fallback, SystemInfo.operatingSystem ("Android OS 13 / API-33 ..."),
    // is what it should have used.
    static bool InputPlatform(ModuleDefinition module)
    {
        var method = Method(module, "InControl.Utility", "GetWindowsVersion");
        var os = method?.Body.Instructions.FirstOrDefault(i => i.OpCode == OpCodes.Call && i.Operand is MethodReference m &&
            m.Name == "get_operatingSystem" && m.DeclaringType.FullName == "UnityEngine.SystemInfo")?.Operand as MethodReference;
        if (method == null || os == null)
        {
            Console.Error.WriteLine("  ✗ InControl.Utility.GetWindowsVersion has an unexpected shape");
            return false;
        }
        Replace(method, il =>
        {
            il.Emit(OpCodes.Call, os);
            il.Emit(OpCodes.Ret);
        });
        return true;
    }

    // user32.dll: GameCursorController clips the cursor to the window (from
    // Start, OnDestroy and ToggleClip), and the options menu moves and resizes
    // the window through WindowsResolutionManager. Neither has a meaning on
    // Android, and each call would throw DllNotFoundException out of the
    // method that makes it -- Start among them. So every user32 import becomes
    // an ordinary method that does nothing: out parameters zeroed, the result
    // the type's default (false, 0, IntPtr.Zero).
    static int NoWindowsApi(ModuleDefinition module)
    {
        int n = 0;
        foreach (var method in module.GetTypes().SelectMany(t => t.Methods).ToList())
        {
            if (!method.IsPInvokeImpl || method.PInvokeInfo == null) continue;
            var library = method.PInvokeInfo.Module.Name;
            if (!library.Equals("user32.dll", StringComparison.OrdinalIgnoreCase) &&
                !library.Equals("user32", StringComparison.OrdinalIgnoreCase)) continue;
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

    // A kiosk leftover: a menu button that starts wmplayer.exe on a video the
    // depot does not have.
    static bool NoMediaPlayer(ModuleDefinition module)
    {
        var method = Method(module, "MainMenuController", "PlayWindowsMediaPlayerMovie");
        if (method == null || method.ReturnType.MetadataType != MetadataType.Void)
        {
            Console.Error.WriteLine("  ✗ MainMenuController.PlayWindowsMediaPlayerMovie has an unexpected shape");
            return false;
        }
        Replace(method, il => il.Emit(OpCodes.Ret));
        return true;
    }

    // The obfuscator's string decryption (<PrivateImplementationDetails>
    // ...Decrypt.DecryptLiteral, which the save code's key goes through) calls
    // String::get_Length on a StringBuilder. Mono 2.x happens to read the
    // right field; IL2CPP's C++ does not compile. Retargeted to
    // StringBuilder::get_Length wherever the receiver is a StringBuilder local.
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

    // The fog of war (OcclusionLayer) is a Texture2D the game fills with
    // SetPixels every frame, made as ARGB32. The 2017.4 player's Vulkan
    // upload of ARGB32 pixels gets the channels in the wrong places, so the
    // fog's alpha -- how visible each cell is -- is wrong everywhere and every
    // level draws black. The same pixels as RGBA32 upload as they are; the
    // game only ever writes them through SetPixels, which is format-agnostic.
    // Every `new Texture2D(w, h, TextureFormat.ARGB32, mipmap)` gets RGBA32.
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
        if (n == 0) Console.Error.WriteLine("  ✗ no ARGB32 Texture2D is created (OcclusionLayer changed?)");
        return n;
    }

    // InControl's Android profile for an Xbox pad ("Xbox Wireless Controller",
    // which is also what the AYN Thor's built-in pad reports) gives its two
    // middle buttons as Menu and View, the Xbox One names. The game binds
    // pause to Start and the inventory to Back -- what XInput calls them on
    // Windows -- and never Menu or View, so those buttons did nothing. The
    // Android profiles' Menu and View targets become Start and Back.
    static int PadMenuButtons(ModuleDefinition module)
    {
        const int Back = 100, Start = 101, Menu = 106, View = 109;
        int n = 0;
        foreach (var type in module.GetTypes().Where(t => t.Namespace == "InControl" && t.Name.Contains("Android") && t.Name.EndsWith("Profile")))
        {
            foreach (var ctor in type.Methods.Where(m => m.IsConstructor && m.HasBody))
            {
                foreach (var load in ctor.Body.Instructions)
                {
                    var store = load.Next;
                    bool target = store != null &&
                        ((store.OpCode == OpCodes.Stfld && store.Operand is FieldReference f && f.Name == "Target") ||
                         (store.OpCode == OpCodes.Call && store.Operand is MethodReference s && s.Name == "set_Target"));
                    if (!target) continue;
                    int? value = Constant(load);
                    if (value != Menu && value != View) continue;
                    load.OpCode = OpCodes.Ldc_I4;
                    load.Operand = value == Menu ? Start : Back;
                    n++;
                }
            }
        }
        if (n == 0) Console.Error.WriteLine("  ✗ no Android pad profile maps Menu or View");
        return n;
    }

    // The Android pad profiles read the triggers from joystick axes 11 and 12
    // (Analog11/Analog12), where an Xbox pad reported them on Android
    // versions of the game's time. Measured on the device (2017.4 player,
    // Android 13), no joystick axis moves when L2 or R2 is pressed; they
    // arrive as joystick buttons 6 and 7 (KEYCODE_BUTTON_L2/R2), which is
    // what every current Android gamepad sends. So the trigger mappings of the
    // Android profiles read those buttons: shoot-item (RightTrigger) and the
    // map (LeftTrigger) work, as on/off.
    static int PadTriggers(ModuleDefinition module)
    {
        const int LeftTrigger = 15, RightTrigger = 16;
        var profile = module.GetType("InControl", "UnityInputDeviceProfile");
        var button6 = profile?.Fields.FirstOrDefault(f => f.Name == "Button6" && f.IsStatic);
        var button7 = profile?.Fields.FirstOrDefault(f => f.Name == "Button7" && f.IsStatic);
        if (button6 == null || button7 == null)
        {
            Console.Error.WriteLine("  ✗ InControl.UnityInputDeviceProfile has no Button6/Button7");
            return 0;
        }
        int n = 0;
        foreach (var type in module.GetTypes().Where(t => t.Namespace == "InControl" && t.Name.Contains("Android") && t.Name.EndsWith("Profile")))
        {
            foreach (var ctor in type.Methods.Where(m => m.IsConstructor && m.HasBody))
            {
                int? target = null;
                foreach (var i in ctor.Body.Instructions)
                {
                    var next = i.Next;
                    bool setsTarget = next != null &&
                        ((next.OpCode == OpCodes.Stfld && next.Operand is FieldReference f && f.Name == "Target") ||
                         ((next.OpCode == OpCodes.Call || next.OpCode == OpCodes.Callvirt) && next.Operand is MethodReference s && s.Name == "set_Target"));
                    if (setsTarget) target = Constant(i);
                    if (i.OpCode != OpCodes.Ldsfld || i.Operand is not FieldReference source ||
                        source.DeclaringType.FullName != profile!.FullName || !source.Name.StartsWith("Analog")) continue;
                    if (target != LeftTrigger && target != RightTrigger) continue;
                    i.Operand = target == LeftTrigger ? button6 : button7;
                    n++;
                }
            }
        }
        if (n == 0) Console.Error.WriteLine("  ✗ no Android pad profile reads a trigger from an axis");
        return n;
    }

    static VariableDefinition? LocalLoaded(MethodDefinition method, Instruction? load)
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

    // The int an ldc.i4 family instruction pushes, or null for anything else.
    static int? Constant(Instruction i) => i.OpCode.Code switch
    {
        Code.Ldc_I4_M1 => -1, Code.Ldc_I4_0 => 0, Code.Ldc_I4_1 => 1, Code.Ldc_I4_2 => 2, Code.Ldc_I4_3 => 3,
        Code.Ldc_I4_4 => 4, Code.Ldc_I4_5 => 5, Code.Ldc_I4_6 => 6, Code.Ldc_I4_7 => 7, Code.Ldc_I4_8 => 8,
        Code.Ldc_I4_S => (sbyte)i.Operand,
        Code.Ldc_I4 => (int)i.Operand,
        _ => null,
    };

    static void Replace(MethodDefinition method, Action<ILProcessor> emit)
    {
        var body = method.Body;
        body.Instructions.Clear();
        body.ExceptionHandlers.Clear();
        body.Variables.Clear();
        emit(body.GetILProcessor());
    }
}
