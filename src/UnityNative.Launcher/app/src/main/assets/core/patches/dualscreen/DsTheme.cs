// DsTheme — the panel's look: colours, metrics, and the sprites it draws
// itself.
//
// The aim is the game's own look, borrowed rather than imitated -- fonts,
// icons and strings taken from the running game, so the second screen reads as
// part of it rather than as a mod of it. What can only come from a game lives
// with that game, as another part of this class: Silksong's DsThemeFonts adds
// its fonts (Display, Body) and tool colours. What is here is the framework's
// own and needs no game at all.

#if UNITY_ANDROID && !UNITY_EDITOR
using System.Collections.Generic;
using UnityEngine;

public static partial class DsTheme
{
    // ── colour ──────────────────────────────────────────────────────────────
    // A pure-black ground for OLED panels, bone-white text, and the pale gold
    // the game's menus use to mark what is selected.
    public static readonly Color Ground      = Color.black;
    public static readonly Color Panel       = new Color(0.10f, 0.09f, 0.13f, 1f);
    public static readonly Color PanelEdge   = new Color(0.32f, 0.29f, 0.36f, 1f);
    // Sections are divided, not enclosed. A rule is drawn in the gutter BETWEEN
    // two things and belongs to neither, so it is bone-white and full strength:
    // there is only ever one of them per boundary, and it is the only structure
    // on the panel that is not content.
    public static readonly Color Rule        = new Color(0.93f, 0.91f, 0.86f, 1f);
    public static readonly Color Ink         = new Color(0.93f, 0.91f, 0.86f, 1f);
    public static readonly Color InkDim      = new Color(0.62f, 0.60f, 0.58f, 1f);
    public static readonly Color InkFaint    = new Color(0.38f, 0.37f, 0.40f, 1f);
    public static readonly Color Accent      = new Color(0.96f, 0.85f, 0.55f, 1f);
    public static readonly Color Locked      = new Color(0.20f, 0.19f, 0.23f, 1f);

    // ── metrics ─────────────────────────────────────────────────────────────
    // Authored against the panel's 1240x1080. These are the numbers the whole
    // layout is built from, so they live in one place.
    //
    // The panel is ~9 cm across and held at arm's length on a handheld, so
    // everything is larger than a desktop UI would be: a 200 px cell is about
    // 14 mm, which is comfortably above the ~9 mm minimum for a touch target.
    public const float TabBarHeight = DsLayout.TabHeight;
    public const float FooterHeight = 200f;
    public const float Pad          = 20f;
    public const float RuleThickness = 2f;
    public const float TitleSize    = 42f;
    public const float BodySize     = 30f;
    // List rows are read at a glance and at arm's length, so they are larger
    // than body prose rather than smaller, which is the usual instinct.
    public const float RowSize      = 34f;
    public const float SmallSize    = 24f;

    // ── sprites ─────────────────────────────────────────────────────────────

    static Sprite _white;

    /// <summary>
    /// A 1x1 opaque sprite, so a plain rect can be drawn without relying on
    /// Unity's built-in UI sprite being present in a stripped player.
    /// </summary>
    public static Sprite White
    {
        get
        {
            if (_white != null) return _white;
            var tex = new Texture2D(1, 1, TextureFormat.RGBA32, false) { name = "DsWhite" };
            tex.SetPixel(0, 0, Color.white);
            tex.Apply();
            tex.hideFlags = HideFlags.HideAndDontSave;
            _white = Sprite.Create(tex, new UnityEngine.Rect(0, 0, 1, 1), new Vector2(0.5f, 0.5f), 1f);
            _white.hideFlags = HideFlags.HideAndDontSave;
            return _white;
        }
    }

    // Sprites pulled off the game's prefabs, cached by name so the search
    // happens once. Every lookup may legitimately return null -- the game uses
    // Addressables and an icon may not be resident before its pane has been
    // opened -- so callers must draw a placeholder rather than assume.
    static readonly Dictionary<string, Sprite> _cache = new Dictionary<string, Sprite>();

    static Sprite _disc;

