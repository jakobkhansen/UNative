using System;
using System.Linq;
using UnityEngine;

// The dual-screen framework's regressions: touch mapping, layout and gestures.
// A game's own (Silksong's HUD, zoom slider, cycle row) live with the game, in
// games/<name>/patches/tests.
static class Program
{
    static int assertions;

    static void Main()
    {
        Mapping();
        Layout();
        CanvasEdges();
        ShellGestures();
        FastTap();
        Cancellation();
        Resize();
        Pinch();
        DragAndFling();
        Console.WriteLine("Dual-screen layout and gestures: " + assertions + " assertions passed");
    }

    static void Assert(bool condition, string message)
    {
        assertions++;
        if (!condition) throw new Exception(message);
    }

    static DsTouch.Point P(TouchPhase phase, float x, float y, double time, int id = 0) =>
        new DsTouch.Point { Phase = phase, Position = new Vector2(x, y), Time = time, FingerId = id };

    static void Types(DsInput input, params DsGestureType[] expected)
    {
        Assert(input.Gestures.Select(g => g.Type).SequenceEqual(expected),
            "Unexpected gestures: " + string.Join(", ", input.Gestures.Select(g => g.Type)));
    }

    static void Mapping()
    {
        // Insets, density, a resized surface and a different canvas scale.
        var surfaces = new[] {
            new Vector2(1240, 1080), new Vector2(1240, 969),
            new Vector2(992, 864), new Vector2(2480, 2160),
        };
        var canvases = new[] {
            new Vector2(1240, 1080), new Vector2(1309, 1023),
        };
        foreach (var surface in surfaces)
        foreach (var canvas in canvases)
        foreach (float inset in new[] { 0f, 55f, 111f })
        foreach (float y in new[] { 1f, 80f, 159f, 300f, 800f, 952f, 1000f, 1079f })
        for (int tab = 0; tab < 5; tab++)
        {
            float x = (tab + 0.5f) * 1240f / 5f;
            Vector2 rendered = new Vector2(x / canvas.x * surface.x,
                                           y / canvas.y * surface.y + inset);
            Vector2 local = rendered - new Vector2(0, inset);
            Vector2 mapped = DsTouch.MapToCanvas(
                new Vector2(local.x / surface.x, local.y / surface.y), canvas, 1080);
            Assert(Math.Abs(mapped.x - x) < 0.001f && Math.Abs(1080 - mapped.y - y) < 0.001f,
                "A rendered point did not map back into its own layout");
            var layout = new DsLayout(1240, 1080);
            int hit = layout.TabAt(layout.ToLayout(mapped), 5);
            // A float round trip at the exact divider can land on either side.
            bool atDivider = Math.Abs(y - layout.Tabs.y) < 0.001f;
            Assert(atDivider ? hit == tab || hit == -1 : hit == (y >= layout.Tabs.y ? tab : -1),
                "Wrong bottom tab: surface=" + surface + " canvas=" + canvas + " inset=" + inset +
                " y=" + y + " mapped-y=" + layout.ToLayout(mapped).y.ToString("R") + " hit=" + hit);
        }
    }

    static void Layout()
    {
        var thor = new DsLayout(1240, 1080);
        Assert(thor.Hud.height == 240f && thor.Tabs.height == 140f && thor.Body.height == 700f,
            "The Thor layout does not reserve the requested HUD and tab space");
        foreach (float width in new[] { 992f, 1240f, 1920f })
        foreach (float height in new[] { 720f, 969f, 1080f, 1440f })
        {
            var layout = new DsLayout(width, height);
            Assert(layout.Hud.y == 0f && Math.Abs(layout.Hud.yMax - layout.Body.y) < 0.001f, "HUD/body boundary differs");
            Assert(Math.Abs(layout.Body.yMax - layout.Tabs.y) < 0.001f &&
                   Math.Abs(layout.Tabs.yMax - height) < 0.001f, "Body/tab boundary differs");
            Assert(layout.Body.height > 0 && layout.Hud.width == width, "Invalid content bounds");
            Assert(layout.TabAt(new Vector2(width * 0.5f, 40), 5) == -1, "Old top tabs are still live");
            for (int count = 1; count <= 5; count++)
            for (int i = 0; i < count; i++)
            {
                Rect tab = layout.TabRect(i, count);
                Assert(layout.TabAt(tab.center, count) == i, "Tab centers disagree with hit testing");
                Assert(Math.Abs(tab.yMax - height) < 0.001f, "Tab does not touch the bottom edge");
            }
            Assert(layout.TabAt(new Vector2(-1, height - 1), 5) == -1, "Left overflow selected a tab");
            Assert(layout.TabAt(new Vector2(width, height - 1), 5) == -1, "Right overflow selected a tab");
            Assert(layout.TabAt(new Vector2(1, height), 5) == -1, "Bottom overflow selected a tab");
            Assert(layout.TabAt(layout.Tabs.center, 0) == -1, "Empty tab bar selected a tab");
            Assert(layout.TabAt(new Vector2(1, layout.Tabs.y), 5) == 0, "Exact top edge missed the tab");
            Assert(layout.TabAt(new Vector2(1, layout.Tabs.y - 0.125f), 5) == -1, "Body edge selected a tab");

            foreach (var local in new[] {
                new Rect(20, 72, width - 40, layout.Body.height - 92),
                new Rect(width - 270, 8, 250, 52),
                new Rect(20, 20, 400, layout.Body.height - 40),
            })
            {
                Rect panel = layout.InBody(local);
                Assert(panel.y == local.y + layout.Body.y && panel.x == local.x, "Body offset was not applied");
                Assert(panel.yMin >= layout.Body.yMin && panel.yMax <= layout.Body.yMax,
                    "Content hitbox overlaps the HUD or bottom tabs");
            }
        }
        Throws<ArgumentOutOfRangeException>(() => new DsLayout(0, 1080));
        Throws<ArgumentOutOfRangeException>(() => new DsLayout(1240, float.NaN));
        Throws<ArgumentOutOfRangeException>(() => DsLayout.Current.TabRect(5, 5));
    }

