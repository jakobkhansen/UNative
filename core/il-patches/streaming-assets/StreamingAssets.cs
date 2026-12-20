using Mono.Cecil;
using Mono.Cecil.Cil;
using Mono.Cecil.Rocks;
using static BundleSurgery.Il;

namespace BundleSurgery.IlPatches;

// streaming-assets: Application.streamingAssetsPath reads go to the game's
// own files.
//
// On Android streamingAssetsPath is a jar: URL into the package, which
// System.IO cannot open -- and a port's StreamingAssets are not in the
// package anyway: they stay in the game's data folder, where the launcher
// downloaded or found it. A game that builds paths from streamingAssetsPath
// and reads them with System.IO (asset bundles, version files, middleware
// such as an audio engine's banks) therefore finds nothing. Every read in
// the game's assemblies is pointed at <data folder>/StreamingAssets instead,
// which the shell exports as UNITYNATIVE_GAME_DATA (GameActivity, from the
// launcher's data-path.txt), falling back to Unity's answer when it has not.
// A game that loads StreamingAssets only through Unity's own APIs
// (Addressables, UnityWebRequest on the jar URL) does not need this.
internal sealed class StreamingAssetsModule : IIlPatchModule
{
    const string DataVariable = "UNITYNATIVE_GAME_DATA";
    const string StreamingAssetsFolder = "/StreamingAssets";

    public string Name => "streaming-assets";

    public void Apply(GamePatchContext context)
    {
        foreach (var file in context.GameAssemblies())
            context.Patch(file, module =>
            {
                if (StreamingAssets(module) is int n and > 0) context.Report($"{file}: {n} streamingAssetsPath read(s) go to the game's data folder");
            });
    }

    internal static int StreamingAssets(ModuleDefinition module)
    {
        var reads = module.GetTypes().SelectMany(t => t.Methods).Where(m => m.HasBody)
            .SelectMany(m => m.Body.Instructions)
            .Where(i => i.OpCode == OpCodes.Call && i.Operand is MethodReference m &&
                        m.Name == "get_streamingAssetsPath" && m.DeclaringType.FullName == "UnityEngine.Application")
            .ToList();
        if (reads.Count == 0)
        {
            return 0;
        }
        var original = (MethodReference)reads[0].Operand;
        var helper = PathsHelper(module, original);
        foreach (var read in reads) read.Operand = helper;
        return reads.Count;
    }

    // static class UnityNative.IlPatches.Paths
    // {
    //     static string streamingAssets;
    //     public static string StreamingAssets()
    //     {
    //         if (streamingAssets == null)
    //         {
    //             string data = Environment.GetEnvironmentVariable(DATA);
    //             if (!string.IsNullOrEmpty(data) && Directory.Exists(data + STREAMING_ASSETS))
    //                 streamingAssets = data + STREAMING_ASSETS;
    //             else
    //                 streamingAssets = Application.streamingAssetsPath;
    //         }
    //         return streamingAssets;
    //     }
    // }
    static MethodDefinition PathsHelper(ModuleDefinition module, MethodReference unityPath)
    {
        var existing = module.GetType("UnityNative.IlPatches", "Paths");
        if (existing != null) return existing.Methods.First(m => m.Name == "StreamingAssets");

        var ts = module.TypeSystem;
        var type = new TypeDefinition("UnityNative.IlPatches", "Paths",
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
        il.Emit(OpCodes.Ldstr, DataVariable);
        il.Emit(OpCodes.Call, module.ImportReference(getVariable));
        il.Emit(OpCodes.Stloc, candidate);
        il.Emit(OpCodes.Ldloc, candidate);
        il.Emit(OpCodes.Call, module.ImportReference(isNullOrEmpty));
        il.Emit(OpCodes.Brtrue, fallback);
        il.Emit(OpCodes.Ldloc, candidate);
        il.Emit(OpCodes.Ldstr, StreamingAssetsFolder);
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
}
