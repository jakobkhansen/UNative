package dev.unitynative.shell;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.res.Configuration;
import android.os.Bundle;
import android.util.Log;
import android.view.InputDevice;
import android.view.InputEvent;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.Window;

import java.lang.reflect.Constructor;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;

import com.unity3d.player.IUnityPlayerLifecycleEvents;
import com.unity3d.player.UnityPlayer;

// Hosts the Unity player in an Activity.
//
// Unity ships an activity that does this, as a .java file in the Android
// player module, and the build used to compile it. That is Unity's code, and
// compiling it put it in our dex -- so the APK carried Unity-authored classes.
// The whole point of this port is that it ships nothing Unity-made: the engine,
// the player classes and the game are all fetched or built on the device from
// the user's own copy. So the activity is ours, written against the player's
// public API rather than derived from theirs.
//
// The API is small and entirely public: construct the player with a Context
// and a lifecycle-events callback, hand its view to setContentView, and
// forward the Activity lifecycle to the matching player methods.
//
// One APK, several engines. Each game runs with the player classes of its own
// Unity version (UnityDex injects that game's dexed classes.jar), and this
// class is compiled once, against Unity 6's. The two player APIs differ:
//
//   Unity 6000.0   abstract UnityPlayer; construct UnityPlayerForActivityOrService,
//                  whose getFrameLayout() is the content view. Memory pressure
//                  goes to onTrimMemory(MemoryUsage); permissionResponse exists.
//   Unity 2022.3   UnityPlayer IS the FrameLayout and is constructed directly.
//                  Memory pressure goes to lowMemory(); no permissionResponse.
//
// So the field is typed UnityPlayer, which both have, and calls go straight to
// it only for the methods both declare on UnityPlayer with the same signature
// (destroy, onStart, onStop, onPause, onResume, newIntent, configurationChanged,
// windowFocusChanged, injectEvent(InputEvent)). Everything else is looked up
// by reflection, once, in onCreate. A direct call to a method or class that
// only one engine has would link fine here and die at runtime on the other.
//
// Two details are not free choices:
//
//   - The field must be called mUnityPlayer. The engine's native side looks it
//     up on the activity by name, and Unity's own source carries a comment
//     saying as much. Renaming it compiles perfectly and fails at runtime.
//
//   - com.unity3d.player.* is not in this APK. These types resolve at runtime
//     from the dex the app builds on the device out of the player module it
//     downloads (see UnityNativeApp and UnityDex). They are on the compile
//     classpath here and nowhere in the shipped dex, which is exactly the
//     distinction that matters.
public class PlayerActivity extends Activity implements IUnityPlayerLifecycleEvents
{
    private static final String TAG = "UnityNativePlayer";
    private static final String INPUT_TAG = "UnityNativeInput";

    // Name fixed by the engine's native code. Do not rename.
    protected UnityPlayer mUnityPlayer;
    private Engine engine;
    private View playerView;
    private SecondaryDisplay secondaryDisplay;

    // Opt-in, per game: an empty file named input-diagnostics in the game's
    // external directory logs every key event the activity sees under
    // UnityNativeInput, which is how a "button X does nothing" report on
    // hardware nobody here owns gets an answer. Off, it costs one boolean test.
    private static final String INPUT_DIAGNOSTICS = "input-diagnostics";
    private boolean inputDiagnostics;

    @Override protected void onCreate(Bundle savedInstanceState)
    {
        // What both engines' own activities do. The theme already has no
        // title bar, so this only makes sure of it.
        requestWindowFeature(Window.FEATURE_NO_TITLE);
        super.onCreate(savedInstanceState);
        java.io.File external = getExternalFilesDir(null);
        inputDiagnostics = external != null && new java.io.File(external, INPUT_DIAGNOSTICS).isFile();
        if (inputDiagnostics) Log.i(INPUT_TAG, "input diagnostics on (" + external + "/" + INPUT_DIAGNOSTICS + ")");
        // Constructing the player is what starts the engine: it loads the
        // native libraries and brings up the render surface. Everything that
        // has to be in place first -- the staged libraries, the data package --
        // is done by GameActivity before it calls up into here.
        secondaryDisplay = new SecondaryDisplay(this);
        engine = Engine.bind(PlayerActivity.class.getClassLoader());
        Log.i(TAG, "player: " + engine.player.getName());
        mUnityPlayer = engine.create(this);
        playerView = engine.view(mUnityPlayer);
        setContentView(playerView);
        playerView.requestFocus();
    }

