using System;
using System.Collections;
using System.IO;
using System.Linq;
using System.Reflection;
using UnityEngine;
using static CotlAndroid.RewiredAccess;

namespace CotlAndroid
{
    public sealed class InputDiagnostics : MonoBehaviour
    {
        bool enabledByFile;
        bool dumped;
        IEnumerable joysticks;

        void Start()
        {
            enabledByFile = File.Exists(Path.Combine(Application.persistentDataPath, "input-diagnostics"));
        }

        void Update()
        {
            if (!enabledByFile) return;
            bool pressed = Input.GetKeyDown(KeyCode.Escape);
            if (pressed) Debug.Log("CotlInput: Unity Escape");
            for (int index = 0; index < 20; index++)
            {
                if (Input.GetKeyDown((KeyCode)((int)KeyCode.Joystick1Button0 + index)))
                {
                    pressed = true;
                    Debug.Log("CotlInput: Unity joystick 1 button " + index);
                }
                if (Input.GetKeyDown((KeyCode)((int)KeyCode.JoystickButton0 + index)))
                {
                    pressed = true;
                    Debug.Log("CotlInput: Unity any joystick button " + index);
                }
            }
            if (!pressed) return;
            if (!dumped) DumpMaps();
            DumpButtons();
        }

        void DumpMaps()
        {
            try
            {
                var input = Type.GetType("Rewired.ReInput, Rewired_Core", true);
                var players = input.GetProperty("players").GetValue(null);
                var player = players.GetType().GetMethod("GetPlayer", new[] { typeof(int) }).Invoke(players, new object[] { 0 });
                var controllers = Value(player, "controllers");
                var maps = Value(controllers, "maps");
                joysticks = (IEnumerable)Value(controllers, "Joysticks");
                foreach (var joystick in joysticks)
                {
                    Debug.Log("CotlInput: controller " + Value(joystick, "name"));
                    var getMaps = maps.GetType().GetMethods().First(m => m.Name == "GetMaps" &&
                        m.GetParameters().Length == 1 && m.GetParameters()[0].ParameterType.IsInstanceOfType(joystick));
                    foreach (var map in (IEnumerable)getMaps.Invoke(maps, new[] { joystick }))
                    foreach (var binding in (IEnumerable)Value(map, "AllMaps"))
                    {
                        Debug.Log("CotlInput: category=" + Value(map, "categoryId") + " layout=" + Value(map, "layoutId") +
                            " enabled=" + Value(map, "enabled") + " action=" + Value(binding, "actionId") +
                            " element=" + Value(binding, "elementIdentifierName") + " elementId=" + Value(binding, "elementIdentifierId"));
                    }
                }
                dumped = true;
            }
            catch (Exception e)
            {
                Debug.LogException(e);
                dumped = true;
            }
        }

        void DumpButtons()
        {
            if (joysticks == null) return;
            try
            {
                foreach (var joystick in joysticks)
                {
                    var read = joystick.GetType().GetMethod("GetButton", new[] { typeof(int) });
                    var identifiers = (IList)Value(joystick, "ButtonElementIdentifiers");
                    for (int index = 0; index < (int)Value(joystick, "buttonCount"); index++)
                    {
                        if (!(bool)read.Invoke(joystick, new object[] { index })) continue;
                        Debug.Log("CotlInput: Rewired button " + index + " " + Value(identifiers[index], "name") +
                            " elementId=" + Value(identifiers[index], "id"));
                    }
                }
            }
            catch (Exception e)
            {
                Debug.LogException(e);
                joysticks = null;
            }
        }

    }
}
