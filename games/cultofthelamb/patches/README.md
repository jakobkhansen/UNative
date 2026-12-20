# Cult of the Lamb patches

Cult of the Lamb's own game code: everything the Android build adds to the game
that is about this game. It is compiled on the device together with the core
modules `game.json` names (`base`, `perf`) into `CotlAndroid.Runtime.dll` -- see
`core/unity/patches/README.md` for how, for the entry-point rules, and for `check.ps1`
and `test.ps1`.

```sh
pwsh tools/unity/patches/check.ps1 -Game cultofthelamb   # needs ../cultofthelamb-install-macos (game.json dev.depot)
pwsh tools/unity/patches/test.ps1 -Game cultofthelamb
```

The game is a Unity 2022.3 build, so both scripts compile against
`%USERPROFILE%\.cache\unative\unity-player-2022.3.62f2` when it has been
fetched.

The assembly keeps the name `CotlAndroid.Runtime` and the `CotlAndroid`
namespace: the IL patches (`games/cultofthelamb/il-patches`, applied by
bundle-surgery's `patch-game` in the `il-patches` step) insert calls into it by
those names. Renaming a type or method they call breaks the port.

## What is here

| | |
| --- | --- |
| `Boot` | the one entry point (`entrypoints.json`): caps Unity's job workers at two and makes the hidden host object for the rest |
| `ScreenKeeper` | keeps the window landscape, vSync off, and the frame rate at the game's own setting (30/60/unlimited) |
| `Resolutions` | the resolution list the game's settings offer, sized to the device's screen; replaces `Screen.resolutions` in `ScreenUtilities.GetAvailableResolutions` |
| `StreamingAssets` | the depot's `StreamingAssets` folder (from `content-path.txt`), for FMOD banks and the videos; `Guard.Report` logs the exception the settings menu's cancel path now catches |
| `Intro` | `skip_intro`: `LoadMainMenu` asks it whether to go straight to the title screen |
| `PerformanceMode` | `performance_mode`: no camera depth texture, the game's own `_PERFORMANCE_MODE` shader variants, and outlines without depth testing |
| `DispatchIdle` | lets the game's Spine `DispatchThread` sleep when idle instead of spinning on `Thread.Yield` |
| `TranslucentBlur` | skips the full-frame UI blur on frames where no blurred panel is visible |
| `ControllerMappings` | Xbox Select/View on Android, fixed in Rewired's fallback map once button 11 is seen on that pad |
| `InputDiagnostics` | opt-in: create `input-diagnostics` in the external files directory to log pad keys and Rewired maps as `CotlInput` |
| `GraphicsDiagnostics` | opt-in: create `graphics-diagnostics` to drive the live graphics probe through `graphics-command.txt` / `graphics-result.txt` |

The performance overlay is core's `perf` module (`perf_overlay`,
`perf_overlay_mode`, `perf_log`), and the settings are read through core's
`UNative.Settings` from the launcher's `game-settings.txt`.

## Settings

| key | read by | when absent |
| --- | --- | --- |
| `skip_intro` | `Intro.Skip` | off |
| `performance_mode` | `PerformanceMode.AttachIfEnabled` | off (the launcher's own default is on) |
| `perf_overlay`, `perf_overlay_mode`, `perf_log` | core `PerfOverlay` | off |
| `direct_present` | core `FrameDeadlineHint` | on |

## Notes

**DispatchIdle.** The game's Spine updates run on `DispatchThread`
(`DOGames.Threading.dll`), which spun on `Thread.Yield` while idle. On Android
that thread always looks fully busy, so the scheduler gives it the prime core
and the Unity main thread runs on a slower one: about 93 fps instead of 120 at
720p. `patch-game` makes the idle loop wait on `DispatchIdle` and `Dispatch`
wake it.

**TranslucentBlur.** The camera's `TranslucentImageSource` blurs the whole frame
for UI panels with a blurred background, even when no such panel is visible
(about 0.6 ms of GPU time per frame at 1080p). `patch-game` makes each
`TranslucentImage` report itself from `LateUpdate` only when it would actually
render (color, CanvasRenderer alpha, culling and canvas state). The source skips
the blur, and is then disabled, after a frame with no such panel.

**Job workers.** The game's jobs are small, and five workers mostly spun waiting
for work: 258% versus 236% process CPU at the same frame rate.

**Performance mode.** It deliberately does not turn on the game's own
`GameSettings.PerformanceMode`: in desktop builds its lighting-decal
registration is stubbed out and its grab shader map is missing, so enabling it
removes the lights, and it also changes content such as weed placement. The
interaction outline (UnityFx.Outline) binds the camera's depth texture for its
mask when depth testing is on; `patch-game` routes
`OutlineRenderer.RenderObjectClear`'s flags through
`PerformanceMode.OutlineFlags`, which clears depth testing in performance mode,
so the depth texture can stay off.

**ControllerMappings** only acts after observing Unity joystick button 11 on that
controller, and adjusts Rewired's hardware fallback map, not the game's actions,
so custom layouts still apply. Other profiles, platforms and compound bindings
are left alone.

## Tests

`tests/` is never compiled into the game. `test.ps1` runs its python tests:
`test_controller_mappings.py` (the Select repair against synthetic Rewired
types) and `test_launcher_settings.py` (core's settings reader against what the
launcher writes for this game). Directly:

```sh
python -m unittest discover -s games/cultofthelamb/patches/tests -p "test_*.py"
```
