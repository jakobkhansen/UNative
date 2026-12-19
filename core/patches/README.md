# Core patch modules

The launcher's own game code that is not about any one game: startup
infrastructure, the performance overlay, Input System fixes for Android pads,
and the second-screen framework. A game opts into modules by name; its own
patches (`games/<name>/patches/`) build on them.

## How it gets into a game

It ships as **source**. Gradle stages `core/patches/` into the APK under
`assets/core/patches/` and each game's `games/<name>/patches/` under
`assets/games/<id>/patches/`, and the device compiles them into one assembly
against the depot's own assemblies before handing it to IL2CPP alongside them.

That is the whole mechanism, and it is why there is no DLL here to build.
Compiling on the device is what lets a game's patches call `GameMap` or
`PlayerData` as ordinary typed C# instead of by reflection: the game's
assemblies are right there, and they are the player's own copy rather than
anything we ship.

## The contract

A game's `game.json` says which modules it takes and what the assembly is
called (Silksong's, for example):

```json
"patches": {
  "assembly": "SilksongPatches",
  "core": ["base", "perf", "inputsystem", "dualscreen"]
}
```

On the device:

- **Sources** are every `.cs` under each listed `core/patches/<module>/`, plus
  every `.cs` under `games/<name>/patches/` -- skipping any directory named
  `tests`, anywhere. All of it is compiled together into **one** assembly named
  by `patches.assembly`, so core and game code see each other's types (and a
  class may even be split between them with `partial`).
- **Compiler and references** are the same for everything: `-langversion:9.0
  -unsafe+ -define:UNITY_ANDROID;ENABLE_INPUT_SYSTEM -nowarn:0169,0414,0649`,
  against Unity's unityaot class library, the Android player's engine
  assemblies, the rebuilt Unity.InputSystem and the depot's own assemblies.
- **Entry points** are each listed module's `entrypoints.json` in the order
  `game.json` lists the modules, followed by the game's
  `games/<name>/patches/entrypoints.json`, concatenated.

