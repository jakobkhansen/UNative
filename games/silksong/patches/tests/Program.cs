using System;
using System.Linq;
using UnityEngine;

// Silksong's dual-screen regressions: the header HUD's routing and framing,
// the map's zoom slider, and the tool cycle row. The framework's own -- touch
// mapping, layout, gestures -- are in core/unity/patches/dualscreen/tests.
static class Program
{
    static int assertions;

    static void Main()
    {
        HudVisibility();
        HudScopes();
        HudFraming();
        ZoomSlider();
        CycleRow();
        Console.WriteLine("Silksong dual-screen HUD routing, zoom slider and cycle row: " + assertions + " assertions passed");
    }

    static void Assert(bool condition, string message)
    {
        assertions++;
        if (!condition) throw new Exception(message);
    }

    static void Throws<T>(Action action) where T : Exception
    {
        try { action(); }
        catch (T) { assertions++; return; }
        throw new Exception("Expected " + typeof(T).Name);
    }

    static void CycleRow()
    {
        var all = DsCycleLayout.Offsets(new[] { true, true, true }, 1.8f);
        Assert(all.SequenceEqual(new[] { -1.8f, 0f, 1.8f }), "Three lures not centred on the middle one");

        // A missing lure closes the row up, as the game's centred layout does.
        var gap = DsCycleLayout.Offsets(new[] { true, false, true }, 1.8f);
        Assert(gap[0] == -0.9f && float.IsNaN(gap[1]) && gap[2] == 0.9f,
               "Two lures not centred around the missing one");

        Assert(!DsCycleLayout.Visible(new[] { true, false, false }), "A single lure is still offered as a choice");
        Assert(DsCycleLayout.Visible(new[] { false, true, true }), "Two lures are not offered as a choice");
    }

