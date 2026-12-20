# core/dualscreen -- a second screen for games on a native engine

Unity games draw their second screen with Unity (`core/unity/patches/dualscreen`).
A game that runs natively -- recompiled from its own machine code
(`core/x64-recomp`), or any other engine that renders with EGL -- gets it from
here. Nothing in this folder knows which engine, CPU or game it serves.

## What a port gets

The shell's `DualScreenPanel` (`tools/depot-to-apk/shell/DualScreenPanel.java`)
puts a Presentation on the device's secondary display, when it has one and
the launcher's dual-screen switch (`dualscreen_enabled` in
`game-settings.txt`) is not off. A port fills it in two layers:

1. **What the game draws there itself.** Between `ds_render_begin` and
   `ds_render_end` the second screen is the current EGL surface of the calling
   thread's context. The game's own render functions, called then, draw on it
   with the game's own textures, shaders and fonts. This is how a port shows
   game art: nothing is extracted, and it is live (damage, animation, state).
2. **A description above it**, in a few primitives the shell draws itself
   (text, boxes, buttons). Taps on buttons come back to the port by id
   (`ds_next_tap`). Touches in `pointer` regions go to the game as pointer
   input in the game's own coordinates, so the game's own UI drawn on the
   second screen can be used there.

The description format and the C API are in `dualscreen.h`. `DsPanel` builds
a description; `ds_fit` says where the shell puts it on a screen of a given
size, so what the game draws and what the shell draws line up.

## What an engine provides

- **Rendering:** nothing. `ds_render_begin` takes the display and context
  current on the calling thread and makes a window surface for the second
  screen with the context's own config. It saves and restores the GL state it
  touches, and never blocks the game's frame on the second screen's vsync.
- **Input:** a `DsPointerSink`, registered with `ds_set_pointer_sink`, that
  delivers pointer actions in the game's coordinates the way the engine's
  input arrives (`core/x64-recomp/android/host_android.cpp` queues them as X11
  events, a frame apart like its own touches).
- **Build:** compile `dualscreen.cpp` into the game's native library (it holds
  the JNI functions for `DualScreenPanel`) and link `-landroid -lEGL -lGLESv3`.

## What a port does

The port's own code (in `games/<id>/`) hooks a function the game runs every
frame, reads the game's state, publishes a description a few times a second,
acts on taps through the game's own functions, and -- for game art -- calls
the game's render functions between `ds_render_begin` and `ds_render_end`
with the game's viewport and projection pointed at what it wants to show.
The native games in `games/` with a `recomp/` folder are worked examples
(`games/README.md`, Native games).

## Notes

- The Presentation never takes focus (touching it leaves the game focused)
  and back on its display does not close it.
- The game outlives its activity. When the activity comes back, or a new one
  starts while the old one is still closing, the newest one owns the second
  screen and gets the current description again, so a port publishes only
  when something changes (`ds_publish` drops a description identical to the
  last).
- On the AYN Thor the device's own dual-screen menu
  (`com.odin.dualscreen.assistant`, opened with the dual-screen button) is an
  overlay above every app window on the bottom screen; it closes with that
  button or back.
