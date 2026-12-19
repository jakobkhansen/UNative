using UnityEngine;
using UnityEngine.Rendering;

namespace CotlAndroid
{
    public sealed class PerformanceMode : MonoBehaviour
    {
        const int OutlineDepthTesting = 2;

        static bool active;
        GlobalKeyword keyword;

        // The launcher turns it on by default; a settings file without the key
        // leaves it off, which is the game as it ships.
        public static void AttachIfEnabled(GameObject host)
        {
            if (SilksongPatches.Settings.GetBool("performance_mode", false))
                host.AddComponent<PerformanceMode>();
        }

        public static int OutlineFlags(int flags) => active ? flags & ~OutlineDepthTesting : flags;

        void Awake()
        {
            active = true;
            keyword = GlobalKeyword.Create("_PERFORMANCE_MODE");
            Debug.Log("CotlAndroid: performance mode enabled");
        }

        void LateUpdate()
        {
            if (!Shader.IsKeywordEnabled(keyword)) Shader.EnableKeyword(keyword);
            var camera = Camera.main;
            if (camera != null && camera.depthTextureMode != DepthTextureMode.None) camera.depthTextureMode = DepthTextureMode.None;
        }
    }
}