    static void HudVisibility()
    {
        Assert(DsHudRouting.CanvasCanPresent(true, RenderMode.ScreenSpaceCamera, 0, true, 1, 1),
            "A live second-screen camera was rejected by the overlay-only canvas display field");
        Assert(!DsHudRouting.CanvasCanPresent(true, RenderMode.ScreenSpaceCamera, 1, true, 0, 1),
            "A primary camera was accepted because the canvas's unused display field named the second screen");
        Assert(!DsHudRouting.CanvasCanPresent(true, RenderMode.ScreenSpaceCamera, 1, false, 1, 1),
            "A disabled camera was treated as ready");
        Assert(!DsHudRouting.CanvasCanPresent(true, RenderMode.ScreenSpaceCamera, 1, false, -1, 1),
            "A missing camera was treated as ready");
        Assert(!DsHudRouting.CanvasCanPresent(false, RenderMode.ScreenSpaceCamera, 0, true, 1, 1),
            "A disabled canvas was treated as ready");
        Assert(DsHudRouting.CanvasCanPresent(true, RenderMode.ScreenSpaceOverlay, 1, false, -1, 1),
            "Overlay mode incorrectly required a render camera");
        Assert(!DsHudRouting.CanvasCanPresent(true, RenderMode.ScreenSpaceOverlay, 0, true, 1, 1),
            "A primary overlay was accepted because of its unused camera");
        Assert(!DsHudRouting.CanvasCanPresent(false, RenderMode.ScreenSpaceOverlay, 1, false, -1, 1),
            "A disabled overlay was treated as ready");
        Assert(!DsHudRouting.CanvasCanPresent(true, RenderMode.WorldSpace, 1, true, 1, 1),
            "An unsupported world-space canvas was treated as a secondary display");
        Assert(!DsHudRouting.HasPresentedFrame(true, -1, 0), "Missing capture was considered presented");
        Assert(!DsHudRouting.HasPresentedFrame(false, 99, 100), "Transparent HUD was considered presented");
        Assert(!DsHudRouting.HasPresentedFrame(true, 100, 100), "First capture hid the top HUD before canvas rebuild");
        Assert(!DsHudRouting.HasPresentedFrame(true, 98, 100), "Stale capture was considered presented");
        Assert(DsHudRouting.HasPresentedFrame(true, 99, 100), "Previous capture was not handed to the canvas");
        foreach (bool show in new[] { false, true })
        foreach (bool ready in new[] { false, true })
        foreach (bool native in new[] { false, true })
        foreach (int captured in new[] { -1, 99, 100 })
            Assert(DsHudRouting.HideOnPrimary(show, ready, native, captured, 100) ==
                   (!show && ready && native && captured == 100), "Unsafe primary HUD visibility");
        Assert(!DsHudRouting.HideOnPrimary(false, true, true, -1, -1), "An unrendered HUD suppressed the original");
        Assert(DsHudRouting.IsPrimaryCamera(0, false, 32), "Primary HUD camera not recognized");
        Assert(!DsHudRouting.IsPrimaryCamera(1, false, 32), "Secondary camera was treated as primary");
        Assert(!DsHudRouting.IsPrimaryCamera(0, true, 32), "Map render texture was treated as primary");
        Assert(DsHudRouting.IsPrimaryCamera(0, true, 32, true), "Resolution-scaled primary HUD was not recognized");
        Assert(!DsHudRouting.IsPrimaryCamera(1, true, 32, true), "A secondary target was treated as primary");
        Assert(!DsHudRouting.IsPrimaryCamera(0, false, 64), "A non-HUD camera was changed");
        int foreign = (1 << 17) | 32;
        Assert(DsHudRouting.RestoreMask(foreign, 32 | DsHudRouting.CaptureMask) ==
               (foreign | DsHudRouting.CaptureMask), "Mask restoration overwrote unrelated bits");
        Assert(DsHudRouting.RestoreMask(foreign | DsHudRouting.CaptureMask, 32) == foreign,
            "Mask restoration did not restore a cleared capture bit");
        Assert((DsHudRouting.PrimaryMask(32, true, true) & DsHudRouting.CaptureMask) == 0,
            "A hidden HUD left radial canvas batches on the primary camera");
        Assert((DsHudRouting.PrimaryMask(32, false, true) & DsHudRouting.CaptureMask) != 0,
            "First-frame/failure fallback hid the radial canvas batches");
        Assert(DsHudRouting.PrimaryMask(32, false, false) == 32,
            "A primary camera was changed without a routed canvas batch");
    }

    sealed class RenderTarget
    {
        public int Layer = DsHudRouting.SourceLayer;
        public bool Alive = true, FailCapture, FailRestore;
    }

    static DsHudRenderScope<RenderTarget> RenderScope() => new DsHudRenderScope<RenderTarget>(
        t => t != null && t.Alive, t => t.Layer, (t, layer) => {
            if (t.FailCapture && layer == DsHudRouting.CaptureLayer) throw new InvalidOperationException("capture");
            if (t.FailRestore && layer == DsHudRouting.SourceLayer)
            {
                t.FailRestore = false;
                throw new InvalidOperationException("restore");
            }
            t.Layer = layer;
        });

