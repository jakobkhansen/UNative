using Mono.Cecil;
using Mono.Cecil.Cil;
using static BundleSurgery.Il;

namespace BundleSurgery.Games.EnterTheGungeon;

// Enter the Gungeon's own IL patches, applied by bundle-surgery patch-game
// after the shared modules its game.json and engine line select (see
// game.json "ilPatches" and core/unity/engines/2017.4.json). Built into the game's
// own IlPatches.dll (tools/unity/bundle-surgery/GamePatches).
internal sealed class EnterTheGungeonPatches : IGamePatches
{
    public void Apply(GamePatchContext context)
    {
        context.Patch("Assembly-CSharp.dll", module =>
        {
            if (NoMediaPlayer(module)) context.Report("no wmplayer.exe movie");
            if (RestoreResolutionOnAndroid(module)) context.Report("the saved resolution is applied on Android");
        });
    }

    // GameManager.Awake applies the resolution saved in the options only on
    // Windows, Linux and Metro, so a size chosen on Android lasted until the
    // game was closed. Before Awake logs "Post GameManager.Awake.Resolution",
    // this adds: if (Application.platform == RuntimePlatform.Android)
    // LoadResolutionFromOptions(); -- with every branch that went to that log
    // line going through it.
    static bool RestoreResolutionOnAndroid(ModuleDefinition module)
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
            return false;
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
        return true;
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
}