    /// <summary>
    /// A filled circle, generated once.
    ///
    /// Slots are round in the game, and a square slot around a round icon
    /// reads as a different thing entirely. Generating it is preferable to
    /// hunting for a circular sprite in the game's atlases: it is eight lines,
    /// it cannot go missing, and it scales to any slot size.
    /// </summary>
    public static Sprite Disc
    {
        get
        {
            if (_disc != null) return _disc;
            const int size = 128;
            const float r = size * 0.5f;
            var tex = new Texture2D(size, size, TextureFormat.RGBA32, false) { name = "DsDisc" };
            var px = new Color32[size * size];
            for (int y = 0; y < size; y++)
            {
                for (int x = 0; x < size; x++)
                {
                    float dx = x + 0.5f - r, dy = y + 0.5f - r;
                    float d = Mathf.Sqrt(dx * dx + dy * dy);
                    // One pixel of feather, so the edge is not stair-stepped
                    // when the disc is drawn smaller than its texture.
                    float a = Mathf.Clamp01(r - d);
                    px[y * size + x] = new Color32(255, 255, 255, (byte)(a * 255f));
                }
            }
            tex.SetPixels32(px);
            tex.Apply();
            tex.wrapMode = TextureWrapMode.Clamp;
            tex.hideFlags = HideFlags.HideAndDontSave;
            _disc = Sprite.Create(tex, new UnityEngine.Rect(0, 0, size, size), new Vector2(0.5f, 0.5f), 100f);
            _disc.hideFlags = HideFlags.HideAndDontSave;
            return _disc;
        }
    }

    static Sprite _rounded;

    /// <summary>
    /// A white rounded rectangle, generated once, set up for nine-slicing.
    ///
    /// The header's buttons are solid white plates in the designs, and a plate
    /// needs a corner radius that does not stretch with it -- a button sized to
    /// "FULL MAP" and one sized to "RESET" have to show the SAME curve. That is
    /// what the border is for: Image.Type.Sliced keeps the four corners at their
    /// authored size and stretches only the middle.
    /// </summary>
    public static Sprite Rounded
    {
        get
        {
            if (_rounded != null) return _rounded;
            const int size = 48;
            const float radius = 10f;
            var tex = new Texture2D(size, size, TextureFormat.RGBA32, false) { name = "DsRounded" };
            var px = new Color32[size * size];
            for (int y = 0; y < size; y++)
            {
                for (int x = 0; x < size; x++)
                {
                    // Distance outside the rounded rect: zero anywhere in the
                    // straight middle, and the corner arc only near a corner.
                    float dx = Mathf.Max(radius - (x + 0.5f), (x + 0.5f) - (size - radius));
                    float dy = Mathf.Max(radius - (y + 0.5f), (y + 0.5f) - (size - radius));
                    dx = Mathf.Max(dx, 0f);
                    dy = Mathf.Max(dy, 0f);
                    float d = Mathf.Sqrt(dx * dx + dy * dy);
                    // One pixel of feather, so the curve is not stair-stepped.
                    float a = Mathf.Clamp01(radius - d);
                    px[y * size + x] = new Color32(255, 255, 255, (byte)(a * 255f));
                }
            }
            tex.SetPixels32(px);
            tex.Apply();
            tex.wrapMode = TextureWrapMode.Clamp;
            tex.hideFlags = HideFlags.HideAndDontSave;
            _rounded = Sprite.Create(tex, new UnityEngine.Rect(0, 0, size, size),
                                     new Vector2(0.5f, 0.5f), 100f, 0,
                                     SpriteMeshType.FullRect,
                                     new Vector4(radius + 2f, radius + 2f, radius + 2f, radius + 2f));
            _rounded.hideFlags = HideFlags.HideAndDontSave;
            return _rounded;
        }
    }

    static Sprite _edgeFade;

