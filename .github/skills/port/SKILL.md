---
name: port
description: Port a new Unity PC game to Unity Native (this repo), or continue/debug a port. Covers surveying the game's Steam depot on the PC, writing games/<id>/, the recipe, IL/C# patches, native shims, the device build loop and how to debug. Use when asked to port, add or fix a game.
---

# Porting a game to Unity Native

Unity Native ports Unity desktop games to Android **on the device**: the app
downloads the user's own copy of the game from Steam (or GOG), fetches the
matching Unity Android player and IL2CPP from Unity, converts and compiles the
game's managed code on the device, and runs the game's own data on Android.
A port is a recipe plus the fixes that game needs, kept in `games/<id>/`.

## Rules that are never broken

1. **No game code or game data is ever stored in this repo or in the APK.**
   No game DLLs, no decompiled source, no extracted art, sounds, shaders,
   text or other assets, not even "just for reference". Everything of the
   game's arrives on the device from the user's own purchase and is
   transformed there. Our fixes are code we write (IL patches applied on the
   device to the user's copy, C# patches compiled on the device, native
   stand-ins written from scratch). If a patch needs a game asset, it finds
   it at runtime from the game's own files. Placeholder art we make
   ourselves is fine. Decompiled code and analysis notes live outside the
   repo, in a scratch folder next to it.
2. **A new port should only add a diff in `games/<id>/`.** Do not change
   `core/`, `tools/`, `src/`, the shell or the build unless it is strictly
   necessary. When it is (a new Unity engine line, a missing generic
   mechanism, a real bug), the change must be **generic** and preferably
   **data-driven** (e.g. `core/engines/<line>.json`, a new `game.json`
   field), useful to every future game, and must **never name a game**:
   no game ids, names, branches or game-specific constants in shared code
   or its comments. Keep a list of every change outside `games/<id>/` with
   why it was unavoidable, and give it to the user for review.
3. **Don't regress the games that already work.** Changes to shared code are
   measured against every game in `games/`.
4. **Respect licences.** Reimplementing a third-party API from its public
   interface is fine; copying GPL code is not. MIT/BSD code may be adapted
   with attribution in the component's NOTICE.

## What you need

- **The game's Steam depot downloaded on the PC**, in a folder next to the
  repo (`../<something>`), named in `game.json` as `"dev": { "depot": "<folder>" }`.
  Download it with DepotDownloader or steamcmd for the same platform depot
  the port will build from (you may want several platforms' depots to
  compare). It is used only on the PC: for surveying the game, compile-
  checking patches and trying IL patches. The device downloads its own copy.
  If it is not there, ask the user to download it before doing anything else.
- The Android device over adb, with the app installed and signed in to the
  store that owns the game.
- The build environment described in `COPILOT.md` (on Windows: Git Bash,
  with ANDROID_HOME/JAVA_HOME unset for `make dev`).

## Learn the system before changing it

Read, in this order, and keep them open:

- `COPILOT.md`: the dev loop and make targets.
- `games/README.md`: the `game.json` schema, every recipe step, saves and
  cloud, settings. This is the contract a port fills in.
- `core/patches/README.md`: the shared C# patch modules a game can opt in to.
- `core/engines/*.json`: what differs between Unity engine lines, as data.
- `tools/bundle-surgery/README.md`: the on-device tool that rewrites Unity
  serialized files and bundles and applies IL patches.
- The launcher code that runs a port: `Recipe.kt` (steps), `PortJob.kt`
  (the pipeline), `PlayerImage.kt`, `Il2cppConverter.kt`, `NativeBuild.kt`,
  `EngineProfile.kt`, `EnginePatches.kt`, `NativeLibraries.kt`
  (under `src/UnityNative.Launcher/app/src/main/kotlin/dev/unitynative/launcher/`),
  and the game shell in `tools/depot-to-apk/shell/`.
- **Every existing `games/<id>/` folder.** They are worked examples of the
  same process: their `game.json`, `il-patches/`, `patches/`, `native/` and
  `docs/` show how real problems were solved. Whenever you hit a problem,
  look there first (and in `git log` and the `"why"` fields of
  `core/engines/*.json`) for a game that met the same thing. Reuse the
  mechanism, not the game's specifics, and verify that the same cause
  applies to your game before copying a fix.

## The process

Keep running notes (findings, what was tried, what worked, every change
outside the game folder) in a scratch folder outside the repo. Long work gets
interrupted; the notes are how it resumes.

### 1. Survey the game on the PC

Measure, don't assume. From the PC depot, find out at least:

- **Unity version**: the version string in the header of
  `<Data>/globalgamemanagers`. Is there a `core/engines/` line for it?
- **Scripting backend and runtime**: `Managed/*.dll` means Mono (portable);
  `GameAssembly.dll` / `il2cpp_data` means it is already IL2CPP (much harder,
  stop and tell the user). Which class-library profile (mscorlib version,
  Mono vs MonoBleedingEdge folders)?