    static void HudScopes()
    {
        var first = new RenderTarget();
        var second = new RenderTarget();
        var world = new RenderTarget { Layer = 0 };
        var scope = RenderScope();
        scope.Begin(new[] { first, second, first, world, null });
        Assert(scope.Count == 2 && first.Layer == 3 && second.Layer == 3 && world.Layer == 0,
            "Capture changed an unowned renderer or routed a duplicate");
        Throws<InvalidOperationException>(() => scope.Begin(new[] { first }));
        scope.Restore();
        Assert(!scope.Active && first.Layer == 5 && second.Layer == 5, "Render scope did not restore the HUD");
        scope.Restore();

        scope.Begin(new[] { first, second });
        first.Layer = 7;
        second.Alive = false;
        scope.Restore();
        Assert(!scope.Active && first.Layer == 7, "Restoration overwrote a foreign change or retained destroyed objects");

        first.Layer = 5;
        var broken = new RenderTarget { FailCapture = true };
        Throws<InvalidOperationException>(() => scope.Begin(new[] { first, broken }));
        Assert(!scope.Active && first.Layer == 5 && broken.Layer == 5, "Failed capture left the HUD hidden");

        broken.FailCapture = false;
        scope.Begin(new[] { first, broken });
        broken.FailRestore = true;
        Throws<AggregateException>(() => scope.Restore());
        Assert(scope.Active && first.Layer == 5 && scope.Count == 1, "One restore failure blocked other restorations");
        scope.Restore();
        Assert(!scope.Active && broken.Layer == 5, "A failed restoration could not be retried");

        var toolSprite = new RenderTarget();
        var worldCanvas = new RenderTarget();
        var chargeRing = new RenderTarget();
        var emptyRing = new RenderTarget();
        var hudParts = new[] { toolSprite, worldCanvas, chargeRing, emptyRing };
        scope.Begin(hudParts);
        Assert(hudParts.All(p => p.Layer == DsHudRouting.CaptureLayer),
            "Tool artwork and radial canvas graphics were not routed together");
        scope.Restore();
        Assert(hudParts.All(p => p.Layer == DsHudRouting.SourceLayer),
            "Tool artwork or charge rings were left off the native layer");

        var canvasScope = RenderScope();
        canvasScope.Begin(new[] { worldCanvas, chargeRing, emptyRing });
        int batchedLayer = worldCanvas.Layer;
        scope.Begin(new[] { toolSprite });
        scope.Restore();
        Assert(canvasScope.Active && worldCanvas.Layer == batchedLayer && batchedLayer == DsHudRouting.CaptureLayer,
            "Canvas layers were restored before all cameras consumed the UI batch");
        Assert((DsHudRouting.PrimaryMask(32, true, true) & (1 << batchedLayer)) == 0,
            "Primary rendering included the captured charge-ring batch");
        Assert((DsHudRouting.PrimaryMask(32, false, true) & (1 << batchedLayer)) != 0,
            "Show-on-top did not include the captured charge-ring batch");
        canvasScope.Restore();
        Assert(new[] { worldCanvas, chargeRing, emptyRing }.All(p => p.Layer == DsHudRouting.SourceLayer),
            "Canvas batch layers were not restored before the next native update");
    }

