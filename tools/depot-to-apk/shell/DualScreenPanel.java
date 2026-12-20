package dev.unative.shell;

// DualScreenPanel -- the second screen of a game that runs on a native engine.
//
// The other side is core/dualscreen (dualscreen.h has the model and the
// format). A port draws on the second screen in two layers: what the game's
// own engine renders, into this Presentation's SurfaceView, and above it a
// description of text, boxes and buttons that this class draws. Taps on
// buttons go back to the port by id; touches in pointer regions go to the
// game as pointer input, in the game's own coordinates, so the game's own UI
// drawn here can be used here.
//
// Shown on the device's presentation display, when it has one, from the
// first description on; dismissed when the game's activity stops. It never
// takes focus, so touching it leaves the game focused, and back on that
// display does not close it. Usable by any activity whose native library
// links core/dualscreen.

import android.app.Activity;
import android.app.Presentation;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.hardware.display.DisplayManager;
import android.os.Handler;
import android.os.Looper;
import android.view.Display;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowManager;
import android.widget.FrameLayout;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

public final class DualScreenPanel
{
    static native void nativeSetWanted(boolean wanted);
    static native byte[] nativeTake();
    static native void nativeTap(String id);
    static native void nativePointer(int action, float x, float y, int button);
    static native void nativeSurface(android.view.Surface surface);

    private final Activity activity;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private Presentation presentation;
    private PanelView view;
    private String last;
    private boolean running;
    // The second screen is the newest started panel's: an activity can be
    // recreated while the game runs, and the old one's stop, and its surface
    // going, can come after the new one has started.
    private static DualScreenPanel showing;
    private static SurfaceHolder drawing;
    private final Runnable poll = new Runnable()
    {
        @Override public void run()
        {
            if (!running || showing != DualScreenPanel.this) return;
            byte[] b = nativeTake();
            if (b != null) show(new String(b, StandardCharsets.UTF_8));
            handler.postDelayed(this, 50);
        }
    };

    public DualScreenPanel(Activity activity) { this.activity = activity; }

    /** From the activity's onStart: shows the second screen again, if it has been described. */
    public void start()
    {
        if (running || display() == null) return;
        running = true;
        showing = this;
        nativeSetWanted(true);
        if (last != null) show(last);
        handler.post(poll);
    }

    /** From the activity's onStop. */
    public void stop()
    {
        running = false;
        handler.removeCallbacks(poll);
        if (showing == this)
        {
            showing = null;
            nativeSetWanted(false);
        }
        if (presentation != null) presentation.dismiss();
        presentation = null;
        view = null;
    }

