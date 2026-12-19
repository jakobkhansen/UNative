// DsWidgets, Silksong's half — text in the game's own fonts.
//
// The framework's DsWidgets (core/patches/dualscreen) has the shapes; a label
// needs a font, and Silksong's are TMProOld assets (see DsThemeFonts), so the
// one widget that touches them lives here as another part of the same class.
// The framework's own labels -- tab names, header title, action buttons --
// reach this through DsSilksong, which implements IDsGame's text methods with
// it.

#if UNITY_ANDROID && !UNITY_EDITOR
using UnityEngine;
using TmpText = TMProOld.TextMeshProUGUI;
using TmpAlign = TMProOld.TextAlignmentOptions;

public static partial class DsWidgets
{
    /// <summary>
    /// Text in one of the game's fonts. Returns null if none has been found
    /// yet, which is a legitimate state early in startup.
    ///
    /// <paramref name="display"/> selects the caps face used for tabs and
    /// titles. THE RULE: use it only for strings you have written yourself and
    /// know to be uppercase. Trajan's lowercase glyphs are broken -- an "l"
    /// renders as a stub with a black foot -- so any label carrying text FROM
    /// THE GAME (an item name, a crest name, a zone name) must leave this false
    /// and take the body face, which is what the game uses for the same strings
    /// in its own UI.
    ///
    /// This is worth being blunt about because it does not look like a bug when
    /// it happens: a zone header reading "She??wood" reads as a broken font, or
    /// a broken atlas, or a missing glyph range, and the actual cause is one
    /// boolean at the call site.
    /// </summary>
    public static TmpText Label(Transform parent, string name, string text, float size,
                                Color color, TmpAlign align = TmpAlign.Left, bool display = false)
    {
        var rt = Rect(parent, name);
        var t = rt.gameObject.AddComponent<TmpText>();
        var font = display ? DsTheme.Display : DsTheme.Body;
        if (font != null)
        {
            t.font = font;
            // And the material with it. A TMP component built at runtime keeps
            // whatever material it was constructed with, and a material carries
            // the ATLAS TEXTURE: leave it behind and the glyph rects of one font
            // are used to sample another font's atlas, which does not fail
            // loudly -- most letters land on something plausible and a few come
            // out as fragments of the wrong glyph.
            try { if (font.material != null) t.fontSharedMaterial = font.material; } catch { }
        }
        t.text = text;
        t.fontSize = size;
        t.color = color;
        t.alignment = align;
        t.raycastTarget = false;
        t.enableWordWrapping = true;
        t.OverflowMode = TMProOld.TextOverflowModes.Truncate;
        return t;
    }
}
#endif