    static void HudFraming()
    {
        var viewport = new Vector2(918, 200);
        var anchor = new Vector3(-2.13f, 0.19f, -2f);
        foreach (float pitch in new[] { 0.5f, 0.8f, 0.94f, 1.4f })
        foreach (int masks in new[] { 1, 5, 10, 20, 40 })
        {
            float rightmost = anchor.x + (masks - 1) * pitch;
            var frame = new DsHudFrame(anchor, pitch, rightmost, viewport, 1f, 1f);
            if (masks <= 10)
                Assert(Math.Abs(frame.PixelPitch - 55f) < 0.001f, "Normal mask spacing did not reach the larger target");
            else
                Assert(frame.PixelPitch < 55f, "Overflowing lifeblood was not fitted into the header");

            float halfWidth = frame.HalfHeight * viewport.x / viewport.y;
            var bounds = frame.LayoutBounds;
            Assert(frame.Position.x - halfWidth <= bounds.min.x + 0.001f &&
                   frame.Position.x + halfWidth >= bounds.max.x - 0.001f, "Health layout was cropped horizontally");
            Assert(frame.Position.y - frame.HalfHeight <= bounds.min.y + 0.001f &&
                   frame.Position.y + frame.HalfHeight >= bounds.max.y - 0.001f, "Health layout was cropped vertically");
            Assert(frame.Position.z < bounds.min.z, "HUD camera was placed behind the art");
            float pixelsPerUnit = frame.PixelPitch / pitch;
            float firstX = (anchor.x - frame.Position.x) * pixelsPerUnit + viewport.x * 0.5f;
            float firstY = viewport.y * 0.5f - (anchor.y - frame.Position.y) * pixelsPerUnit;
            Assert(Math.Abs(firstX - frame.PixelPitch * DsHudFrame.LeadPitches) < 0.001f &&
                   Math.Abs(firstY - frame.PixelPitch * DsHudFrame.AboveRowPitches) < 0.001f, "HUD moved away from its stable top-left anchor");
            Assert(new DsHudFrame(anchor, pitch, rightmost, viewport, 1f, 0.5f).HalfHeight > frame.HalfHeight,
                "Zoom-out did not widen framing");
        }
        var five = new DsHudFrame(anchor, 0.8f, anchor.x + 4 * 0.8f, viewport, 1f, 1f);
        var ten = new DsHudFrame(anchor, 0.8f, anchor.x + 9 * 0.8f, viewport, 1f, 1f);
        Assert(five.Position == ten.Position && five.HalfHeight == ten.HalfHeight,
            "Unlocking normal masks shrank or recentered the HUD");
        var repeated = new DsHudFrame(anchor, 0.8f, anchor.x + 4 * 0.8f, viewport, 1f, 1f);
        Assert(repeated.Position == five.Position && repeated.PixelPitch == five.PixelPitch,
            "Framing retained an expanded animation bound");
        var small = new DsHudFrame(anchor, 0.8f, anchor.x + 4 * 0.8f, viewport * 0.5f, 0.5f, 1f);
        Assert(Math.Abs(small.PixelPitch - 27.5f) < 0.001f, "HUD scaling did not follow the smaller canvas");

        var toolViewport = new Vector2(918, 220);
        var nativeAnchor = new Vector3(-2.13f * 0.85f, 0.19f * 0.85f, -2f);
        float nativePitch = 0.94f * 0.85f;
        float lastToolX = (3.11f + 2.4f) * 0.85f;
        foreach (int masks in new[] { 5, 10 })
        {
            float right = Math.Max(lastToolX, nativeAnchor.x + (masks - 1) * nativePitch);
            var withTools = new DsHudFrame(nativeAnchor, nativePitch, right, toolViewport, 1f, 1f);
            Assert(Math.Abs(withTools.PixelPitch - 55f) < 0.001f, "Tool icons reduced the approved health scale");
            float unitsToPixels = withTools.PixelPitch / nativePitch;
            for (int i = 0; i < 3; i++)
            {
                float x = (3.11f + i * 1.2f) * 0.85f;
                float y = -1.35f * 0.85f;
                float halfW = 1.265625f * 0.85f * 0.5f;
                float halfH = 1.328125f * 0.85f * 0.5f;
                foreach (float edgeX in new[] { x - halfW, x + halfW })
                foreach (float edgeY in new[] { y - halfH, y + halfH })
                {
                    float px = (edgeX - withTools.Position.x) * unitsToPixels + toolViewport.x * 0.5f;
                    float py = toolViewport.y * 0.5f - (edgeY - withTools.Position.y) * unitsToPixels;
                    Assert(px >= 0f && px <= toolViewport.x && py >= 0f && py <= toolViewport.y,
                        "A native tool/skill charge ring is clipped by the HUD texture");
                }
            }
        }
        Throws<ArgumentException>(() => new DsHudFrame(new Vector3(float.NaN, 0, 0), 1f, 10f, viewport, 1f, 1f));
        Throws<ArgumentOutOfRangeException>(() => new DsHudFrame(anchor, 0f, 10f, viewport, 1f, 1f));
        Throws<ArgumentOutOfRangeException>(() => new DsHudFrame(anchor, 1f, 10f, Vector2.zero, 1f, 1f));
        Throws<ArgumentOutOfRangeException>(() => new DsHudFrame(anchor, 1f, 10f, viewport, 0f, 1f));
        Throws<ArgumentOutOfRangeException>(() => new DsHudFrame(anchor, 1f, 10f, viewport, 1f, 0f));
    }

