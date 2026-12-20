# Silksong patches

Silksong's own game code: everything the Android build adds to Hollow Knight:
Silksong that is about Silksong. It is compiled on the device together with
the core modules `game.json` names (`base`, `perf`, `inputsystem`,
`dualscreen`) into `SilksongPatches.dll` -- see `core/unity/patches/README.md` for
how, for the entry-point rules, and for `check.ps1` and `test.ps1`.

```sh
pwsh tools/unity/patches/check.ps1 -Game silksong   # needs ../silksong-install, or UNATIVE_DEPOT / -Depot
pwsh tools/unity/patches/test.ps1 -Game silksong
```

Use the Linux depot: its shaders are precompiled to Vulkan SPIR-V, which is
what the Android build needs.

## What is here

| | |
| --- | --- |
| `ResolutionConfigurator` | the resolution the player chose, remembered across launches; shape matched to the window; landscape only |
| `AspectGate` | fill screens the game letterboxes — foldables, 4:3 — when switched on |
| `IntroSkipper` | optionally skip the studio logos and opening quote |
| `TrapProbe` | live on-device diagnosis for stuck props; off unless asked for |
| `AndroidRumble` | vibration: the game mixes it, Android never played it |
| `GamepadCommandAlias` | pause and inventory on PlayStation/Xbox pads, whose middle buttons the game never bound (InControl) |
| `InputProbe` | live on-device diagnosis for dropped inputs (InControl); off unless asked for |
| `InventoryTouchInput` | touch control for the game's own inventory |
| `dualscreen/` | the second screen's Silksong half — see below |

`GamepadCommandAlias` and `InputProbe` read the pad through InControl, which is
the game's own input layer, so they live here rather than in the core
`inputsystem` module beside `TapLatch`, `TriggerClick` and `PadEventOrder`.

## The second screen

The framework -- presentation, touch, layout, shell, widgets, cursor -- is the
core `dualscreen` module. What is here is Silksong's half:

| | |
| --- | --- |
| `DualScreenV2` | the entry point and lifetime: whether it runs, bringup, hot-plug, font retry, idle; registers `DsSilksong` and the five screens |
| `DsSilksong` | the `IDsGame` the framework draws with: in-play test, cursor art, logo, HUD header, TMProOld labels |
| `DsThemeFonts`, `DsWidgetsText` | Silksong's parts of `DsTheme` (fonts, tool colours) and `DsWidgets` (`Label`) |
| `DsScreens`, `DsLoadoutScreen`, `DsTasksScreen`, `DsJournalScreen`, `DsMapScreen` | the screens |
| `DsIconGrid`, `DsHornetPanel`, `DsCycleRow`, `DsCycleLayout`, `DsToolTween`, `DsMapView`, `DsZoomSlider`, `DsMarkers` | what the screens are built from |
| `DsHudView`, `DsHudRouting` | the game's HUD, in the header band |
| `DsGameData`, `DsGameArt`, `DsProbe` | the one gate on reading game data, the game's own art, diagnostics |
| `DsLogoArt`, `DsSliderArt`, `DsTrashArt` | art drawn for this panel |

See `games/silksong/docs/DUALSCREEN-V2.md` and the first visual slice in `games/silksong/docs/DUALSCREEN-V3.md`.

`tests/` holds the Silksong-only regressions (HUD routing and framing, the zoom
slider, the cycle row); `tools/unity/patches/test.ps1` runs them.

## Editing them

- Every entry point must also be listed in `entrypoints.json`.
- `tools/unity/mod-weaver` injects `SilksongAspectGate` into Assembly-CSharp for
  `AspectGate` to find by name; keep the two in step.
- Subdirectories are safe: Gradle copies recursively and the on-device compile
  walks the tree. A `tests/` directory is never compiled into the game.
