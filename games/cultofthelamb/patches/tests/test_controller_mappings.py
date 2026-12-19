from pathlib import Path
import subprocess
import tempfile
import unittest


class ControllerMappingTests(unittest.TestCase):
    def test_mapping_with_synthetic_interfaces(self):
        with tempfile.TemporaryDirectory(prefix="controller-mapping-test-") as directory:
            root = Path(directory)
            source = (Path(__file__).parent.parent / "ControllerMappings.cs").resolve()
            (root / "Test.csproj").write_text(
                '<Project Sdk="Microsoft.NET.Sdk"><PropertyGroup>'
                '<TargetFramework>net8.0</TargetFramework><OutputType>Exe</OutputType>'
                '<AssemblyName>Rewired_Core</AssemblyName>'
                '</PropertyGroup><ItemGroup><Compile Include="' + str(source) + '" />'
                '</ItemGroup></Project>'
            )
            (root / "Program.cs").write_text("""
using System;
using System.Collections.Generic;
using System.Reflection;
using CotlAndroid;
using UnityEngine;

namespace UnityEngine {
    public enum RuntimePlatform { Android, Other }
    public enum KeyCode { JoystickButton11 = 341, Joystick1Button11 = 361 }
    public class MonoBehaviour { public bool enabled = true; }
    public static class Application { public static RuntimePlatform platform = RuntimePlatform.Android; }
    public static class Input {
        public static HashSet<KeyCode> Keys = new();
        public static bool GetKey(KeyCode key) => Keys.Contains(key);
    }
    public static class Debug {
        public static List<string> Messages = new();
        public static void Log(object value) => Messages.Add(value.ToString());
        public static void LogWarning(object value) => Messages.Add(value.ToString());
        public static void LogError(object value) => throw new Exception(value.ToString());
    }
}
namespace Rewired.Interfaces {
    public interface IInputManagerJoystickPublic {}
}
namespace Rewired {
    public enum SourceKind { Button, Key }
    public enum SourceButton { None, Button11 }
    public class Identifier { public string name = "View"; public int id = 12; }
    public class Button {
        public int elementIdentifier = 12;
        public SourceKind sourceType = SourceKind.Key;
        public SourceButton sourceButton = SourceButton.None;
        public string sourceKeyCode = "Escape";
        public bool requireMultipleButtons;
        public bool ignoreIfButtonsActive;
    }
    public class Elements { public Button[] buttons = { new Button() }; }
    public class Platform_Fallback_Base { public Elements elements = new(); }
    public class Platform_Fallback : Platform_Fallback_Base {}
    public class HardwareJoystickMap_InputManager { public Platform_Fallback map = new(); }
    public class Driver : Interfaces.IInputManagerJoystickPublic {
        private HardwareJoystickMap_InputManager inputMap;
        public Driver(HardwareJoystickMap_InputManager value) { inputMap = value; }
    }
    public class Joystick {
        private Interfaces.IInputManagerJoystickPublic driver;
        public string name { get; set; } = "Xbox Test Controller";
        public int unityId { get; set; } = 1;
        public Identifier[] ButtonElementIdentifiers { get; } = new[] { new Identifier() };
        public Joystick(HardwareJoystickMap_InputManager map) { driver = new Driver(map); }
    }
    public class Controllers { public List<Joystick> Joysticks { get; } = new(); }
    public static class ReInput {
        public static bool isReady => true;
        public static Controllers controllers { get; } = new();
    }
}
public static class Program {
    static void Check(bool condition, string message) {
        if (!condition) throw new Exception(message);
    }
    static void Tick(ControllerMappings mapping) {
        typeof(ControllerMappings).GetMethod("Update", BindingFlags.Instance | BindingFlags.NonPublic).Invoke(mapping, null);
    }
    static (ControllerMappings, Rewired.Joystick, Rewired.Button) Fixture() {
        Rewired.ReInput.controllers.Joysticks.Clear();
        Input.Keys.Clear();
        Input.Keys.Add(KeyCode.JoystickButton11);
        Input.Keys.Add(KeyCode.Joystick1Button11);
        Application.platform = RuntimePlatform.Android;
        Debug.Messages.Clear();
        var hardware = new Rewired.HardwareJoystickMap_InputManager();
        var joystick = new Rewired.Joystick(hardware);
        Rewired.ReInput.controllers.Joysticks.Add(joystick);
        return (new ControllerMappings(), joystick, hardware.map.elements.buttons[0]);
    }
    public static void Main() {
        var (mapping, joystick, button) = Fixture();
        Tick(mapping);
        Check(button.sourceType == Rewired.SourceKind.Button && button.sourceButton == Rewired.SourceButton.Button11,
              "Select did not become the physical gamepad button");
        Tick(mapping);
        Check(Debug.Messages.Count == 1, "Repeatedly rewrote the same mapping");

        (mapping, joystick, button) = Fixture();
        joystick.name = "Another Controller";
        Tick(mapping);
        Check(button.sourceType == Rewired.SourceKind.Key, "Changed a non-Xbox profile");

        (mapping, joystick, button) = Fixture();
        joystick.unityId = 2;
        Tick(mapping);
        Check(button.sourceType == Rewired.SourceKind.Key, "Changed the wrong player's controller");

        (mapping, joystick, button) = Fixture();
        Application.platform = RuntimePlatform.Other;
        Tick(mapping);
        Check(button.sourceType == Rewired.SourceKind.Key, "Changed another platform");

        (mapping, joystick, button) = Fixture();
        Input.Keys.Clear();
        Tick(mapping);
        Check(button.sourceType == Rewired.SourceKind.Key, "Changed a controller without observing Select");

        (mapping, joystick, button) = Fixture();
        button.sourceType = Rewired.SourceKind.Button;
        button.requireMultipleButtons = true;
        Tick(mapping);
        Check(button.sourceButton == Rewired.SourceButton.None, "Overwrote a compound binding");
        Console.WriteLine("6 mapping scenarios passed");
    }
}
""")
            build = subprocess.run(["dotnet", "build", str(root / "Test.csproj"), "-c", "Release", "--nologo", "-v", "quiet"],
                                   capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            run = subprocess.run(["dotnet", str(root / "bin" / "Release" / "net8.0" / "Rewired_Core.dll")],
                                 capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn("6 mapping scenarios passed", run.stdout)


if __name__ == "__main__":
    unittest.main()