    /**
     * The parts of the player API that differ between engines, resolved once
     * against whichever player classes this process was given.
     */
    static final class Engine
    {
        // Unity 6's player; absent from 2022.3, which constructs UnityPlayer itself.
        static final String PLAYER_6000 = "com.unity3d.player.UnityPlayerForActivityOrService";

        final Class<?> player;
        final Constructor<?> constructor;    // (Context, IUnityPlayerLifecycleEvents), both
        final Method frameLayout;            // 6000.0: getFrameLayout(); 2022.3 is its own view
        final Method lowMemory;              // 2022.3: lowMemory()
        final Class<?> memoryUsage;          // 6000.0: UnityPlayerForActivityOrService$MemoryUsage
        final Method trimMemory;             // 6000.0: onTrimMemory(MemoryUsage)
        final Method permissionResponse;     // 6000.0: permissionResponse(Activity, int, String[], int[])

        private Engine(ClassLoader loader) throws ReflectiveOperationException
        {
            Class<?> type;
            try { type = Class.forName(PLAYER_6000, false, loader); }
            catch (ClassNotFoundException e) { type = UnityPlayer.class; }
            player = type;
            constructor = type.getConstructor(Context.class, IUnityPlayerLifecycleEvents.class);
            frameLayout = View.class.isAssignableFrom(type) ? null : type.getMethod("getFrameLayout");
            lowMemory = method(type, "lowMemory");
            permissionResponse = method(type, "permissionResponse",
                Activity.class, int.class, String[].class, int[].class);
            Class<?> usage;
            try { usage = Class.forName(PLAYER_6000 + "$MemoryUsage", false, loader); }
            catch (ClassNotFoundException e) { usage = null; }
            memoryUsage = usage;
            trimMemory = usage == null ? null : method(type, "onTrimMemory", usage);
        }

        static Engine bind(ClassLoader loader)
        {
            try { return new Engine(loader); }
            catch (ReflectiveOperationException e)
            {
                throw new IllegalStateException("the player classes have neither engine's API", e);
            }
        }

        private static Method method(Class<?> type, String name, Class<?>... args)
        {
            try { return type.getMethod(name, args); }
            catch (NoSuchMethodException e) { return null; }
        }

        <T extends Context & IUnityPlayerLifecycleEvents> UnityPlayer create(T host)
        {
            return (UnityPlayer) invoke(constructor, null, host, host);
        }

        // Cast through Object: compiled against Unity 6, UnityPlayer is not a
        // View at all, while 2022.3's is the FrameLayout itself.
        View view(UnityPlayer p)
        {
            Object self = p;
            return frameLayout == null ? (View) self : (View) invoke(frameLayout, p);
        }

        @SuppressWarnings({"unchecked", "rawtypes"})
        Object usage(String name)
        {
            return Enum.valueOf((Class<? extends Enum>) memoryUsage, name);
        }

        // The engine's own exceptions, unwrapped so a crash names them.
        static Object invoke(java.lang.reflect.Executable m, Object target, Object... args)
        {
            try
            {
                return m instanceof Constructor
                    ? ((Constructor<?>) m).newInstance(args)
                    : ((Method) m).invoke(target, args);
            }
            catch (InvocationTargetException e)
            {
                Throwable cause = e.getCause();
                if (cause instanceof RuntimeException) throw (RuntimeException) cause;
                if (cause instanceof Error) throw (Error) cause;
                throw new IllegalStateException(m.getName() + " failed", cause);
            }
            catch (ReflectiveOperationException e)
            {
                throw new IllegalStateException(m.getName() + " not callable", e);
            }
        }
    }

