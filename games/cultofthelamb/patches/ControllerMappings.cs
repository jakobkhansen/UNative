using System;
using System.Collections;
using System.Collections.Generic;
using System.Reflection;
using UnityEngine;
using static CotlAndroid.RewiredAccess;

namespace CotlAndroid
{
    public sealed class ControllerMappings : MonoBehaviour
    {
        readonly HashSet<object> checkedControllers = new HashSet<object>();
        Type input;

        void Update()
        {
            if (Application.platform != RuntimePlatform.Android || !Input.GetKey(KeyCode.JoystickButton11)) return;
            try
            {
                if (input == null) input = Type.GetType("Rewired.ReInput, Rewired_Core", true);
                if (!(bool)input.GetProperty("isReady").GetValue(null)) return;
                var controllers = input.GetProperty("controllers").GetValue(null);
                foreach (var joystick in (IEnumerable)Value(controllers, "Joysticks"))
                {
                    if (checkedControllers.Contains(joystick)) continue;
                    var name = (string)Value(joystick, "name");
                    if (name.IndexOf("Xbox", StringComparison.OrdinalIgnoreCase) < 0) continue;
                    int unityId = (int)Value(joystick, "unityId");
                    if (unityId < 1 || unityId > 16) continue;
                    var key = (KeyCode)((int)KeyCode.Joystick1Button11 + (unityId - 1) * 20);
                    if (!Input.GetKey(key)) continue;
                    RepairSelect(joystick, name);
                    checkedControllers.Add(joystick);
                }
            }
            catch (Exception e)
            {
                Debug.LogError("CotlAndroid: could not repair the Android Select mapping: " + e);
                enabled = false;
            }
        }

        static void RepairSelect(object joystick, string name)
        {
            var source = FieldOfType(joystick, "Rewired.Interfaces.IInputManagerJoystickPublic");
            var hardware = source == null ? null : FieldOfType(source, "Rewired.HardwareJoystickMap_InputManager");
            if (hardware == null) return;
            var map = Value(hardware, "map");
            var baseType = map.GetType();
            while (baseType != null && baseType.Name != "Platform_Fallback_Base") baseType = baseType.BaseType;
            if (baseType == null) return;
            var buttons = (IEnumerable)Value(Value(map, "elements"), "buttons");
            foreach (var identifier in (IEnumerable)Value(joystick, "ButtonElementIdentifiers"))
            {
                string buttonName = (string)Value(identifier, "name");
                if (buttonName != "View" && buttonName != "Back") continue;
                int id = (int)Value(identifier, "id");
                foreach (var button in buttons)
                {
                    if ((int)Value(button, "elementIdentifier") != id) continue;
                    var kind = button.GetType().GetField("sourceType");
                    var key = button.GetType().GetField("sourceButton");
                    string oldKind = kind.GetValue(button).ToString();
                    string oldKey = key.GetValue(button).ToString();
                    if (oldKind == "Button" && oldKey == "Button11") return;
                    if ((oldKind != "Button" && oldKind != "Key") ||
                        (bool)Value(button, "requireMultipleButtons") || (bool)Value(button, "ignoreIfButtonsActive"))
                    {
                        Debug.LogWarning("CotlAndroid: Select uses an unsupported compound mapping on " + name);
                        return;
                    }
                    var previous = oldKind == "Key" ? Value(button, "sourceKeyCode").ToString() : oldKey;
                    kind.SetValue(button, Enum.Parse(kind.FieldType, "Button"));
                    key.SetValue(button, Enum.Parse(key.FieldType, "Button11"));
                    Debug.Log("CotlAndroid: " + name + " " + buttonName + " mapped from " + oldKind +
                        "/" + previous + " to Unity button 11");
                    return;
                }
                throw new InvalidOperationException("No hardware input matches " + buttonName);
            }
        }
    }

    static class RewiredAccess
    {
        public static object Value(object instance, string name)
        {
            var property = instance.GetType().GetProperty(name);
            if (property != null) return property.GetValue(instance);
            var field = instance.GetType().GetField(name);
            if (field != null) return field.GetValue(instance);
            throw new MissingMemberException(instance.GetType().FullName, name);
        }

        public static object FieldOfType(object instance, string name)
        {
            for (var type = instance.GetType(); type != null; type = type.BaseType)
            foreach (var field in type.GetFields(BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly))
                if (field.FieldType.FullName == name) return field.GetValue(instance);
            return null;
        }
    }
}
