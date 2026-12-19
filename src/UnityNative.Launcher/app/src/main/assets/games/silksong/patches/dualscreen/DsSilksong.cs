// DsSilksong — Silksong's side of the second-screen framework (IDsGame).
//
// Everything the framework cannot know by itself, answered the way the panel
// always answered it: the in-play test is DsGameData's, the cursor is the
// game's own InventoryCursor art, the logo is DsLogoArt, the header band is
// the game's HUD (DsHudView), and labels are TMProOld text in the game's fonts
// (DsWidgets.Label). Registered by DualScreenV2 before the shell is built.

#if UNITY_ANDROID && !UNITY_EDITOR
using UnityEngine;
using UnityEngine.UI;
using TmpText = TMProOld.TextMeshProUGUI;
using TmpAlign = TMProOld.TextAlignmentOptions;

public sealed class DsSilksong : IDsGame
{
    public bool InGame { get { return DsGameData.InGame; } }

    public DsCursorArt CursorArt()
    {
        var c = DsGameArt.SelectionCursor();
        return new DsCursorArt { Corner = c.Corner, Glow = c.Glow, GlowColor = c.GlowColor };
    }

    public Sprite Logo { get { return DsLogoArt.Sprite; } }

    public IDsHeaderView CreateHeader(RectTransform host)
    {
        return host.gameObject.AddComponent<DsHudView>();
    }

    public Graphic Label(Transform parent, string name, string text, float size, Color color,
                         TextAnchor align, bool display)
    {
        return DsWidgets.Label(parent, name, text, size, color, Align(align), display);
    }

    public string GetText(Graphic label)
    {
        var t = label as TmpText;
        return t != null ? t.text : null;
    }

    public void SetText(Graphic label, string text)
    {
        var t = label as TmpText;
        if (t != null) t.text = text;
    }

    public Vector2 PreferredSize(Graphic label, string text)
    {
        var t = label as TmpText;
        return t != null ? t.GetPreferredValues(text) : Vector2.zero;
    }

    public void UseDisplayFace(Graphic label)
    {
        var t = label as TmpText;
        var font = DsTheme.Display;
        if (t == null || font == null || t.font == font) return;
        t.font = font;
        try { if (font.material != null) t.fontSharedMaterial = font.material; } catch { }
    }

    static TmpAlign Align(TextAnchor anchor)
    {
        switch (anchor)
        {
            case TextAnchor.UpperLeft:    return TmpAlign.TopLeft;
            case TextAnchor.UpperCenter:  return TmpAlign.Top;
            case TextAnchor.UpperRight:   return TmpAlign.TopRight;
            case TextAnchor.MiddleCenter: return TmpAlign.Center;
            case TextAnchor.MiddleRight:  return TmpAlign.Right;
            case TextAnchor.LowerLeft:    return TmpAlign.BottomLeft;
            case TextAnchor.LowerCenter:  return TmpAlign.Bottom;
            case TextAnchor.LowerRight:   return TmpAlign.BottomRight;
            default:                      return TmpAlign.Left;
        }
    }
}
#endif
