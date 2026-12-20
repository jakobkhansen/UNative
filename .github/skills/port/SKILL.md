---
name: port
description: Port a PC game to UNative (this repo), or continue/debug a port -- a Unity game (IL2CPP, converted and compiled on the device) or a game on its own engine (its x86-64 Linux program recompiled on the device). Covers surveying the game's depot on the PC, deciding which kind of port it is, writing games/<id>/, the recipe, IL/C# patches or a native game's hooks, native shims, second screens, the device build loop and how to debug. Use when asked to port, add or fix a game.
---

# Porting a game to UNative

UNative ports desktop games to Android **on the device**: the app downloads
the user's own copy of the game from Steam (or GOG) and transforms it there.
There are two kinds of port, with the same rules and the same loop:

- **A Unity game:** the app fetches the matching Unity Android player and
  IL2CPP from Unity, converts and compiles the game's managed code on the
  device, and runs the game's own data on Android.
- **A native game** (its own engine, compiled for a desktop): the app lifts
  the game's x86-64 Linux program to C++ on the device (`tools/x86-recomp`)
  and compiles it with a runtime that stands in for the system it was written
  for (`core/x86-recomp`) into one library, which `NativeGameActivity` runs.

A port is a recipe plus the fixes that game needs, kept in `games/<id>/`.

## Rules that are never broken

1. **No game code or game data is ever stored in this repo or in the APK.**
   No game DLLs or executables, no decompiled or disassembled source, no
   lifted C++, no extracted art, sounds, shaders, text or other assets, not
   even "just for reference". Everything of the game's arrives on the device
   from the user's own purchase and is transformed there. Our fixes are code
   we write (IL patches applied on the device to the user's copy, C# patches
   compiled on the device, a native game's hooks compiled with its lifted
   code on the device, native stand-ins written from scratch). If a patch
   needs a game asset, it finds it at runtime from the game's own files -- a
   native game's second screen is drawn by the game's own renderer. Names
   are fine (a type, a method, a symbol, a struct field a patch targets); a
   native game's offsets and addresses are resolved from the user's binary
   when it is built (`fields.txt`), so they follow the game's version.
   Placeholder art we make ourselves is fine. Decompiled
   code, disassembly, lift output and analysis notes live outside the repo,
   in a scratch folder next to it.