    static DsGesture Gesture(DsGestureType type, Vector2 point, DsLayout layout) =>
        new DsGesture { Type = type, Position = new Vector2(point.x, layout.InputHeight - point.y), Scale = 1f };

    static void CanvasEdges()
    {
        DsPresentation.LayoutSize = Vector2.zero;
        Assert(DsLayout.Current.Width == 1240 && DsLayout.Current.Height == 1080,
            "A not-yet-laid-out canvas blocked shell startup");
        DsPresentation.LayoutSize = new Vector2(1240, 1080);
        foreach (Vector2 canvas in new[] {
            new Vector2(1240, 1080), new Vector2(1309, 1023), new Vector2(1160, 1155),
        })
        foreach (Vector2 surface in new[] { new Vector2(1240, 1080), new Vector2(1240, 969) })
        foreach (float inputHeight in new[] { 969f, 1080f })
        {
            var layout = new DsLayout(canvas.x, canvas.y, inputHeight);
            Assert(Math.Abs(layout.Tabs.yMax / canvas.y * surface.y - surface.y) < 0.001f,
                "Tab strip does not end at the physical surface edge");
            Assert(layout.MatchesSize(canvas), "Current canvas requested another rebuild");
            Assert(!layout.MatchesSize(canvas + new Vector2(0, 1)), "Canvas resize was not detected");
            for (int i = 0; i < 5; i++)
            {
                var tab = layout.TabRect(i, 5);
                Vector2 pixels = new Vector2(tab.center.x / canvas.x * surface.x, tab.center.y / canvas.y * surface.y);
                Vector2 mapped = DsTouch.MapToCanvas(
                    new Vector2(pixels.x / surface.x, pixels.y / surface.y), canvas, inputHeight);
                Assert(layout.TabAt(layout.ToLayout(mapped), 5) == i,
                    "Bottom tab did not hit after canvas scaling");
                Vector2 bottom = DsTouch.MapToCanvas(new Vector2((i + 0.5f) / 5f, 0.999f), canvas, inputHeight);
                Assert(layout.TabAt(layout.ToLayout(bottom), 5) == i, "Physical bottom edge missed the tab strip");
            }
        }
    }

    static void ShellGestures()
    {
        var layout = new DsLayout(1240, 1080);
        var routing = new DsShellInput();
        int tab;
        for (int i = 0; i < 5; i++)
        {
            Vector2 point = layout.TabRect(i, 5).center;
            Assert(routing.Route(Gesture(DsGestureType.Down, point, layout), layout, 5, out tab) == DsGestureTarget.None,
                "Tab press reached the content");
            routing.Route(Gesture(DsGestureType.Up, point, layout), layout, 5, out tab);
            Assert(routing.Route(Gesture(DsGestureType.Tap, point, layout), layout, 5, out tab) == DsGestureTarget.Tab &&
                   tab == i, "Bottom tap did not select its tab");
        }
        foreach (Vector2 start in new[] { layout.Hud.center, layout.Tabs.center })
        {
            routing.Route(Gesture(DsGestureType.Down, start, layout), layout, 5, out tab);
            foreach (var type in new[] { DsGestureType.Drag, DsGestureType.Pinch, DsGestureType.Tap })
                Assert(routing.Route(Gesture(type, layout.Body.center, layout), layout, 5, out tab) == DsGestureTarget.None,
                    "A gesture from the frame leaked into the body");
        }
        routing.Route(Gesture(DsGestureType.Down, layout.Body.center, layout), layout, 5, out tab);
        Assert(routing.Route(Gesture(DsGestureType.Drag, layout.Body.center, layout), layout, 5, out tab) == DsGestureTarget.Body,
            "Body drag was lost");
        Assert(routing.Route(Gesture(DsGestureType.Drag, layout.Tabs.center, layout), layout, 5, out tab) == DsGestureTarget.None,
            "Dragging into tabs scrolled the content");
        Assert(routing.Route(Gesture(DsGestureType.Up, layout.Tabs.center, layout), layout, 5, out tab) == DsGestureTarget.Body,
            "Drag release outside the body was lost");
        Assert(routing.Route(Gesture(DsGestureType.Pinch, layout.Body.center, layout), layout, 5, out tab) == DsGestureTarget.Body,
            "Pinch after the recognizer's Up was lost");
        Assert(routing.Route(Gesture(DsGestureType.Tap, layout.Tabs.center, layout), layout, 5, out tab) == DsGestureTarget.None,
            "A body gesture switched tabs");
        routing.Reset();
        Assert(routing.Route(Gesture(DsGestureType.Tap, layout.Body.center, layout), layout, 5, out tab) == DsGestureTarget.None,
            "A tap survived suspension");
    }

