package dev.unative.shell;

// NativeGameActivity -- the window a recompiled native game runs in.
//
// A game whose own machine code was recompiled on the device (tools/x86-recomp,
// core/x86-recomp) has no engine to host: its build is one library, libgame.so,
// holding the program's lifted code and the runtime that stands in for the
// system it was written for. This activity gives that library a Surface and
// the user's input, and leaves everything else to it (see
// core/x86-recomp/android/host_android.cpp for the other side of each call).
//
// It shares GameActivity's conventions -- EXTRA_GAME names the game, one game
// per process, recorded in game-process.txt -- so the launcher treats both the
// same way. What the program is and where it runs is written by the build
// next to the library, in recomp-launch.txt:
//
//     exe=<the program's original executable, whose data the runtime maps>
//     cwd=<the directory the program starts in>
//     home=<its home directory, where its saves go>
//
// A port's own code may also draw a second screen (DualScreenPanel, core/dualscreen).

import android.app.Activity;
import android.os.Bundle;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowManager;
import android.widget.FrameLayout;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.InputStreamReader;
import java.util.HashMap;
import java.util.Map;

public class NativeGameActivity extends Activity implements SurfaceHolder.Callback
{
    static final String TAG = "UNativeGame";

    static native void nativeStart(String exe, String home, String cwd, String log, int screenW, int screenH);
    static native void nativeSurface(android.view.Surface surface, int w, int h);
    static native void nativePointer(int action, float x, float y, int button);
    static native void nativeKey(int keyCode, boolean down);
    static native void nativeFocus(boolean focused);

    private String gameId;
    private SurfaceView view;
    private DualScreenPanel panel;
    // The program's window is 16:9 until it says otherwise; the view keeps that shape.
    private int aspectW = 16, aspectH = 9;
    private int secondPointer = -1;

    // The game outlives its activity: a new one can start while the old one is
    // still being torn down, and the old one's surface can go after the new
    // one's has arrived. Only the surface the game draws into going away, and
    // only the newest activity's focus, reach the game.
    private static SurfaceHolder drawing;
    private static NativeGameActivity current;

    @Override protected void onCreate(Bundle state)
    {
        super.onCreate(state);
        gameId = getIntent() != null ? getIntent().getStringExtra(GameActivity.EXTRA_GAME) : null;
        // The id names a folder the library is loaded from: only a real game id.
        if (gameId == null || !gameId.matches("[a-z0-9][a-z0-9-]*")) { finish(); return; }
        claimProcess();
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        hideSystemUi();

        File internal = new File(getFilesDir(), "games/" + gameId);
        File external = new File(getExternalFilesDir(null), "games/" + gameId);
        File pkg = new File(internal, "pkg");
        Map<String, String> launch = readLaunch(new File(pkg, "recomp-launch.txt"));
        File lib = new File(pkg, "lib/arm64/libgame.so");
        if (launch == null || !lib.isFile())
        {
            android.util.Log.e(TAG, gameId + " is not built: " + lib);
            finish();
            return;
        }
        // What GameActivity gives a Unity game, for the libraries both kinds
        // share: core/steam reads $UNATIVE_GAME_FILES/achievements.
        try
        {
            android.system.Os.setenv(GameActivity.ENV_GAME, gameId, true);
            android.system.Os.setenv(GameActivity.ENV_GAME_FILES, internal.getAbsolutePath(), true);
        }
        catch (android.system.ErrnoException e)
        {
            android.util.Log.w(TAG, "could not set the game's environment", e);
        }
        System.load(lib.getAbsolutePath());
        current = this;

        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(0xff000000);
        view = new SurfaceView(this) {
            @Override protected void onMeasure(int wSpec, int hSpec)
            {
                int w = MeasureSpec.getSize(wSpec), h = MeasureSpec.getSize(hSpec);
                if ((long) w * aspectH > (long) h * aspectW) w = h * aspectW / aspectH;
                else h = w * aspectH / aspectW;
                setMeasuredDimension(w, h);
            }
        };
        view.getHolder().addCallback(this);
        view.setFocusable(true);
        view.setFocusableInTouchMode(true);
        view.setOnTouchListener((v, e) -> onPointer(e));
        view.setOnGenericMotionListener((v, e) -> onPointer(e));
        root.addView(view, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT,
            FrameLayout.LayoutParams.MATCH_PARENT, android.view.Gravity.CENTER));
        setContentView(root);
        view.requestFocus();