Core modules must compile **without any game assembly**: the class library,
Unity's engine modules, `UnityEngine.UI` and `Unity.InputSystem` only. Anything
that names a game type (`HeroController`, `PlayerData`, `InventoryItem*`,
`TeamCherry.*`, PlayMaker, InControl, a game's vendored TextMeshPro, ...) or
carries a game's art or rules belongs to that game. A module may depend on
`base`; `dualscreen` does.

## Modules

| module | | entry points |
| --- | --- | --- |
| `base` | `Settings` reads the launcher's settings file (`Parse` and `IsTrue` are its pure halves, tested off the device); `InjectionProbe` proves the assembly is live and logs those settings; `ProfilerTopMarkers` logs the heaviest profiler markers (dev players); `FrameDeadlineHint` reports each frame's work to Android's performance hints when Direct present is on | 3 |
| `shaderwarmup` | `ShaderWarmup` calls `Shader.WarmupAllShaders()` after every scene load, to cut first-encounter hitches. Only for a game with few enough shader variants: on Cult of the Lamb (~9,500 converted Vulkan variants) the call never returned and the game never drew a frame | 1 |
| `perf` | `PerfOverlay`, the on-device performance readout and log | 1 |
| `inputsystem` | `TapLatch`: a gamepad tap or quick re-press shorter than a frame is held for one frame instead of lost; `TriggerClick`: a trigger's digital click (ZL/ZR on Switch pads, Thor "Digital" triggers, a light tap) counts as a full pull; `PadEventOrder`: an Android pad's events are applied in arrival order, so two buttons changing at once are never dropped as "stale" | 3 |
| `dualscreen` | the second-screen framework: `DsPresentation` (the second display's camera and canvas), `DsTouch`/`DsInput` (touch and gestures), `DsLayout`, `DsShell` (tabs, slide, routing), `IDsScreen`, `DsActions`, `DsCursor`, `DsWidgets`, `DsTheme`, `DsRuleArt`, `DsTitleCard`, `DsTestCard`, `DsConfig` -- and `DsGame`, the seam a game plugs into | none: the game bootstraps it |

`Settings` and `InjectionProbe` are in the `UnityNative` namespace; everything
else is in the global namespace.

### What `dualscreen` needs from a game

The framework draws nothing game-specific itself. A game supplies, once, before
it builds the shell:

- an `IDsGame` via `DsGame.Use(...)`: whether the game is in play, the
  selection cursor's art, the title card's logo, the header band's view
  (`IDsHeaderView`), and text -- labels in the game's font, held by the
  framework as plain `Graphic`s;
- its screens, each with its tab art: `shell.Register(screen, () => sprite)`;
- optionally more members on `DsTheme` and `DsWidgets`, which are `partial` for
  exactly that (Silksong adds its fonts, tool colours and `DsWidgets.Label`).

Silksong's `DualScreenV2` and `DsSilksong` are the worked example. See
`games/silksong/docs/DUALSCREEN-V2.md` and `games/silksong/docs/DUALSCREEN-V3.md` for the design.

## Entry points

Every patch is self-bootstrapping: a `[RuntimeInitializeOnLoadMethod]` that
Unity calls during startup. Nothing hooks, detours or rewrites the game's own
code, so there is no BepInEx, no Harmony and no IL rewriting.

The one catch is that a player does not scan assemblies for that attribute —
the Editor does it at build time and writes the result into
`RuntimeInitializeOnLoads.json`. There is no Editor here, so the list is
written by hand in `entrypoints.json` and appended to the depot's own.

**An entry point that is added to a `.cs` file and not to `entrypoints.json` is
silently never called.** That is the single most confusing way for a patch to
fail.

```json
{ "entryPoints": [
  { "nameSpace": "UnityNative", "className": "InjectionProbe", "methodName": "AfterSceneLoad", "loadTypes": 0 },
  { "className": "PerfOverlay", "methodName": "Bootstrap", "loadTypes": 2 }
] }
```

`nameSpace` is optional and defaults to none. `loadTypes` is
`UnityEngine.RuntimeInitializeLoadType`: 0 AfterSceneLoad, 1 BeforeSceneLoad,
2 AfterAssembliesLoaded, 3 BeforeSplashScreen, 4 SubsystemRegistration.

## Adding a module

1. Create `core/patches/<module>/` with its `.cs` files (subdirectories are
   fine; a `tests/` directory is never compiled into the game).
2. If it has entry points, list them in `core/patches/<module>/entrypoints.json`.
3. Add it to `patches.core` in each game's `game.json` that wants it.
4. Prove it has no game coupling: `pwsh tools/patches/check.ps1 -Game <name> -CoreOnly`.

## Check before you build

```sh
pwsh tools/patches/check.ps1 -Game silksong            # or: make check GAME=silksong
pwsh tools/patches/check.ps1 -Game silksong -CoreOnly  # core modules, no game assemblies
pwsh tools/patches/check.ps1 -Game cultofthelamb       # Unity 2022.3
```

Compiles the game's sources -- its core modules plus its own patches -- against
your depot in about ten seconds, exactly as the device does: the same split of
Unity's Android player assemblies for the engine and the depot's own for the
game. It needs `make player`, and a copy of the game: `<game id>-install/`
beside the repo by default (or the sibling `game.json`'s `dev.depot` names --
`cultofthelamb-install-macos` for Cult of the Lamb), or wherever
`UNITYNATIVE_DEPOT` or `-Depot` points. The depot is deliberately not in the
checkout. It also fails if an entry point names a class that none of the
sources declares.

The engine assemblies are those of the Unity version the depot was made with
(read from its `globalgamemanagers`, mapped through `unity.engineForGame`):
`%USERPROFILE%\.cache\unitynative\unity-player-<version>` when that module has
been fetched, else the default `unity-player`. So Cult of the Lamb compiles
against 2022.3 and Silksong against Unity 6; `-Player` overrides it.

Run it bare: piping its output (`| Select-Object`, `| Select-String`) deadlocks
it.

Worth the habit: a patch build is ~3 minutes of APK plus ~4 minutes of on-device
IL2CPP, so a mistyped API used to cost seven minutes and a logcat to find. It
has already caught a `ReadSource` value that does not exist, a TextMeshPro
property spelled differently in Team Cherry's fork, and a missing
`TeamCherry.TK2D` reference.

For the dual-screen layout, HUD routing and input regressions:

```powershell
pwsh tools\patches\test.ps1
```

This builds and runs every `tests/*.csproj` under `core/patches/` and
`games/*/patches/` -- the real gesture recognizer and coordinate mapping
against Unity's managed types -- then every `tests/test_*.py` there with
python's unittest, plus the Android touch buffer on the JVM. A game's tests
use the player module for its Unity version, as `check.ps1` picks it. The C#
tests cover scaled and inset surfaces, bottom-tab hit coordinates,
header/body/footer isolation, HUD framing, render-scope restoration (including
failure paths), fast taps, cancellation, pinch, flings, resize/background
resets, the map's zoom slider, and queue overflow. It needs the player module,
an Android SDK, a JDK and Python, but not a game depot or a running Unity
player.

## Editing them

- Every entry point must also be listed in its module's `entrypoints.json`.
- Changing a patch forces IL2CPP conversion and the native compile to run
  again, so allow a few minutes.