    static void Throws<T>(Action action) where T : Exception
    {
        try { action(); }
        catch (T) { assertions++; return; }
        throw new Exception("Expected " + typeof(T).Name);
    }

    static void FastTap()
    {
        var input = new DsInput();
        input.Poll(new[] { P(TouchPhase.Began, 300, 1040, 1), P(TouchPhase.Ended, 300, 1040, 1.01) }, 1);
        Types(input, DsGestureType.Down, DsGestureType.Up, DsGestureType.Tap);
        input.Poll(Array.Empty<DsTouch.Point>(), 1);
        Types(input);
        input.Poll(new[] { P(TouchPhase.Began, 400, 1040, 2), P(TouchPhase.Ended, 400, 1040, 2.1) }, 1);
        Types(input, DsGestureType.Down, DsGestureType.Up, DsGestureType.Tap);
    }

    static void Cancellation()
    {
        var input = new DsInput();
        input.Poll(new[] { P(TouchPhase.Began, 20, 30, 1), P(TouchPhase.Canceled, 20, 30, 1.1) }, 1);
        Types(input, DsGestureType.Down, DsGestureType.Up);
        input.Poll(new[] { P(TouchPhase.Moved, 25, 35, 1.2), P(TouchPhase.Ended, 25, 35, 1.3) }, 1);
        Types(input);
        input.Poll(new[] { P(TouchPhase.Began, 20, 30, 2) }, 1);
        input.Cancel();
        Types(input, DsGestureType.Up);
        input.Poll(new[] { P(TouchPhase.Ended, 20, 30, 2.1) }, 1);
        Types(input);
    }

    static void Resize()
    {
        var input = new DsInput();
        input.Poll(new[] { P(TouchPhase.Began, 20, 30, 1) }, 1);
        input.Poll(new[] { P(TouchPhase.Moved, 40, 60, 1.1), P(TouchPhase.Ended, 40, 60, 1.2) }, 2);
        Types(input, DsGestureType.Up);
        input.Poll(new[] { P(TouchPhase.Began, 20, 30, 2), P(TouchPhase.Ended, 20, 30, 2.1) }, 2);
        Types(input, DsGestureType.Down, DsGestureType.Up, DsGestureType.Tap);
    }

    static void Pinch()
    {
        var input = new DsInput();
        input.Poll(new[] {
            P(TouchPhase.Began, 100, 100, 1, 2),
            P(TouchPhase.Began, 300, 100, 1.01, 7),
            P(TouchPhase.Moved, 400, 100, 1.02, 7),
        }, 1);
        Types(input, DsGestureType.Down, DsGestureType.Up, DsGestureType.Pinch);
        Assert(Math.Abs(input.Gestures.Last().Scale - 1.5f) < 0.001f, "Incorrect pinch scale");
        input.Poll(new[] {
            P(TouchPhase.Ended, 100, 100, 1.1, 2),
            P(TouchPhase.Moved, 450, 100, 1.2, 7),
            P(TouchPhase.Ended, 450, 100, 1.3, 7),
        }, 1);
        Types(input);
    }

    static void DragAndFling()
    {
        var input = new DsInput();
        input.Poll(new[] {
            P(TouchPhase.Began, 100, 100, 1),
            P(TouchPhase.Moved, 300, 100, 1.05),
            P(TouchPhase.Ended, 300, 100, 1.06),
        }, 1);
        Types(input, DsGestureType.Down, DsGestureType.Drag, DsGestureType.Up, DsGestureType.Fling);
        input.Poll(new[] {
            P(TouchPhase.Began, 100, 100, 2),
            P(TouchPhase.Moved, 300, 100, 2.05),
            P(TouchPhase.Ended, 300, 100, 3),
        }, 1);
        Types(input, DsGestureType.Down, DsGestureType.Drag, DsGestureType.Up);
        input.Poll(new[] { P(TouchPhase.Began, 100, 100, 4), P(TouchPhase.Ended, 200, 100, 4.5) }, 1);
        Assert(input.Gestures.All(g => g.Type != DsGestureType.Tap), "Release movement became a tap");
    }
}

// Only the scene-dependent lookup is replaced. The tests execute the actual
// gesture recognizer and coordinate mapping against Unity's managed types.
public static class DsPresentation
{
    public static int PanelW => 1240;
    public static int PanelH => 1080;
    public static Vector2 LayoutSize { get; set; } = new Vector2(1240, 1080);
    public static Vector2 FromSurface(Vector2 point) =>
        DsTouch.MapToCanvas(point, new Vector2(1240, 1080), 1080);
}
