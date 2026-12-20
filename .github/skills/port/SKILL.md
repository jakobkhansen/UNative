---
name: port
description: Port a new Unity PC game to UNative (this repo), or continue/debug a port. Covers surveying the game's Steam depot on the PC, writing games/<id>/, the recipe, IL/C# patches, native shims, the device build loop and how to debug. Use when asked to port, add or fix a game.
---

# Porting a game to UNative

UNative ports Unity desktop games to Android **on the device**: the app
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
- `core/il-patches/README.md`: the shared IL patch modules (fixes for an
  engine line, a middleware library on Android, Windows-only API).
- `core/engines/*.json`: what differs between Unity engine lines, as data.
- `tools/bundle-surgery/README.md`: the on-device tool that rewrites Unity
  serialized files and bundles and applies IL patches.
- The launcher code that runs a port: `Recipe.kt` (steps), `PortJob.kt`
  (the pipeline), `PlayerImage.kt`, `Il2cppConverter.kt`, `NativeBuild.kt`,
  `EngineProfile.kt`, `EnginePatches.kt`, `NativeLibraries.kt`, `SteamAutoCloud.kt`
  (under `src/UNative.Launcher/app/src/main/kotlin/dev/unative/launcher/`),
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

Start with the survey, always:

```sh
make surgery                                   # once, builds bundle-surgery
make survey DEPOT=../<depot folder> APPID=<steam app id>
```

It reads the depot (nothing is written) and reports, measured: the data
folder and platform, the Unity version and whether `core/engines/` knows its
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
- **Engine line**: if `core/engines/` has the line, there is nothing to do.
  If not, adding one is the expected shared change: a new
  `core/engines/<line>.json`, filled in by measuring that engine's editor and
  Android module, with any new mechanism generic and keyed by engine-line
  data. A second game on the same line must then need no shared change.
- **Recipe**: compose the steps from `games/README.md`. Start from the
  standard recipe and add only what the survey showed is needed.
- **Native plugins** the game reaches, in order of preference:
  1. the game already copes without it (nothing to do);
  2. a stand-in already exists in `core/native/` (list it in `game.json`
     `nativeLibraries`);
  3. another depot ships an arm64 build of it (bridge it the way existing
     ports do);
  4. neutralise the calls with an IL patch (a shared module such as
     `windows-imports`, or the game's own: no-ops, platform checks);
  5. write a stand-in library, from the API's public interface. One for a
     third-party SDK (audio middleware, a platform SDK) is not about the game:
     it goes in `core/native/<target>/`. Only what is truly the game's own
     goes in `games/<id>/native/<target>/`.
- **IL patches**: use the shared modules the survey points at
  (`ilPatches.core`). Write a game's own patch only for what is really about
  that game; if a fix you write would be true of other games, make it a
  module in `core/il-patches/` instead (generic, never naming a game).

### 3. Write `games/<id>/`

- `game.json`: identity, store ids and depot, `dataDir`, player options,
  recipe, `ilPatches`/`patches`/`nativeLibraries` as needed, `dev.depot`.
  Use `"hidden": true` until the game plays. Cloud saves follow Steam's own
  Auto-Cloud rules with no `cloud` section; add one only for what the rules
  cannot say -- where the Android game keeps its saves when the rules name the
  Steam account, temporaries to sweep, GOG (see games/README.md). The
  launcher log shows what it resolved (`Cloud: saves in ...`).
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
dotnet tools/bundle-surgery/bin/Release/net8.0/BundleSurgery.dll patch-game <copy of Managed> \
    --module <name> ... --plugin tools/bundle-surgery/bin/games/<id>/IlPatches.dll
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
- Check the other games' folders and `core/engines` for the same symptom.
  Engine-level problems are usually shared by every game on that engine
  line, and belong in the engine line's data, not in the game.

### 7. Finish

Before finishing, look back: is anything you added to `games/<id>/` really
about a library, an engine line or the platform rather than this game? Then
it belongs in `core/` (a shared IL module, a `core/native` library, engine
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