    private void show(String description)
    {
        last = description;
        if (presentation == null)
        {
            Display d = display();
            if (d == null) return;
            presentation = new Presentation(activity, d);
            presentation.setCancelable(false);
            presentation.getWindow().addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                | WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            FrameLayout root = new FrameLayout(presentation.getContext());
            root.setBackgroundColor(0xff000000);
            SurfaceView engine = new SurfaceView(presentation.getContext());
            engine.getHolder().addCallback(new SurfaceHolder.Callback()
            {
                @Override public void surfaceCreated(SurfaceHolder holder) {}
                @Override public void surfaceChanged(SurfaceHolder holder, int format, int w, int h)
                {
                    drawing = holder;
                    nativeSurface(holder.getSurface());
                }
                @Override public void surfaceDestroyed(SurfaceHolder holder)
                {
                    if (drawing != holder) return;
                    drawing = null;
                    nativeSurface(null);
                }
            });
            view = new PanelView(presentation.getContext());
            FrameLayout.LayoutParams fill = new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT);
            root.addView(engine, fill);
            root.addView(view, new FrameLayout.LayoutParams(fill));
            presentation.setContentView(root);
            try { presentation.show(); }
            catch (WindowManager.InvalidDisplayException e)
            {
                android.util.Log.w(NativeGameActivity.TAG, "cannot show the second screen: " + e);
                presentation = null;
                view = null;
                return;
            }
            root.setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
        }
        view.set(description);
    }

    private Display display()
    {
        DisplayManager dm = activity.getSystemService(DisplayManager.class);
        if (dm == null) return null;
        int own = activity.getWindowManager().getDefaultDisplay().getDisplayId();
        for (Display d : dm.getDisplays(DisplayManager.DISPLAY_CATEGORY_PRESENTATION))
            if (d.getDisplayId() != own) return d;
        return null;
    }

    // Draws a description, scaled to fit and centred (core/dualscreen's ds_fit
    // is the same rule), over what the engine drew; routes touches.
    private static final class PanelView extends View
    {
        private static final class Op
        {
            char kind;
            float x, y, w, h, size, stroke, gx, gy, gw, gh;
            int color, color2;
            char align;
            String id, text;
        }

        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private List<Op> ops = new ArrayList<>();
        private float panelW = 1, panelH = 1;
        private int background = 0xff000000;
        private float scale = 1, originX, originY;
        private String pressed;   // the button a touch went down on
        private Op forwarding;    // the pointer region a touch went down in

        PanelView(android.content.Context context) { super(context); }

        void set(String description)
        {
            List<Op> parsed = new ArrayList<>();
            for (String line : description.split("\n"))
            {
                try
                {
                    Op o = parse(line);
                    if (o != null) parsed.add(o);
                }
                catch (RuntimeException e) { /* a malformed line is skipped */ }
            }
            ops = parsed;
            invalidate();
        }

        private Op parse(String line)
        {
            String[] p;
            Op o = new Op();
            if (line.startsWith("panel "))
            {
                p = line.split(" ");
                panelW = Math.max(1, Float.parseFloat(p[1]));
                panelH = Math.max(1, Float.parseFloat(p[2]));
                background = color(p[3]);
                return null;
            }
            else if (line.startsWith("rect ") || line.startsWith("frame "))
            {
                p = line.split(" ");
                o.kind = p[0].charAt(0);
                o.x = Float.parseFloat(p[1]); o.y = Float.parseFloat(p[2]);
                o.w = Float.parseFloat(p[3]); o.h = Float.parseFloat(p[4]);
                o.color = color(p[5]);
                if (o.kind == 'f') o.stroke = Float.parseFloat(p[6]);
            }
            else if (line.startsWith("text "))
            {
                p = line.split(" ", 7);
                o.kind = 't';
                o.x = Float.parseFloat(p[1]); o.y = Float.parseFloat(p[2]);
                o.size = Float.parseFloat(p[3]);
                o.color = color(p[4]);
                o.align = p[5].charAt(0);
                o.text = p.length > 6 ? p[6] : "";
            }
            else if (line.startsWith("button "))
            {
                p = line.split(" ", 10);
                o.kind = 'b';
                o.id = p[1];
                o.x = Float.parseFloat(p[2]); o.y = Float.parseFloat(p[3]);
                o.w = Float.parseFloat(p[4]); o.h = Float.parseFloat(p[5]);
                o.color = color(p[6]);
                o.color2 = color(p[7]);
                o.size = Float.parseFloat(p[8]);
                o.text = p.length > 9 ? p[9] : "";
            }
            else if (line.startsWith("pointer "))
            {
                p = line.split(" ");
                o.kind = 'p';
                o.x = Float.parseFloat(p[1]); o.y = Float.parseFloat(p[2]);
                o.w = Float.parseFloat(p[3]); o.h = Float.parseFloat(p[4]);
                o.gx = Float.parseFloat(p[5]); o.gy = Float.parseFloat(p[6]);
                o.gw = Float.parseFloat(p[7]); o.gh = Float.parseFloat(p[8]);
                if (o.w <= 0 || o.h <= 0) return null;
            }
            else return null;
            return o;
        }

        private static int color(String s) { return (int) Long.parseLong(s.substring(1), 16); }

        @Override protected void onDraw(Canvas c)
        {
            scale = Math.min(getWidth() / panelW, getHeight() / panelH);
            originX = (getWidth() - panelW * scale) / 2;
            originY = (getHeight() - panelH * scale) / 2;
            // A transparent background leaves what the engine drew showing.
            if ((background >>> 24) != 0) c.drawColor(0xff000000);
            c.save();
            c.translate(originX, originY);
            c.scale(scale, scale);
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(background);
            if ((background >>> 24) != 0) c.drawRect(0, 0, panelW, panelH, paint);
            for (Op o : ops)
            {
                switch (o.kind)
                {
                    case 'r':
                        paint.setStyle(Paint.Style.FILL);
                        paint.setColor(o.color);
                        c.drawRect(o.x, o.y, o.x + o.w, o.y + o.h, paint);
                        break;
                    case 'f':
                        paint.setStyle(Paint.Style.STROKE);
                        paint.setStrokeWidth(o.stroke);
                        paint.setColor(o.color);
                        c.drawRect(o.x, o.y, o.x + o.w, o.y + o.h, paint);
                        break;
                    case 't':
                        drawText(c, o.text, o.x, o.y, o.size, o.color, o.align);
                        break;
                    case 'b':
                        paint.setStyle(Paint.Style.FILL);
                        paint.setColor(o.color);
                        c.drawRoundRect(o.x, o.y, o.x + o.w, o.y + o.h, 6, 6, paint);
                        if (o.id.equals(pressed))
                        {
                            paint.setColor(0x55ffffff);
                            c.drawRoundRect(o.x, o.y, o.x + o.w, o.y + o.h, 6, 6, paint);
                        }
                        drawText(c, o.text, o.x + o.w / 2, o.y + o.h / 2 + o.size * 0.35f, o.size, o.color2, 'c');
                        break;
                }
            }
            c.restore();
        }

        private void drawText(Canvas c, String text, float x, float y, float size, int color, char align)
        {
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(color);
            paint.setTextSize(size);
            paint.setTextAlign(align == 'c' ? Paint.Align.CENTER : align == 'r' ? Paint.Align.RIGHT : Paint.Align.LEFT);
            c.drawText(text, x, y, paint);
        }

        private Op find(char kind, float x, float y)
        {
            for (int i = ops.size() - 1; i >= 0; i--)
            {
                Op o = ops.get(i);
                if (o.kind == kind && x >= o.x && x < o.x + o.w && y >= o.y && y < o.y + o.h) return o;
            }
            return null;
        }

        private String hit(float x, float y)
        {
            Op o = find('b', x, y);
            return o != null ? o.id : null;
        }

        /** A touch at panel (x, y) to the game, at the same place of the region's game rectangle. */
        private static void forward(Op r, int action, float x, float y, int button)
        {
            float fx = Math.max(0, Math.min(1, (x - r.x) / r.w)), fy = Math.max(0, Math.min(1, (y - r.y) / r.h));
            nativePointer(action, r.gx + fx * r.gw, r.gy + fy * r.gh, button);
        }

        @Override public boolean onTouchEvent(MotionEvent e)
        {
            float x = (e.getX() - originX) / scale, y = (e.getY() - originY) / scale;
            switch (e.getActionMasked())
            {
                case MotionEvent.ACTION_DOWN:
                    pressed = hit(x, y);
                    forwarding = pressed == null ? find('p', x, y) : null;
                    if (forwarding != null) forward(forwarding, 0, x, y, 1);
                    invalidate();
                    break;
                case MotionEvent.ACTION_MOVE:
                    if (forwarding != null) forward(forwarding, 2, x, y, 0);
                    else if (pressed != null && !pressed.equals(hit(x, y))) { pressed = null; invalidate(); }
                    break;
                case MotionEvent.ACTION_POINTER_DOWN:
                    // A second finger is a right click where it lands (deselect, cancel).
                    if (forwarding != null)
                    {
                        int i = e.getActionIndex();
                        float px = (e.getX(i) - originX) / scale, py = (e.getY(i) - originY) / scale;
                        forward(forwarding, 0, px, py, 3);
                        forward(forwarding, 1, px, py, 3);
                    }
                    break;
                case MotionEvent.ACTION_UP:
                    if (forwarding != null) forward(forwarding, 1, x, y, 1);
                    else if (pressed != null && pressed.equals(hit(x, y))) nativeTap(pressed);
                    pressed = null;
                    forwarding = null;
                    invalidate();
                    break;
                case MotionEvent.ACTION_CANCEL:
                    if (forwarding != null) forward(forwarding, 1, x, y, 1);
                    pressed = null;
                    forwarding = null;
                    invalidate();
                    break;
            }
            return true;
        }
    }
}
