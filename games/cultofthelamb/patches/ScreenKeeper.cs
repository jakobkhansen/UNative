using System;
using System.Reflection;
using UnityEngine;

namespace CotlAndroid
{
    public sealed class ScreenKeeper : MonoBehaviour
    {
        static readonly int[] FrameRates = { 30, 60, 300 };
        const int DefaultFrameRate = 60;

        PropertyInfo settings;
        FieldInfo graphics, targetFrameRate;

        void Awake()
        {
            try
            {
                var manager = Type.GetType("SettingsManager, Assembly-CSharp");
                settings = manager?.GetProperty("Settings", BindingFlags.Public | BindingFlags.Static);
                graphics = settings?.PropertyType.GetField("Graphics");
                targetFrameRate = graphics?.FieldType.GetField("TargetFrameRate");
            }
            catch (Exception e)
            {
                Debug.LogWarning("CotlAndroid: the frame rate setting is not readable: " + e.Message);
            }
        }

        void LateUpdate()
        {
            int width = Screen.width, height = Screen.height;
            if (height > width) Screen.SetResolution(height, width, Screen.fullScreenMode);

            if (QualitySettings.vSyncCount != 0) QualitySettings.vSyncCount = 0;
            int rate = FrameRate();
            if (Application.targetFrameRate != rate) Application.targetFrameRate = rate;
        }

        int FrameRate()
        {
            if (targetFrameRate == null) return DefaultFrameRate;
            try
            {
                var data = settings.GetValue(null, null);
                var section = data == null ? null : graphics.GetValue(data);
                if (section == null) return DefaultFrameRate;
                int index = (int)targetFrameRate.GetValue(section);
                return index >= 0 && index < FrameRates.Length ? FrameRates[index] : DefaultFrameRate;
            }
            catch
            {
                return DefaultFrameRate;
            }
        }
    }
}
