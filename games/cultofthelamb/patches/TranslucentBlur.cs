using UnityEngine;

namespace CotlAndroid
{
    public sealed class TranslucentBlur : MonoBehaviour
    {
        static int lastUsed = -2;
        static Behaviour idle;

        public static void Used(Behaviour source, Component image, Color color)
        {
            if (!Visible(image, color)) return;
            lastUsed = Time.frameCount;
            if (source != null && !source.enabled) source.enabled = true;
        }

        public static bool Visible(Component image, Color color)
        {
            if (color.a <= 0f) return false;
            var renderer = image.GetComponent<CanvasRenderer>();
            if (renderer == null || renderer.cull || renderer.GetAlpha() * renderer.GetInheritedAlpha() <= 0f) return false;
            var canvas = image.GetComponentInParent<Canvas>();
            return canvas != null && canvas.enabled && canvas.rootCanvas.enabled;
        }

        public static bool Skip(Behaviour source, RenderTexture from, RenderTexture to)
        {
            if (Time.frameCount - lastUsed <= 1) return false;
            Graphics.Blit(from, to);
            idle = source;
            return true;
        }

        void LateUpdate()
        {
            if (idle != null && Time.frameCount - lastUsed > 1) idle.enabled = false;
            idle = null;
        }
    }
}