    static void ZoomSlider()
    {
        const float min = 0.25f, max = 6f;
        var slider = new DsZoomSlider(new Rect(1161, 12, DsZoomSlider.TrackWidth, 652), min, max);

        Assert(Math.Abs(slider.Position(1f) - 0.5f) < 1e-6f && slider.Zoom(0.5f) == 1f,
            "The framing the map opens at is not the middle of the slider");
        Assert(Math.Abs(slider.Zoom(0f) - min) < 1e-5f && Math.Abs(slider.Zoom(1f) - max) < 1e-4f,
            "The slider's ends are not the zoom limits");
        Assert(slider.Position(min * 0.5f) == 0f && slider.Position(max * 2f) == 1f &&
               slider.Position(0f) == 0.5f && slider.Position(float.NaN) == 0.5f,
            "An out-of-range zoom put the thumb off the track");
        float previous = 0f;
        for (int i = 0; i <= 100; i++)
        {
            float t = i / 100f, zoom = slider.Zoom(t);
            Assert(zoom > previous, "Zoom does not rise steadily up the slider");
            Assert(Math.Abs(slider.Position(zoom) - t) < 1e-4f, "Zoom and thumb position disagree");
            previous = zoom;
        }

        Rect thumb = slider.Thumb(1f);
        Assert(slider.Track.Contains(thumb.center) &&
               Math.Abs(thumb.center.y - slider.Track.center.y) <= 1f &&
               Math.Abs(thumb.center.x - slider.Track.center.x) <= 0.5f,
            "The thumb does not sit in the middle of the track at the default zoom");
        Assert(slider.Thumb(max).yMin >= slider.Track.yMin + DsZoomSlider.CapHeight &&
               slider.Thumb(min).yMax <= slider.Track.yMax - DsZoomSlider.CapHeight,
            "The thumb runs over the arrowheads");

        Assert(slider.Grab(thumb.center, 1f) && slider.Held, "The thumb could not be grabbed");
        Assert(slider.Drag(thumb.center) == 1f, "Touching the thumb changed the zoom");
        Assert(slider.Drag(thumb.center - new Vector2(0, 100)) > 1f, "Dragging up did not zoom in");
        Assert(slider.Drag(thumb.center + new Vector2(0, 100)) < 1f, "Dragging down did not zoom out");
        float zoomed = slider.Drag(thumb.center - new Vector2(0, 100));
        Assert(Math.Abs(slider.Thumb(zoomed).center.y - (thumb.center.y - 100)) <= 1f,
            "The thumb does not stay under the finger");
        Assert(Math.Abs(slider.Drag(new Vector2(thumb.center.x, -5000)) - max) < 1e-4f &&
               Math.Abs(slider.Drag(new Vector2(thumb.center.x, 5000)) - min) < 1e-5f,
            "Dragging past an end did not stop at the zoom limit");
        Assert(slider.Drag(thumb.center) == 1f, "Dragging back to the grab point did not restore the zoom");
        slider.Release();
        Assert(!slider.Held, "The slider stayed held after release");

        Vector2 track = new Vector2(slider.Hit.xMax - 1, slider.Track.yMin + 1);
        Assert(slider.Grab(track, 2f) && Math.Abs(slider.Drag(track) - 2f) < 1e-4f,
            "Grabbing the track away from the thumb jumped the zoom");
        Assert(slider.Drag(track - new Vector2(0, 50)) > 2f, "A drag from the track did not zoom");
        Assert(!slider.Grab(new Vector2(slider.Hit.xMin - 1, thumb.center.y), 1f) && !slider.Held,
            "A press beside the slider grabbed it");
        Assert(!slider.Grab(new Vector2(thumb.center.x, slider.Track.yMax + 1), 1f),
            "A press below the track grabbed the slider");
        Throws<ArgumentOutOfRangeException>(() => new DsZoomSlider(slider.Track, 1f, max));
        Throws<ArgumentOutOfRangeException>(() => new DsZoomSlider(slider.Track, min, 1f));
    }
}