    private void call(Method m, Object... args)
    {
        if (m != null && mUnityPlayer != null) Engine.invoke(m, mUnityPlayer, args);
    }

    @Override protected void onDestroy()
    {
        // Before super: the player tears down the native side, and the
        // Activity is still fully alive for that.
        if (secondaryDisplay != null) secondaryDisplay.onDestroy();
        if (mUnityPlayer != null) mUnityPlayer.destroy();
        super.onDestroy();
    }

    @Override protected void onStart()
    {
        super.onStart();
        if (secondaryDisplay != null) secondaryDisplay.onStart();
        if (mUnityPlayer != null) mUnityPlayer.onStart();
    }

    @Override protected void onStop()
    {
        if (secondaryDisplay != null) secondaryDisplay.onStop();
        super.onStop();
        if (mUnityPlayer != null) mUnityPlayer.onStop();
    }

    // Called by the dual-screen patch through JNI, from Unity's thread.
    public void setSecondaryDisplayEnabled(boolean enabled)
    {
        secondaryDisplay.setEnabled(enabled);
    }

    public double[] pollSecondaryDisplayTouches()
    {
        return secondaryDisplay.poll();
    }

    @Override protected void onResume()
    {
        super.onResume();
        if (mUnityPlayer != null) mUnityPlayer.onResume();
    }

    @Override protected void onPause()
    {
        super.onPause();
        if (mUnityPlayer != null) mUnityPlayer.onPause();
    }

    // Memory pressure, mapped the way each engine's own activity maps it.
    @Override public void onLowMemory()
    {
        super.onLowMemory();
        if (engine == null) return;
        if (engine.trimMemory != null) call(engine.trimMemory, engine.usage("Critical"));
        else call(engine.lowMemory);
    }

    @Override public void onTrimMemory(int level)
    {
        super.onTrimMemory(level);
        if (engine == null) return;
        if (engine.trimMemory != null)
        {
            String name = level == TRIM_MEMORY_RUNNING_MODERATE ? "Medium"
                : level == TRIM_MEMORY_RUNNING_LOW ? "High"
                : level == TRIM_MEMORY_RUNNING_CRITICAL ? "Critical" : null;
            if (name != null) call(engine.trimMemory, engine.usage(name));
        }
        else if (level == TRIM_MEMORY_RUNNING_CRITICAL) call(engine.lowMemory);
    }

    @Override protected void onNewIntent(Intent intent)
    {
        super.onNewIntent(intent);
        // The player reads the launch intent back off the activity, so this
        // has to be the current one before it is told about the change.
        setIntent(intent);
        if (mUnityPlayer != null) mUnityPlayer.newIntent(intent);
    }

    @Override public void onConfigurationChanged(Configuration newConfig)
    {
        super.onConfigurationChanged(newConfig);
        if (mUnityPlayer != null) mUnityPlayer.configurationChanged(newConfig);
    }

    @Override public void onWindowFocusChanged(boolean hasFocus)
    {
        super.onWindowFocusChanged(hasFocus);
        if (mUnityPlayer != null) mUnityPlayer.windowFocusChanged(hasFocus);
    }

    @Override public void onRequestPermissionsResult(
        int requestCode, String[] permissions, int[] grantResults)
    {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        // 6000.0 only: 2022.3 has no permissionResponse and collects its own results.
        if (engine != null) call(engine.permissionResponse, this, requestCode, permissions, grantResults);
    }

    // Input. The render surface receives most events on its own, but events
    // that arrive at the Activity instead have to be handed over explicitly --
    // gamepad buttons and sticks in particular, which is the difference
    // between a controller working and appearing dead.

