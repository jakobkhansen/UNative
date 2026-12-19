using System;
using System.Collections.Generic;
using UnityEngine;

namespace CotlAndroid
{
    public static class Resolutions
    {
        static readonly int[] ShortSides = { 1440, 1200, 1080, 900, 810, 720, 600, 540 };
        const float Tolerance = 0.03f;

        static Resolution[] cached;

        public static Resolution[] Get()
        {
            if (cached != null) return cached;
            var current = Screen.currentResolution;
            if (!WindowSize(out int longSide, out int shortSide))
            {
                longSide = Math.Max(current.width, current.height);
                shortSide = Math.Min(current.width, current.height);
            }

            var list = new List<Resolution>();
            Add(list, longSide, shortSide, current);
            foreach (int target in ShortSides)
            {
                if (target >= shortSide) continue;
                int width = (int)Math.Round((double)longSide * target / shortSide);
                if ((width & 1) != 0) width++;
                if (TooClose(list, width, target)) continue;
                Add(list, width, target, current);
            }
            cached = list.ToArray();
            return cached;
        }

        static bool WindowSize(out int longSide, out int shortSide)
        {
            longSide = shortSide = 0;
            try
            {
                using (var player = new AndroidJavaClass("com.unity3d.player.UnityPlayer"))
                using (var activity = player.GetStatic<AndroidJavaObject>("currentActivity"))
                using (var manager = activity.Call<AndroidJavaObject>("getWindowManager"))
                using (var display = manager.Call<AndroidJavaObject>("getDefaultDisplay"))
                using (var point = new AndroidJavaObject("android.graphics.Point"))
                {
                    display.Call("getRealSize", point);
                    int x = point.Get<int>("x"), y = point.Get<int>("y");
                    longSide = Math.Max(x, y);
                    shortSide = Math.Min(x, y);
                }
            }
            catch (Exception e)
            {
                Debug.LogWarning("CotlAndroid: cannot measure the window: " + e.Message);
            }
            return longSide > 0 && shortSide > 0;
        }

        static bool TooClose(List<Resolution> list, int width, int height)
        {
            foreach (var r in list)
                if (Math.Abs(r.width - width) / (float)r.width < Tolerance && Math.Abs(r.height - height) / (float)r.height < Tolerance)
                    return true;
            return false;
        }

        static void Add(List<Resolution> list, int width, int height, Resolution current)
        {
            foreach (var r in list)
                if (r.width == width && r.height == height) return;
            list.Add(new Resolution { width = width, height = height, refreshRateRatio = current.refreshRateRatio });
        }
    }
}