    /// <summary>
    /// A transparent rectangle with its outer edge fading to black, generated
    /// once and nine-sliced.
    ///
    /// Drawn over the map so it does not end on a hard rectangular cut. Sliced
    /// rather than stretched for the same reason the button plates are: the
    /// fade has to be the SAME WIDTH on every edge, and a stretched gradient
    /// would be as wide as the panel is on two sides and as tall as it is on
    /// the other two. The middle region is fully transparent, so all the
    /// stretching happens where there is nothing to distort.
    ///
    /// The curve matters as much as the width. A linear ramp reads as a grey
    /// haze creeping a long way in; raising it to a power keeps almost the
    /// whole band clear and turns to black only in the last few pixels, which
    /// is what "fade at the edge" actually looks like.
    /// </summary>
    public static Sprite EdgeFade
    {
        get
        {
            if (_edgeFade != null) return _edgeFade;
            const int fade = 40;
            const int size = fade * 2 + 2;
            var tex = new Texture2D(size, size, TextureFormat.RGBA32, false) { name = "DsEdgeFade" };
            var px = new Color32[size * size];
            for (int y = 0; y < size; y++)
            {
                for (int x = 0; x < size; x++)
                {
                    int d = Mathf.Min(Mathf.Min(x, y), Mathf.Min(size - 1 - x, size - 1 - y));
                    float t = Mathf.Clamp01(1f - d / (float)fade);
                    float a = Mathf.Pow(t, 3f);
                    px[y * size + x] = new Color32(0, 0, 0, (byte)(a * 255f));
                }
            }
            tex.SetPixels32(px);
            tex.Apply();
            tex.wrapMode = TextureWrapMode.Clamp;
            tex.hideFlags = HideFlags.HideAndDontSave;
            _edgeFade = Sprite.Create(tex, new UnityEngine.Rect(0, 0, size, size),
                                      new Vector2(0.5f, 0.5f), 100f, 0,
                                      SpriteMeshType.FullRect,
                                      new Vector4(fade, fade, fade, fade));
            _edgeFade.hideFlags = HideFlags.HideAndDontSave;
            return _edgeFade;
        }
    }

    static Sprite _chevron;

    /// <summary>
    /// A chevron pointing LEFT, generated once. Rotate it half a turn for the
    /// other direction, which is what the crest picker does with it.
    ///
    /// Generated rather than borrowed, for the same reason the disc is. The
    /// game HAS a pair of scroll arrows -- InventoryToolCrestList's
    /// scrollLeftArrow and scrollRightArrow -- but they are BaseAnimators, so
    /// the art is a frame of a clip and no field anywhere points at a sprite.
    /// Finding one would mean dumping an atlas page and matching it by eye, for
    /// a shape that is two strokes.
    ///
    /// Drawn as the set of pixels within half a stroke of either arm, which
    /// gives mitred ends and a rounded point for free; the alternative, two
    /// rotated bars, leaves a notch at the tip that is visible at this size.
    /// </summary>
    public static Sprite Chevron
    {
        get
        {
            if (_chevron != null) return _chevron;
            const int size = 64;
            const float stroke = 8f;
            var tex = new Texture2D(size, size, TextureFormat.RGBA32, false) { name = "DsChevron" };
            var px = new Color32[size * size];

            var tip = new Vector2(size * 0.32f, size * 0.5f);
            var top = new Vector2(size * 0.70f, size * 0.10f);
            var bottom = new Vector2(size * 0.70f, size * 0.90f);

            for (int y = 0; y < size; y++)
            {
                for (int x = 0; x < size; x++)
                {
                    var p = new Vector2(x + 0.5f, y + 0.5f);
                    float d = Mathf.Min(ToSegment(p, tip, top), ToSegment(p, tip, bottom));
                    // One pixel of feather, as the rounded rect uses.
                    float a = Mathf.Clamp01(stroke * 0.5f - d + 0.5f);
                    px[y * size + x] = new Color32(255, 255, 255, (byte)(a * 255f));
                }
            }

            tex.SetPixels32(px);
            tex.Apply();
            tex.wrapMode = TextureWrapMode.Clamp;
            tex.hideFlags = HideFlags.HideAndDontSave;
            _chevron = Sprite.Create(tex, new UnityEngine.Rect(0, 0, size, size),
                                     new Vector2(0.5f, 0.5f), 100f, 0, SpriteMeshType.FullRect);
            _chevron.hideFlags = HideFlags.HideAndDontSave;
            return _chevron;
        }
    }

    /// <summary>Distance from a point to a line SEGMENT, not to its line.</summary>
    static float ToSegment(Vector2 p, Vector2 a, Vector2 b)
    {
        Vector2 ab = b - a;
        float len = ab.sqrMagnitude;
        float t = len <= 0.0001f ? 0f : Mathf.Clamp01(Vector2.Dot(p - a, ab) / len);
        return Vector2.Distance(p, a + ab * t);
    }

    public static Sprite FindSprite(string name)
    {
        Sprite found;
        if (_cache.TryGetValue(name, out found)) return found;
        try
        {
            var all = Resources.FindObjectsOfTypeAll<Sprite>();
            for (int i = 0; i < all.Length; i++)
                if (all[i] != null && all[i].name == name) { found = all[i]; break; }
        }
        catch (System.Exception e)
        {
            Debug.LogWarning("[DsTheme] sprite lookup failed for '" + name + "': " + e.Message);
        }
        _cache[name] = found;
        return found;
    }
}
#endif