- **Graphics**: which shader platforms the game's shaders contain (Vulkan
  SPIR-V, Metal, GLCore, D3D11). Android needs Vulkan or GLES; another
  platform's depot may have what this one lacks.
- **Content layout**: Addressables, plain AssetBundles in StreamingAssets,
  or everything in the player data. How the game builds paths to it.
- **Native plugins**: every DLL in `Plugins/` and every `DllImport` target in
  the managed assemblies, and which of them the game actually reaches at
  runtime on a non-Windows platform (follow the call sites and the
  platform/`File.Exists` checks that guard them).
- **Platform SDKs** (Steam, GOG, consoles): how they initialise, and what the
  game does when they are absent.
- **Input** library and how it detects controllers; **saves**: where, which
  files, how they are written.
- **IL2CPP hazards**: Reflection.Emit, runtime code generation, reflection-
  driven serializers, native-to-managed callbacks, Windows-only APIs.

Decompile with ilspycmd and use UnityPy for serialized data, into the scratch
folder. Steam's Auto-Cloud rules for an app are public (e.g.
`https://api.steamcmd.net/v1/info/<appid>`, `ufs`).

### 2. Decide the shape of the port

- **Which depot** (platform) to build from: the one whose shaders, data
  layout and native libraries are closest to what Android needs. Other ports'
  `game.json` show the trade-offs.
- **Engine line**: if `core/engines/` has the line, there is nothing to do.
  If not, adding one is the expected shared change: a new
  `core/engines/<line>.json`, filled in by measuring that engine's editor and
  Android module, with any new mechanism generic and keyed by engine-line
  data. A second game on the same line must then need no shared change.
- **Recipe**: compose the steps from `games/README.md`. Start from the
  standard recipe and add only what the survey showed is needed.
- **Native plugins** the game reaches, in order of preference:
  1. the game already copes without it (nothing to do);
  2. another depot ships an arm64 build of it (bridge it the way existing
     ports do);
  3. neutralise the calls with an IL patch (no-ops, platform checks);
  4. write a stand-in library, from the API's public interface, in
     `games/<id>/native/<target>/`, listed in `game.json` `nativeLibraries`.
     If the stand-in is really for a third-party SDK rather than the game,
     say so: it is a candidate to move to `core/` when a second game needs it.

### 3. Write `games/<id>/`

- `game.json`: identity, store ids and depot, `dataDir`, player options,
  recipe, `ilPatches`/`patches`/`nativeLibraries` as needed, `dev.depot`.
  Use `"hidden": true` until the game plays. Leave `cloud` out if Steam's
  Auto-Cloud rules describe the saves (see games/README.md).
- `icon.png`: our own placeholder, never the game's art (the launcher shows
  store art).
- `il-patches/`: Cecil patches applied by `bundle-surgery patch-game <id>`.
  Each one finds its target by shape, reports what it changed, and says loudly
  when the shape is unexpected; explain in a comment what breaks without it
  and why the fix is right.
- `patches/`: C# runtime patches compiled on the device, if the game needs
  behaviour changes that are easier in C# than in IL.
- `docs/README.md`: what this port does and why, for the next person.

### 4. Iterate on the PC first

Device cycles are slow (APK build ~4 min, port ~3+ min), so prove as much as
possible on the PC: run `bundle-surgery patch-game <id>` on a copy of the
depot's `Managed/` and decompile the result to check the IL; `make check
GAME=<id>` for C# patches; build bundle-surgery with `make surgery` after
changing it. Batch changes before each device cycle.

### 5. Build and port on the device

`make dev`, then port the game from its page in the app (the build runs in
the background with a notification). Watch `launcher.log` ("recipe: <step>",
"build: ... failed: <why>") in the app's external files dir, the per-game
build logs, then play and read `game.log` and logcat. Take screenshots with
`adb exec-out screencap -p` and look at them. Fix, batch, repeat. A rebuild
resumes from the first step that needs redoing.

### 6. Debug by measuring

- Read the actual exception and stack before changing anything; a single
  early exception often breaks something far away (an aborted `Start()`
  method, a coroutine never started).
- For hangs and crashes: logcat, the game's own logs, simpleperf through
  `run-as`, and disassembly of the engine where needed.
- When behaviour is unclear (input, paths, timing), add a temporary
  diagnostic patch that logs what is really happening, measure on the
  device, then remove it.
- Check the other games' folders and `core/engines` for the same symptom.
  Engine-level problems are usually shared by every game on that engine
  line, and belong in the engine line's data, not in the game.

### 7. Finish

- The game starts, a session can be played with the controller, menus and
  pause work, sound works, saves survive a restart and cloud sync works.
- JVM tests pass (see `COPILOT.md`), patch checks pass, and every other game
  still builds and runs (shared changes alter their build signature; that is
  expected, a regression is not).
- Grep `core/`, `tools/`, `src/` and the shell for the game's id and name:
  there must be no hits.
- Unhide the game, then report to the user: what works (with screenshots),
  the list of changes outside `games/<id>/` with their justification, and the
  known remaining issues.
