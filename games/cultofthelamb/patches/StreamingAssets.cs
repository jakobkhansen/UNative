using System;
using System.IO;
using UnityEngine;

namespace CotlAndroid
{
    public static class StreamingAssets
    {
        static string folder;

        public static string Folder()
        {
            if (folder != null) return folder;
            try
            {
                var aa = File.ReadAllText(Path.Combine(Application.persistentDataPath, "content-path.txt")).Trim();
                folder = Path.GetDirectoryName(aa);
            }
            catch (Exception e)
            {
                Debug.LogWarning("CotlAndroid: cannot find the depot's StreamingAssets: " + e.Message);
            }
            if (string.IsNullOrEmpty(folder)) folder = Application.streamingAssetsPath;
            return folder;
        }
    }

    public static class Guard
    {
        public static void Report(Exception e) => Debug.LogException(e);
    }
}
