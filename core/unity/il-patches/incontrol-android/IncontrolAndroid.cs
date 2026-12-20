using Mono.Cecil;
using Mono.Cecil.Cil;
using Mono.Cecil.Rocks;
using static BundleSurgery.Il;

namespace BundleSurgery.IlPatches;

// incontrol-android: InControl (the gamepad library) works on Android.
//
// Three things, each measured on a device with a desktop game's InControl:
//
//   * Platform. InputManager.Platform comes from Utility.GetWindowsVersion,
//     which reads the Windows registry and off Windows returns something like
//     " 64BIT BUILD 0", so no device profile matches (the Android ones look
//     for "ANDROID"). It returns SystemInfo.operatingSystem instead, the
//     method's own non-Windows answer.
//   * Menu and View. The Android profiles for Xbox-style pads name the two
//     middle buttons Menu and View (Xbox One names); desktop games bind
//     pause and their second menu to Start and Back, what XInput calls them.
//     The profiles' Menu and View become Start and Back.
//   * Triggers. The Android profiles read L2/R2 from joystick axes, which
//     current Android pads do not move under Unity's input; they arrive as
//     joystick buttons 6 and 7 (KEYCODE_BUTTON_L2/R2). The profiles' trigger
//     mappings read those buttons, as on/off.
internal sealed class InControlAndroidModule : IIlPatchModule
{
    public string Name => "incontrol-android";

    public void Apply(GamePatchContext context)
    {
        foreach (var file in context.GameAssemblies())
            context.Patch(file, module =>
            {
                if (module.GetType("InControl", "InputManager") == null) return;
                if (InputPlatform(module)) context.Report($"{file}: InControl sees Android");
                if (PadMenuButtons(module) is int b and > 0) context.Report($"{file}: {b} Android pad Menu/View mapping(s) now Start/Back");
                if (PadTriggers(module) is int t and > 0) context.Report($"{file}: {t} Android pad trigger mapping(s) read L2/R2 as buttons");
            });
    }

    static bool InputPlatform(ModuleDefinition module)
    {
        var method = Method(module, "InControl.Utility", "GetWindowsVersion");
        var os = method?.Body.Instructions.FirstOrDefault(i => i.OpCode == OpCodes.Call && i.Operand is MethodReference m &&
            m.Name == "get_operatingSystem" && m.DeclaringType.FullName == "UnityEngine.SystemInfo")?.Operand as MethodReference;
        if (method == null || os == null)
        {
            return false;
        }
        Replace(method, il =>
        {
            il.Emit(OpCodes.Call, os);
            il.Emit(OpCodes.Ret);
        });
        return true;
    }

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
        return n;
    }

    static int PadTriggers(ModuleDefinition module)
    {
        const int LeftTrigger = 15, RightTrigger = 16;
        var profile = module.GetType("InControl", "UnityInputDeviceProfile");
        var button6 = profile?.Fields.FirstOrDefault(f => f.Name == "Button6" && f.IsStatic);
        var button7 = profile?.Fields.FirstOrDefault(f => f.Name == "Button7" && f.IsStatic);
        if (button6 == null || button7 == null)
        {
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
        return n;
    }
}
