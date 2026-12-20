// DsGame — what the second-screen framework needs from the game it runs in.
//
// The framework -- presentation, input, layout, shell, widgets, cursor -- knows
// nothing about any game. A handful of the things it draws can only come from
// one, though: the font its labels are set in, the art of the selection cursor,
// the logo on the title card and whatever lives in the header band. A game
// hands those over through this one interface, once, before the shell is
// built:
//
//     DsGame.Use(new MyGameDualScreen());
//
// Tab icons are not here: each screen's comes with its registration, see
// DsShell.Register.
//
// Every answer may be missing, and a missing one degrades rather than fails --
// no font is no labels, no art is no cursor, no header is an empty band. Those
// are the states the framework already had to live with while a game was
// still loading its own UI, so nothing new can go wrong by leaving one out.

#if UNITY_ANDROID && !UNITY_EDITOR
using UnityEngine;
using UnityEngine.UI;

/// <summary>The selection cursor's art: one corner bracket, and the light behind.</summary>
public struct DsCursorArt
{
    /// <summary>The top-left bracket; the bottom-right is the same art turned half a turn.</summary>
    public Sprite Corner;
    public Sprite Glow;
    /// <summary>The tint the light takes when the selection does not ask for one.</summary>
    public Color GlowColor;
    public bool Ok { get { return Corner != null; } }
}

/// <summary>
/// A live view in the header band above the screens -- the game's own HUD, for
/// one. Built by <see cref="IDsGame.CreateHeader"/> and owned by the shell.
/// </summary>
public interface IDsHeaderView
{
    void Build(RectTransform host, float width, float height);
    void SetVisible(bool visible);
    void Stop();
    /// <summary>Where the visible screen's title may go, in the header's space. No height means nowhere.</summary>
    Rect TitleSpace { get; }
}

/// <summary>A game's side of the second screen. See the file header.</summary>
public interface IDsGame
{
    /// <summary>
    /// Whether the game is in play. Until it is, the shell does not ask for any
    /// art: a game's data is usually half-built on its menus.
    /// </summary>
    bool InGame { get; }

    DsCursorArt CursorArt();

    /// <summary>The title card's art, fitted whole to the panel. Null for a blank card.</summary>
    Sprite Logo { get; }

    /// <summary>Put a header view on <paramref name="host"/>, or return null for none.</summary>
    IDsHeaderView CreateHeader(RectTransform host);

    // ── text ────────────────────────────────────────────────────────────────
    //
    // Labels are whatever text component the game's fonts work with, so the
    // framework holds them as the Graphic they all are -- colour, rect and
    // activation need nothing more -- and asks the game for the rest.

    /// <summary>
    /// A label in the game's font. <paramref name="display"/> asks for its
    /// display (heading) face rather than its body face. Null if there is no
    /// font yet.
    /// </summary>
    Graphic Label(Transform parent, string name, string text, float size, Color color,
                  TextAnchor align, bool display);

    string GetText(Graphic label);
    void SetText(Graphic label, string text);
    Vector2 PreferredSize(Graphic label, string text);

    /// <summary>Set a label in the display face, if it is not already.</summary>
    void UseDisplayFace(Graphic label);
}

/// <summary>The registered game, with null-safe forwarding for the framework's own use.</summary>
public static class DsGame
{
    public static IDsGame Current { get; private set; }

    public static void Use(IDsGame game) { Current = game; }

    public static bool InGame { get { return Current != null && Current.InGame; } }

    public static DsCursorArt CursorArt()
    {
        return Current != null ? Current.CursorArt() : default(DsCursorArt);
    }

    public static Sprite Logo { get { return Current != null ? Current.Logo : null; } }

    public static IDsHeaderView CreateHeader(RectTransform host)
    {
        return Current != null ? Current.CreateHeader(host) : null;
    }

    public static Graphic Label(Transform parent, string name, string text, float size, Color color,
                                TextAnchor align = TextAnchor.MiddleLeft, bool display = false)
    {
        return Current != null ? Current.Label(parent, name, text, size, color, align, display) : null;
    }

    public static string GetText(Graphic label)
    {
        return label != null && Current != null ? Current.GetText(label) : null;
    }

    public static void SetText(Graphic label, string text)
    {
        if (label != null && Current != null) Current.SetText(label, text);
    }

    public static Vector2 PreferredSize(Graphic label, string text)
    {
        return label != null && Current != null ? Current.PreferredSize(label, text) : Vector2.zero;
    }

    public static void UseDisplayFace(Graphic label)
    {
        if (label != null && Current != null) Current.UseDisplayFace(label);
    }
}
#endif