2. **We never crack games or circumvent DRM.** No patching out licence or
   ownership checks, no unpacking or removing a DRM wrapper (Steam's DRM
   wrapper, Denuvo and the like), no keys, no way around a store's
   entitlement. A game whose files are DRM-protected is not ported from
   those files: tell the user, and look for a DRM-free build the stores sell
   (GOG, another platform's depot). What is fine is a runtime shim that
   answers a platform API the way the platform itself would on a device
   without it: Steamworks answered offline (`core/steam`: achievements are
   recorded on the device and sent to the user's own account by the
   launcher; with no launcher preparation `SteamAPI_Init` fails, exactly as
   on a PC without Steam), DLC
   unlocked only by the signed-in account's own licences. The user's
   purchase is what the port runs; we never decide that they own a game.
3. **A new port should only add a diff in `games/<id>/`.** Do not change
   `core/`, `tools/`, `src/`, the shell or the build unless it is strictly
   necessary. When it is (a new Unity engine line, an API a native game uses
   that the runtime does not answer yet, a missing generic mechanism, a real
   bug), the change must be **generic** and preferably **data-driven** (e.g.
   `core/unity/engines/<line>.json`, a new `game.json` field), useful to every
   future game, and must **never name a game**: no game ids, names, branches
   or game-specific constants in shared code or its comments. Keep a list of
   every change outside `games/<id>/` with why it was unavoidable, and give
   it to the user for review.
4. **Don't regress the games that already work.** Changes to shared code are
   measured against every game in `games/`. A shared change must not alter
   the build signature of games it does not concern (see
   `BuildInstallation.signature`): a game rebuilds when its own inputs change.
5. **Respect licences.** Reimplementing a third-party API from its public
   interface is fine; copying GPL code is not -- that includes a game engine
   whose source is GPL: read it to understand behaviour if you must, never
   copy from it. MIT/BSD code may be adapted with attribution in the
   component's NOTICE.

## What you need

- **The game's depot downloaded on the PC**, in a folder next to the repo
  (`../<something>`), named in `game.json` as `"dev": { "depot": "<folder>" }`.
  Download it with DepotDownloader or steamcmd for the same platform depot
  the port will build from -- and the other platforms' too: which one can be
  ported is part of the survey. It is used only on the PC: for surveying the
  game, compile-checking patches, trying IL patches and bringing a native
  game up over adb. The device downloads its own copy. If it is not there,
  ask the user to download it before doing anything else.
- The Android device over adb, with the app installed and signed in to the
  store that owns the game.
- The build environment described in `COPILOT.md` (on Windows: Git Bash,
  with ANDROID_HOME/JAVA_HOME unset for `make dev`). For a native game also
  `make recomp` (the lifter) and the Android NDK, for builds run from the PC.

## Learn the system before changing it

Read, in this order, and keep them open:

- `COPILOT.md`: the dev loop and make targets.
- `games/README.md`: the `game.json` schema, every recipe step, native
  games, saves and cloud, settings. This is the contract a port fills in.
- The launcher code that runs a port: `Recipe.kt` (steps), `PortJob.kt`
  (the pipeline), `BuildInstallation.kt` (when a build counts as finished)
  and `GameLauncher.kt` (under
  `src/UNative.Launcher/app/src/main/kotlin/dev/unative/launcher/`), and the
  game shell in `tools/depot-to-apk/shell/`.
- For a Unity game: `core/unity/patches/README.md` (the shared C# patch modules),
  `core/unity/il-patches/README.md` (the shared IL patch modules),
  `core/unity/engines/*.json` (what differs between Unity engine lines, as data),
  `tools/unity/bundle-surgery/README.md`, and `PlayerImage.kt`,
  `Il2cppConverter.kt`, `NativeBuild.kt`, `EngineProfile.kt`,
  `EnginePatches.kt`, `NativeLibraries.kt`, `SteamAutoCloud.kt`.
- For a native game: `core/x86-recomp/README.md` (the runtime: how a program
  runs, imports, hooks, the PC bring-up), `tools/x86-recomp/README.md` (the
  lifter and its manifests), `core/dualscreen/README.md` (second screens),
  `Recomp.kt`, `tools/x86-recomp/ondevice/build-recomp.sh`,
  `NativeGameActivity.java` and `DualScreenPanel.java`.
- **Every existing `games/<id>/` folder.** They are worked examples of the
  same process: their `game.json`, `il-patches/`, `patches/`, `native/`,
  `recomp/` and `docs/` show how real problems were solved (`games/ftl/` for
  a native game, with a second screen drawn by the game itself). Whenever you
  hit a problem, look there first (and in `git log` and the `"why"` fields of
  `core/unity/engines/*.json`) for a game that met the same thing. Reuse the
  mechanism, not the game's specifics, and verify that the same cause
  applies to your game before copying a fix.

## Which kind of port

Decided by measuring the depots, not by the store page:

- `<Game>_Data/globalgamemanagers` and `Managed/*.dll`: a **Unity** game on
  Mono -> [Porting a Unity game](#porting-a-unity-game).
  `GameAssembly.dll` / `il2cpp_data` means it is already IL2CPP: much
  harder, stop and tell the user.
- A program that is the game itself, on its own engine -> a **native** game,
  which can be ported today when, measured (`x86-recomp info`, `readelf`):
  - one of its depots has an **x86-64 Linux ELF** (check every platform:
    another depot of the same game may have the build that ports);
  - it imports what `core/x86-recomp` answers -- libc, libm, pthread, X11,
    GLX/OpenGL, ALSA, Steamworks, dl* -- with libstdc++/libgcc linked in;
    an API the runtime does not answer yet (SDL2, OpenAL, a system
    libstdc++...) is a generic addition to the runtime, written from the
    API's documentation;
  - its code is not DRM-wrapped (rule 2): encrypted or packed code (an entry
    point outside `.text`, a `.bind` section, nonsense in `info`/`report.txt`)
    is not ported;
  - it has symbols (`.symtab`), ideally DWARF: hooks and fields are then
    found by name. Without them a port can still run, but hooks need
    signatures or reverse engineering, and a second screen falls back to
    showing a rectangle of the game's own frame.

  -> [Porting a native game](#porting-a-native-game). A build that exists
  only for Windows (PE) or macOS (Mach-O) needs another front end for the
  lifter and that platform's API in the runtime: a large shared change,
  discuss it with the user first.
- Anything else (XNA/FNA/MonoGame, Godot, GameMaker, Unreal, Java...):
  discuss with the user.

## Porting a Unity game

Keep running notes (findings, what was tried, what worked, every change
outside the game folder) in a scratch folder outside the repo. Long work gets
interrupted; the notes are how it resumes.

### 1. Survey the game on the PC

Start with the survey, always:

```sh
make surgery                                   # once, builds bundle-surgery
make survey DEPOT=../<depot folder> APPID=<steam app id>
```

It reads the depot (nothing is written) and reports, measured: the data
folder and platform, the Unity version and whether `core/unity/engines/` knows its
line, Mono or IL2CPP, the class library, Addressables or a plain bundle tree,
which shader platforms the shaders carry, the middleware it finds, every
native library the game's assemblies import, the calls that have a known
answer here (with the shared IL patch module or step that handles each), the
IL2CPP hazards it can see, and Steam's depots and Auto-Cloud rules for the
app. Each finding points at the mechanism in this repo that handles it,
where there is one. Save the report in the scratch folder; it is the start of
the port's notes.

Then go deeper where the survey leaves questions. Measure, don't assume.
Make sure you know at least:

- **Unity version**: the version string in the header of
  `<Data>/globalgamemanagers`. Is there a `core/unity/engines/` line for it?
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
  the managed assemblies (the survey lists them), and which of them the game
  actually reaches at runtime on a non-Windows platform (follow the call sites
  and the platform/`File.Exists` checks that guard them).
- **Platform SDKs** (Steam, GOG, consoles): how they initialise, and what the
  game does when they are absent.
- **Stores**: where the user can get the platform build you port from. Steam:
  the app's depots. GOG: `content-system.gog.com/products/<id>/os/<os>/builds?generation=2`
  lists the builds Galaxy can download (public), so `stores.gog.os` can be set
  to the same platform; only Linux-installer games need `installerPrefix`.
  GOG's build may differ from Steam's (Galaxy SDK, game version): the depot
  manifests hold per-chunk MD5s, so compare them against your PC depot.
- **Input** library and how it detects controllers; **saves**: where, which
  files, how they are written.
- **IL2CPP hazards**: Reflection.Emit, runtime code generation, reflection-
  driven serializers, native-to-managed callbacks, Windows-only APIs.

Decompile with ilspycmd and use UnityPy for serialized data, into the scratch
folder.

### 2. Decide the shape of the port

- **Which depot** (platform) to build from: the one whose shaders, data
  layout and native libraries are closest to what Android needs. Other ports'
  `game.json` show the trade-offs.
- **Engine line**: if `core/unity/engines/` has the line, there is nothing to do.
  If not, adding one is the expected shared change: a new
  `core/unity/engines/<line>.json`, filled in by measuring that engine's editor and
  Android module, with any new mechanism generic and keyed by engine-line
  data. A second game on the same line must then need no shared change.
- **Recipe**: compose the steps from `games/README.md`. Start from the
  standard recipe and add only what the survey showed is needed.
- **Native plugins** the game reaches, in order of preference:
  1. the game already copes without it (nothing to do);
  2. a stand-in already exists in `core/unity/native/` (list it in `game.json`
     `nativeLibraries`);
  3. another depot ships an arm64 build of it (bridge it the way existing
     ports do);
  4. neutralise the calls with an IL patch (a shared module such as
     `windows-imports`, or the game's own: no-ops, platform checks);
  5. write a stand-in library, from the API's public interface. One for a
     third-party SDK (audio middleware, a platform SDK) is not about the game:
     it goes in `core/unity/native/<target>/`. Only what is truly the game's own
     goes in `games/<id>/native/<target>/`.
- **IL patches**: use the shared modules the survey points at
  (`ilPatches.core`). Write a game's own patch only for what is really about
  that game; if a fix you write would be true of other games, make it a
  module in `core/unity/il-patches/` instead (generic, never naming a game).

### 3. Write `games/<id>/`

- `game.json`: identity, store ids and depot, `dataDir`, player options,
  recipe, `ilPatches`/`patches`/`nativeLibraries` as needed, `dev.depot`.
  Use `"hidden": true` until the game plays. Cloud saves follow Steam's own
  Auto-Cloud rules with no `cloud` section; add one only for what the rules
  cannot say -- where the Android game keeps its saves when the rules name the
  Steam account, temporaries to sweep, GOG (see games/README.md). The
  launcher log shows what it resolved (`Cloud: saves in ...`). Cloud saves
  are on by default: `"cloud": false` is not a way around a rule the
  launcher cannot resolve yet -- teach `SteamAutoCloud` (generically) or give
  hints.
- `icon.png`: our own placeholder, never the game's art (the launcher shows
  store art).
- `il-patches/`: the game's own Cecil patches (`IGamePatches`), built into
  the game's own `IlPatches.dll` by `make surgery` and applied after the
  shared modules. Each one finds its target by shape, reports what it
  changed, and says loudly when the shape is unexpected; explain in a comment
  what breaks without it and why the fix is right.
- `patches/`: C# runtime patches compiled on the device, if the game needs
  behaviour changes that are easier in C# than in IL.
- `docs/README.md`: what this port does and why, for the next person.

### 4. Iterate on the PC first

Prove as much as possible on the PC before a device cycle:

```sh
make surgery      # bundle-surgery, the shared IL modules, every game's IlPatches.dll
dotnet tools/unity/bundle-surgery/bin/Release/net8.0/BundleSurgery.dll patch-game <copy of Managed> \
    --module <name> ... --plugin tools/unity/bundle-surgery/bin/games/<id>/IlPatches.dll
ilspycmd -t <Type> <copy of Managed>/Assembly-CSharp.dll     # read what the patch made
make check GAME=<id>                                        # C# patches
```

Then batch the changes into one device cycle.

### 5. Build and port on the device

The dev loop is: `make surgery` if bundle-surgery, a shared IL module or a
game's `il-patches/` changed, then `make dev` (about a minute when only those
or other assets changed: the launcher's and its libraries' dex are cached by
content; Gradle and packaging are what remains), then Rebuild on the game's
page in the app. The build runs in the background with a notification and
resumes from the first step that needs redoing (an IL patch change re-runs
the IL2CPP conversion and an incremental native compile). Only the game whose
inputs changed needs rebuilding: each game's build signature covers the
tools, its own engine line, the shared C# modules it uses and its own folder.
Then play and read `game.log` and logcat. Take screenshots with
`adb exec-out screencap -p` and look at them. Fix, batch, repeat. A rebuild
resumes from the first step that needs redoing.

#### Where a port's logs are

All under `/sdcard/Android/data/<pkg>/files/` (internal copies via
`adb shell run-as <pkg>`). Pull them before guessing.

- `games/<id>/port.log` (previous run: `port.log.prev`): the whole port in
  one untrimmed file. It has every launcher line of the run and every line every
  external tool printed (il2cpp, csc, bundle-surgery, clang's build script, the
  `err.log` tail on a compile failure), prefixed `<tool>|`.
- `launcher.log`: the shared, trimmed log of every process. A port writes:
  - `port: plan: ...`: where the game comes from, and the recipe.
  - `step <name>: start/running/done/FAILED`: a heartbeat every minute with
    memory, swap, storage and each app process's RSS.
  - `progress: ...` on every stage change.
  - `run: <tool>: <argv>`, then `run: <tool>: exit 0 after Ns` or
    `run: <tool> FAILED: exit N (killed by SIGKILL (9)) ...` with the last 25
    lines of the tool's output.
  - `exit: <process> pid N: <reason> ...`: the platform's record of why one of
    our processes ended (low memory killer, signal, native crash, ANR), with
    PSS/RSS. It is logged at every process start and when a builder dies.
  - Full stack traces for every logged exception.
- `games/<id>/build/`: `convert.log` (il2cpp),
  `compile.log` and `err.log` (on-device clang; `### unit failed: <unit>:
  ...` names each translation unit that failed and how).
- `games/<id>/game.log`, `errors.log`, internal `game-boot.log`: the game.

The logs must never contain personal data. Identifiers (Steam account name and
ids, GOG user id, tokens) are registered with `LauncherLog.redact` where they are
loaded and scrubbed from every line. Anything new that loads one must register
it, and you must never log one on purpose.

### 6. Debug by measuring

- Read the actual exception and stack before changing anything; a single
  early exception often breaks something far away (an aborted `Start()`
  method, a coroutine never started).
- For hangs and crashes: logcat, the game's own logs, simpleperf through
  `run-as`, and disassembly of the engine where needed.
- When behaviour is unclear (input, paths, timing), add a temporary
  diagnostic patch that logs what is really happening, measure on the
  device, then remove it.
- Check the other games' folders and `core/unity/engines` for the same symptom.
  Engine-level problems are usually shared by every game on that engine
  line, and belong in the engine line's data, not in the game.

### 7. Finish

Before finishing, look back: is anything you added to `games/<id>/` really
about a library, an engine line or the platform rather than this game? Then
it belongs in `core/` (a shared IL module, a `core/unity/native` library, engine
line data), where the next port gets it for free.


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

## Porting a native game

Keep running notes in the scratch folder, as for any port, and keep the
scripts you bring the game up with there too (lift, compile, push, run).

### 1. Survey the program

```sh
make recomp
dotnet tools/x86-recomp/lifter/bin/Release/net8.0/X86Recomp.dll info ../<depot>/<program>
```

`info` lists the functions it found (from the symbols and the FDEs), the
imports and the libraries the program needs, and anything it could not make
sense of. Then go deeper; measure, don't assume:

- **Format and symbols:** `readelf -h -S -s` (ELF64 x86-64, `ET_EXEC` or PIE,
  `.symtab`, `.debug_info`), the compiler (`.comment`).
- **How it talks to the system:** the imports, library by library -- which
  the runtime answers and which it does not; how it gets OpenGL (through
  `glXGetProcAddress`, every GL entry point comes through one import), its
  audio, its input, what it does without Steam.
- **Where it keeps things:** saves and settings (`$HOME`, the XDG folders --
  the runtime's home is the game's own `home/` in the app's storage), and
  what it needs to exist before it writes there.
- **DRM** (rule 2) and **the engine's licence** (rule 5).
- **A first lift**, into the scratch folder:
  `x86-recomp lift <program> --out <scratch>/gen --replace core/x86-recomp/linux/replace.txt`,
  then read `report.txt`. Instructions with no semantics must be zero
  before anything else: add them to the lifter, generically.

### 2. Bring it up from the PC, over adb

A device build per change is slower than it needs to be at first. Lift on
the PC, compile with the NDK, push and run the shell host:
`core/x86-recomp/README.md` has the commands and the `RECOMP_*` variables
(`RECOMP_STDERR=1` for the log, `RECOMP_DUMP_EVERY` for frames to look at,
`RECOMP_INPUT` to click through menus). Then, one measured problem at a time:

- **A missing import** stops the program naming it: answer it in the runtime
  (`HLE(name)` in the matching `core/x86-recomp/linux/hle_*.cpp`), from the API's
  documentation.
- **A wrong answer** shows as the program doing the wrong thing. Trace the
  functions around it and the imports they call (a `--trace` manifest logs
  arguments and results), compare with what Linux would have answered, fix
  the import. Never guess: every bug of the first native port was of this
  kind -- a directory that had to exist, `DISPLAY` unset, a `dlopen` that
  had to fail, a texture format GLES rejects -- and each was found by
  measuring.
- **Graphics:** the GL bridge logs every GL error with the call that caused
  it (`gl:` lines); look at the dumped frames.
- **Instruction semantics:** a crash in lifted code, or a value that differs
  from the PC, can be an instruction the lifter gets subtly wrong (flags,
  x87, NaN compares, shifts, conversions): check it against the
  instruction's definition and fix it in the lifter, generically.

When it reaches its menus and plays from the shell host, move to the app.

### 3. Write `games/<id>/`

- `game.json`: as for any game, with `"recomp": {"exe": ..., "cwd": ...}`
  (relative to the depot root), `dataDir` the folder holding the program, the
  recipe `["acquire", "toolchain", "recomp-lift", "recomp-build"]`,
  `"hidden": true` until it plays, and the `features` whose settings it
  honours (`dualscreen`). No `cloud` section: Steam's Auto-Cloud rules are
  resolved in the program's home, as on its desktop OS (games/README.md,
  Saves and cloud); check the launcher log's `Cloud: saves in ...` against
  where the program writes them.
- `icon.png`: our own placeholder.
- `recomp/`: the port's own code (next step), only if it needs any:
  `replace.txt`, `fields.txt`, `*.cpp`.
- `docs/README.md`: what this port does and why.

### 4. Getting information out: hooks, fields, a second screen

All of it is the port's own C++ in `recomp/`, compiled with the runtime on
the device (`games/ftl/recomp/panel.cpp` is a worked example):

- **Hook** a function the game runs every frame, or at the moment that
  matters, with `REPLACEMENT(cname, "symbol")`, its symbol listed in
  `replace.txt`. Call the original through `rt_original(...)`. The game's
  objects are plain memory: read them with `LD32`, `LDF`, `LD64`...
- **Name fields, not offsets:** list them in `fields.txt`
  (`Class::member.member`, `fn <name> <symbol>`) and use `FIELD_...` and
  `FN_...` from the generated `fields.h`. `x86-recomp layout <program>
  <Class>` lists a class's members.
- **Call the game's own functions** (`rt_guest_call`) for what it computes,
  and to act, the functions its own input calls -- a hotkey's handler -- so
  its rules, sounds and feedback apply. Integer and pointer arguments go in
  the call, floats in `c->xmm[i]` before it; a function returning a
  `std::string` writes it to a buffer passed first, and it is released the
  way the game releases one.
- **Measure what a call does** before relying on it: FTL's
  `ForceMouseClick(true)` powers a system *up*, the opposite of the first
  guess, which one tap on the device settled.
- **A second screen** (`core/dualscreen`): describe controls with `DsPanel`
  (text, boxes, buttons whose taps come back by id), and for game art have
  the game draw there itself: between `ds_render_begin` and `ds_render_end`
  call its own render functions with its own viewport and projection
  pointed at what should be shown, and forward touches on it to the game as
  pointer input (`pointer` regions), so its own UI works there. That is how
  FTL's enemy window moved to the second screen: authentic, live, nothing
  extracted. Honour the launcher's `dualscreen_enabled`.
- Without symbols, hooks need signatures or reverse engineering, and the
  fallback for a second screen is to draw a rectangle of the game's own frame
  there.

### 5. Build and port on the device

`make recomp` if the lifter changed, then `make dev`: the runtime, the
second screen and the game's `recomp/` folder ship as source in the APK, so
a change to any of them is a new APK. Then Port, or Rebuild, on the game's
page; a hidden game's page opens with
`adb shell am start -n com.jakobkhansen.unative/dev.unative.launcher.PlayShortcutActivity --es dev.unative.launcher.extra.SHORTCUT_GAME_ID <id>`.
On an AYN Thor the lift takes seconds and the compile under a minute, and
both are incremental: an unchanged program is not lifted again, and a
runtime change recompiles the runtime, not the program.

Logs, besides those every port has (see the Unity process, step 5):

- `port.log`: the lifter's and the compile's own lines (`x86-recomp|`,
  `build-recomp|`);
- `games/<id>/build/recomp/`: `gen/report.txt`, `compile.log`, `err.log`
  (`### unit failed` names a unit and why);
- `games/<id>/game.log` and logcat (`recomp`, `dualscreen`): the runtime;
- the game's own files, saves and logs under `games/<id>/home/`.

### 6. Finish

As for a Unity game (step 7 above): it starts from the launcher, plays with
touch and the controls it supports, menus and pause work, sound works, saves
survive a restart; JVM tests pass and every other game still builds and
runs; `core/`, `tools/`, `src/` and the shell name no game; then unhide it
and report to the user what works (with screenshots), every change outside
`games/<id>/` with its justification, and what remains.