        String home = launch.containsKey("home") ? launch.get("home") : new File(external, "home").getAbsolutePath();
        nativeStart(launch.get("exe"), home, launch.get("cwd"), new File(external, "game.log").getAbsolutePath(),
            1280, 720);
        // The launcher's dual-screen switch, for games that have the feature: on unless it says off.
        Map<String, String> settings = readProperties(new File(external, "game-settings.txt"));
        if (settings == null || !"false".equals(settings.get("dualscreen_enabled"))) panel = new DualScreenPanel(this);
        achievements = AchievementPopup.start(this, internal);
    }

    // Null for a game with no Steam achievements. See AchievementPopup.
    private AchievementPopup achievements;

    private static Map<String, String> readLaunch(File f)
    {
        Map<String, String> m = readProperties(f);
        return m != null && m.containsKey("exe") && m.containsKey("cwd") ? m : null;
    }

    private static Map<String, String> readProperties(File f)
    {
        if (!f.isFile()) return null;
        Map<String, String> m = new HashMap<>();
        try (BufferedReader r = new BufferedReader(new InputStreamReader(new FileInputStream(f), "UTF-8")))
        {
            String line;
            while ((line = r.readLine()) != null)
            {
                int eq = line.indexOf('=');
                if (eq > 0) m.put(line.substring(0, eq).trim(), line.substring(eq + 1).trim());
            }
        }
        catch (Exception e) { return null; }
        return m;
    }

    private void claimProcess()
    {
        try (java.io.Writer w = new java.io.OutputStreamWriter(
                new java.io.FileOutputStream(new File(getApplicationContext().getFilesDir(), GameActivity.GAME_PROCESS)), "UTF-8"))
        {
            w.write(android.os.Process.myPid() + " " + gameId + "\n");
        }
        catch (Exception e) { android.util.Log.w(TAG, "could not record the game process: " + e); }
    }

    private void hideSystemUi()
    {
        getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN
            | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
            | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
            | View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
    }

    // ── input ───────────────────────────────────────────────────────────────
    //
    // A finger is the left mouse button. A second finger touching down while
    // the first is held is a right click where it lands (deselect, cancel).
    // A mouse is a mouse: its buttons, its hover, its wheel.

    private boolean onPointer(MotionEvent e)
    {
        boolean mouse = e.isFromSource(InputDevice.SOURCE_MOUSE);
        int action = e.getActionMasked();
        float x = e.getX(), y = e.getY();
        if (mouse)
        {
            switch (action)
            {
                case MotionEvent.ACTION_HOVER_MOVE:
                case MotionEvent.ACTION_MOVE: nativePointer(2, x, y, 0); return true;
                case MotionEvent.ACTION_BUTTON_PRESS: nativePointer(0, x, y, button(e.getActionButton())); return true;
                case MotionEvent.ACTION_BUTTON_RELEASE: nativePointer(1, x, y, button(e.getActionButton())); return true;
                case MotionEvent.ACTION_SCROLL:
                    float v = e.getAxisValue(MotionEvent.AXIS_VSCROLL);
                    if (v != 0) nativePointer(3, x, y, v > 0 ? 4 : 5);
                    return true;
                default: return true;
            }
        }
        switch (action)
        {
            case MotionEvent.ACTION_DOWN: nativePointer(0, x, y, 1); return true;
            case MotionEvent.ACTION_MOVE: nativePointer(2, e.getX(0), e.getY(0), 1); return true;
            case MotionEvent.ACTION_UP: nativePointer(1, x, y, 1); return true;
            case MotionEvent.ACTION_POINTER_DOWN:
            {
                int i = e.getActionIndex();
                secondPointer = e.getPointerId(i);
                nativePointer(0, e.getX(i), e.getY(i), 3);
                nativePointer(1, e.getX(i), e.getY(i), 3);
                return true;
            }
            case MotionEvent.ACTION_CANCEL: nativePointer(1, x, y, 1); return true;
            default: return true;
        }
    }

    private static int button(int androidButton)
    {
        switch (androidButton)
        {
            case MotionEvent.BUTTON_SECONDARY: return 3;
            case MotionEvent.BUTTON_TERTIARY: return 2;
            default: return 1;
        }
    }

    @Override public boolean dispatchKeyEvent(KeyEvent e)
    {
        int code = e.getKeyCode();
        if (code == KeyEvent.KEYCODE_VOLUME_UP || code == KeyEvent.KEYCODE_VOLUME_DOWN) return super.dispatchKeyEvent(e);
        if (e.getAction() == KeyEvent.ACTION_DOWN && e.getRepeatCount() == 0) nativeKey(code, true);
        else if (e.getAction() == KeyEvent.ACTION_UP) nativeKey(code, false);
        return true;
    }

    // ── the surface and the app's lifecycle ─────────────────────────────────

    @Override public void surfaceCreated(SurfaceHolder holder) {}

    @Override public void surfaceChanged(SurfaceHolder holder, int format, int w, int h)
    {
        drawing = holder;
        nativeSurface(holder.getSurface(), w, h);
    }

    @Override public void surfaceDestroyed(SurfaceHolder holder)
    {
        if (drawing != holder) return;
        drawing = null;
        nativeSurface(null, 0, 0);
    }

    @Override public void onWindowFocusChanged(boolean hasFocus)
    {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) hideSystemUi();
        if (view != null && current == this) nativeFocus(hasFocus);
    }

    @Override protected void onStart()
    {
        super.onStart();
        if (panel != null) panel.start();
    }

    @Override protected void onStop()
    {
        if (panel != null) panel.stop();
        super.onStop();
    }

    @Override protected void onDestroy()
    {
        if (achievements != null) achievements.stop();
        if (current == this) current = null;
        super.onDestroy();
    }
}