    // A controller's key repeats never reach the player (issue #17).
    //
    // Android repeats a held key: 400 ms after the press, then every 50 ms, a
    // fresh ACTION_DOWN stamped with the moment it was generated. Nothing here
    // wants them -- the game only asks whether a button is held, and InControl
    // makes its own repeats for menus -- and they do real harm. Unity's Input
    // System drops any pad event older than the last one it applied, and a
    // repeat generated just before the button is let go can reach it first
    // and look newer. The release is then thrown away: the button reads held
    // until the pad next reports anything, a tap turns into a charge slash,
    // and the next press is swallowed because the button is "already down".
    // On an AYN Thor, 15 of 42 releases timed just after a repeat stuck, and
    // none of those timed between repeats.
    //
    // Here rather than in onKeyDown: this sees every key event for the window,
    // including the ones the render surface takes on its own and the ones
    // SecondaryDisplay forwards from the second screen. Keyboards keep theirs.
    //
    // ACTION_MULTIPLE (a batch of repeats, or a string of characters from an
    // IME) has no onKey* callback to arrive through, so it goes to the player
    // here, as both engines' own activities do.
    @Override public boolean dispatchKeyEvent(KeyEvent event)
    {
        if (isControllerRepeat(event.getAction(), event.getRepeatCount(), event.getSource(), event.getKeyCode()))
        {
            if (inputDiagnostics) logKey("dropped repeat", event);
            return true;
        }
        if (event.getAction() == KeyEvent.ACTION_MULTIPLE)
        {
            boolean handled = injected(event);
            if (inputDiagnostics) logKey(handled ? "multiple -> player" : "multiple ignored", event);
            return handled;
        }
        boolean handled = super.dispatchKeyEvent(event);
        if (inputDiagnostics) logKey(handled ? "handled" : "unhandled", event);
        return handled;
    }

    private static void logKey(String what, KeyEvent event)
    {
        Log.i(INPUT_TAG, what + ": key=" + KeyEvent.keyCodeToString(event.getKeyCode())
            + " action=" + event.getAction() + " repeat=" + event.getRepeatCount()
            + " device=" + event.getDeviceId() + " source=0x" + Integer.toHexString(event.getSource())
            + " t=" + event.getEventTime());
    }

    static boolean isControllerRepeat(int action, int repeatCount, int source, int keyCode)
    {
        if (action != KeyEvent.ACTION_DOWN || repeatCount == 0) return false;
        boolean controller =
            (source & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
            (source & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
        boolean gamepadButton =
            (keyCode >= KeyEvent.KEYCODE_BUTTON_A && keyCode <= KeyEvent.KEYCODE_BUTTON_MODE) ||
            (keyCode >= KeyEvent.KEYCODE_BUTTON_1 && keyCode <= KeyEvent.KEYCODE_BUTTON_16);
        return controller || gamepadButton;
    }

    @Override public boolean onKeyDown(int keyCode, KeyEvent event)
    {
        return injected(event) || super.onKeyDown(keyCode, event);
    }

    @Override public boolean onKeyUp(int keyCode, KeyEvent event)
    {
        return injected(event) || super.onKeyUp(keyCode, event);
    }

    @Override public boolean onGenericMotionEvent(MotionEvent event)
    {
        return injected(event) || super.onGenericMotionEvent(event);
    }

    @Override public boolean onTouchEvent(MotionEvent event)
    {
        return injected(event) || super.onTouchEvent(event);
    }

    // injectEvent(InputEvent) is on UnityPlayer in both engines; in 2022.3 it
    // is exactly what the player's own onKeyDown/onKeyUp do.
    private boolean injected(InputEvent event)
    {
        return mUnityPlayer != null && mUnityPlayer.injectEvent(event);
    }

    // IUnityPlayerLifecycleEvents. The engine calls these when it unloads or
    // quits itself, which is not the same as the Activity being destroyed.
    @Override public void onUnityPlayerUnloaded()
    {
        // Unloaded but not finished: the process stays, so drop to the
        // background rather than leaving a blank window in front of the user.
        moveTaskToBack(true);
    }

    @Override public void onUnityPlayerQuitted()
    {
        // The engine has finished shutting down. Nothing to add: the process
        // is on its way out and the Activity teardown is already running.
    }
}
