# Games

Every game UNative can port is a folder here. The launcher's main screen
lists them, and everything the build needs to know about a game comes from its
folder. Nothing game-specific belongs in the launcher's Kotlin.

```
games/<name>/
  game.json        what the game is and how it is built (below)
  icon.png         shown on the main screen
  patches/         C# compiled on the device into the game (see core/unity/patches/README.md)
    entrypoints.json
    dualscreen/    what this game draws on a second screen, if it has one
  il-patches/      optional: Cecil rewrites of the game's assemblies before IL2CPP,
                   built into the game's own IlPatches.dll (`make surgery`; see
                   tools/unity/bundle-surgery/README.md), never staged into the APK as source
  native/<target>/ optional: a native library of the game's own (CMake), see
                   `nativeLibraries`
  mod-weaves/      optional: the port's own weaves for a game with `mods` in its recipe,
                   compiled into mod-weaver (`builtin --game <id>`; see
                   tools/unity/mod-weaver/README.md), never staged into the APK as source
  recomp/          a native game's own code (see Native games): replace.txt,
                   fields.txt and *.cpp, compiled on the device into libgame.so
  docs/            optional: notes about the port of this game
```

The folder name is for people; the game is identified by `id` in its
game.json. Gradle (`stageGames` in `app/build.gradle.kts`) checks every
game.json when the launcher is built and stages each folder into the APK as
`assets/games/<id>/`, with the list of ids in `assets/games/catalog.json`. A
mistake in a game.json therefore fails the build on the PC, not a port on
somebody's phone. `GamesTest` checks the same things from the JVM tests.

On the device each game has its own storage, `games/<id>/` under both the
app's internal and external files directories: its files, its build, its
installed player, its saves. The game's own `Application.persistentDataPath`
and PlayerPrefs are per game too (see `GameActivity.getFilesDir`). The
toolchain and the .NET runtime are shared.

## game.json

```json
{
  "schema": 1,
  "id": "silksong",
  "name": "Hollow Knight: Silksong",
  "shortName": "Silksong",
  "developer": "Team Cherry",
  "icon": "icon.png",
  "hidden": false,
  "dataDir": "Hollow Knight Silksong_Data",
  "unity": { "engineForGame": { "6000.0.50f1-uum-100966-branch1": "6000.0.52f1" } },
  "stores": {
    "steam": { "appId": 1030300, "depotId": 1030303, "os": "linux", "branch": "public",
               "otherDepots": { "windows": 1030301, "macos": 1030302 } },
    "gog": { "productId": "1558393671", "installerPrefix": "data/noarch/game/" }
  },
  "cloud": {
    "dir": "default", "files": ["*"], "prune": ["*.bak*"], "strandedTemps": ["*.dat.new"],
    "gog": { "location": "saves" }
  },
  "patches": { "assembly": "SilksongPatches", "core": ["base", "perf", "inputsystem", "dualscreen"] },
  "features": ["dualscreen", "mods"],
  "recipe": ["acquire", "engine", "unity-package:inputsystem", "safe-io", "patches", "mods",
             "il2cpp", "native", "player-image", "content-retarget"]
}
```

| Field | |
| --- | --- |
| `schema` | Always `1`. |
| `id` | Lower-case letters, digits and dashes. Names the game's storage, so never change it once released. |
| `name`, `shortName`, `developer` | Shown in the launcher. `shortName` defaults to `name`. |
| `icon` | A PNG in the folder. |
| `hidden` | `true` keeps a game that is still being ported off the main screen. |
| `dataDir` | The Unity data folder, relative to the depot root: `<Game>_Data`, or `<Game>.app/Contents/Resources/Data` for a macOS build. For a native game, the folder holding its program. See [The depot](#the-depot). |
| `unity.engineForGame` | Optional. Maps the Unity version the game was made with to the engine to build it with, when Unity does not publish the game's own (a private branch build, for example). |
| `stores.steam` | Optional. The app, the depot to download and its `os` (`linux`, `windows` or `macos`): the platform the port is built from. `otherDepots` (optional) names the other platforms' depots, for the message to someone holding the wrong one. `dlc: true` checks DLC ownership before every launch; see [DLC](#dlc). |
| `stores.gog` | Optional. The `productId`, and how GOG sells it: `os` (`windows`, `macos` or `linux`) downloads that platform's build from GOG's content system, file by file, as Galaxy does; use the same platform as `stores.steam.os`. `installerPrefix` instead unpacks the Linux offline installer (downloaded, or picked on the device), taking the files under that prefix. Check what GOG offers with `https://content-system.gog.com/products/<productId>/os/<osx\|windows\|linux>/builds?generation=2` (public). GOG's build is not always byte-identical to Steam's (it carries the Galaxy SDK instead of Steamworks, and may be another game version), so port it once from GOG before relying on it. |
| `cloud` | Optional. Hints for cloud saves, which otherwise follow Steam's own Auto-Cloud rules; see [Saves and cloud](#saves-and-cloud). `false` turns cloud saves off. |
| `patches.assembly` | The assembly the patches compile into. |
| `patches.core` | The shared modules from `core/unity/patches/` compiled in with the game's own. |
| `features` | Which per-game options the launcher offers; see [Settings](#settings). |
| `recipe` | The build, step by step: `"standard"` for `core/unity/recipes/standard.json`, or a list. |
| `player` | Optional. How the player image is assembled; see [The player](#the-player). |
| `ilPatches` | Required by the `il-patches` step: `{"core": [modules], "game": true}`. `core` names shared IL patch modules from `core/unity/il-patches/` (see its README); `game` is true exactly when the game has its own `il-patches/`. The engine line's own modules (`core/unity/engines/<line>.json` `ilPatches`) are applied to every game on the line, with or without this step. |
| `nativeLibraries` | Required by the `native-libs` step: `[{"name": "<target>", "installAs": "libX.so"}]`. Each is built from `games/<name>/native/<target>/`, or for a library that is not about one game from `core/unity/native/<target>/` (its own `CMakeLists.txt` defining `<target>`; the app's CMake adds every such directory and Gradle builds the targets the games list), carried in the APK as `lib<target>.so` and installed into the game as `installAs`. Add or bump a `version` key when the library changes, so installed games build again. |
| `fmod.macho` | Required by the `fmod-bridge` step: the depot's arm64 FMOD Mach-O, relative to the depot root. |
| `recomp` | Marks a native game: `{"exe": "<program>", "cwd": "<directory>"}`, both relative to the depot root. See [Native games](#native-games). |
| `dev.depot` | Optional, read only by `tools/unity/patches/check.ps1` and `test.ps1`: the folder beside the repo that holds a copy of the depot, when it is not `<id>-install`. |

## The depot

`dataDir`'s first path segment is the depot's *copy root*: the `<Game>_Data`
folder itself, or the whole `<Game>.app` bundle of a macOS build (the port
reads more of it than the data, such as an FMOD library under
`Contents/PlugIns`). The launcher looks for it a few folders deep in the depot
or a folder the user picks -- a picked folder may be the copy root itself or
any folder holding it, and a bundle may have been renamed -- and copies the
copy root into the app's own depot directory under dataDir's name, the game's
data last. Any other path game.json gives "relative to the depot root" (such as
`fmod.macho`) is resolved through the copy root (`PlayerImage.depotFile`).

The depot's copy root holds the game's data directory, found by
`globalgamemanagers` -- or, for a native game, by its program (`recomp.exe`).

The build is made from one platform's depot, `stores.steam.os` (or, without
Steam, the platform dataDir implies). A copy of another platform's build is
recognised by its player (`UnityPlayer.so`, `.dll`, `.dylib` or an `.app`
bundle) and refused, saying which platform it is and which is needed.

## Saves and cloud

Steam already describes every game's cloud saves: its app info's Auto-Cloud
rules (`ufs.savefiles`: root token, path, pattern; and `ufs.rootoverrides`,
how other platforms map a root). The desktop Steam client resolves those
tokens to folders on its own OS; there is no Steam client on Android, so the
launcher does the same resolution for it when the cloud is opened
(`SteamAutoCloud`). For a Unity game the rules, or their Windows override,
name the desktop persistentDataPath (`%WinAppDataLocalLow%<company>/<product>/...`),
and on Android persistentDataPath is the game's own folder, so the rest of the
path is the save folder and the patterns are the files that sync. A game
that runs natively (see [Native games](#native-games)) is the desktop program
itself, so the rule's root on the OS its depot is for -- the rule's own, or
Steam's override for that OS -- is resolved in the home directory the runtime
gives the program, `home/` in the game's folder (`LinuxXdgDataHome` is
`home/.local/share`, `LinuxXdgConfigHome` `home/.config`, `LinuxHome`
`home`). The cloud copies keep Steam's own spelling. The launcher log says
what it found (`Cloud: Steam Auto-Cloud ...`, `Cloud: saves in ...`).

So most games need no `cloud` section, and cloud saves are on for every game
Steam has Auto-Cloud rules for. Write one only for what no Steam rule can say
-- how the game behaves on Android -- or to sync with GOG:

```json
"cloud": {
  "dir": "default",
  "prune": ["*.bak*"],
  "strandedTemps": ["*.dat.new"],
  "gog": { "location": "saves" }
}
```

| Field | |
| --- | --- |
| `dir` | Where the Android game keeps its saves, relative to its `Application.persistentDataPath` (on the device, the game's external files directory), when that is not what Steam's rules imply. Required when the rules name the Steam account (`{Steam3AccountID}`, `{64BitSteamID}`): a game with no Steam to ask falls back to a folder of its own. Required for GOG. |
| `files` | Optional, default: the rules' patterns. Globs (`*`, `?`, any case) naming the files in `dir` that sync. Dot-files never do. |
| `prune` | Optional. Saves the game rotates out on its own (e.g. `userN.dat.bakM`): removed from the cloud whenever the device no longer has them. |
| `strandedTemps` | Optional. Temporaries a failed save of the game's leaves in `dir`, deleted before every launch. |
| `adopt` | Optional. Folders under persistentDataPath whose files the game must own to write (it saves in place): files copied in from outside the app are replaced by the app's own copy, same bytes and mtime, before every launch. |
| `gog.location` | The location GOG's remote config names for the saves; present only if the game's saves sync with GOG's cloud. |
| `steam` | Rarely: an explicit Steam layout instead of the rules -- `root` and `folder` (Steam keeps the saves at `<root><folder>/`; `{accountId}` and `{steamId64}` stand for the account), or `folder` and `fallbackRoot` (the root read off the files already in a folder called `folder`). With it, `dir` is required and the rules are not read. |

`"cloud": false` turns cloud saves off.

One engine syncs every game, with Steam Cloud or GOG's cloud, whichever
account is signed in. Newer wins per file, and a conflict asks before either
side is overwritten. Downloads are written through a temporary name. A
deletion crosses over only when this device and the cloud had agreed on the
file before: `cloud-sync-state.txt` in the game's internal storage records, per
account, the cloud timestamp both sides last agreed on for each file. A push
deletes a cloud file only if it was in sync and has been deleted here (or the
profile prunes it); a pull does not bring back a file deleted here since it
was in sync; neither side ever deletes a save this device has never seen.

## DLC

With `stores.steam.dlc: true` the game's DLC is unlocked by ownership rather
than by a depot: before every launch while signed in to Steam, the account's
own current licences (not pending, expired, cancelled, refund-pending or
family-borrowed) are matched against the app's PICS `listofdlc`, and the owned
ids are written to `owned-dlc.txt` in the game's internal storage
(`$UNATIVE_GAME_FILES`), where the Steam stub (and a native game's Steamworks,
`core/steam`) reads them: `account=<name>`,
then one app id per line. Offline, the last answer for that account stands. The
file is deleted on signing out of Steam, and before a launch while signed out
or signed in as another account. The log says how each check went, never what
the account owns.

## Recipes

Every port is the same formula: get the game's files, fetch the Unity engine,
convert the game's code to C++ with IL2CPP, compile it on the device, and
assemble the player. A game adds steps around that where it needs them.

| Step | |
| --- | --- |
| `acquire` | The game's files: a Steam download, a GOG download or installer, or a folder copy. |
| `engine` | Unity's Android player and IL2CPP, the player's dex, the native toolchain, the .NET runtime. |
| `engine-patch:gamepad-keys` | The installed `libunity.so` with L1/R1/L2/R2/Select no longer also pressing Shift/Alt/Pause (`GamepadKeys`). After `engine`. |
| `unity-package:inputsystem` | Unity's Input System, compiled for Android from source (a desktop build has its Android backend compiled out). |
| `safe-io` | Points the game's `File.Replace` calls at `core/unity/safe-io`, for storage without hard links. |
| `patches` | Compiles the core modules and the game's `patches/` into one assembly. |
| `mods` | BepInEx plugins, woven in at build time. |
| `il-patches` | The game's IL patches (`ilPatches`: shared modules, then its own), applied with the .NET Standard facades it references to the staged assemblies inside the conversion. Before `il2cpp`. |
| `il2cpp` | IL to C++. |
| `native` | C++ to `libil2cpp.so`. |
| `fmod-bridge` | Stages the depot's FMOD Mach-O (`fmod.macho`) for `libfmodbridge.so`, and compiles `libfmodstudio.so`, forwarding exactly the exports the game's assemblies import, on the device. After `il2cpp`. |
| `steam-stub` | Installs the APK's offline Steam API stub as the game's `libsteam_api.so` (again before every launch, so an app update reaches it). Its achievements and stats are `core/steam`'s. After `engine`. |
| `native-libs` | Installs the game's own native libraries (`nativeLibraries`) into it under the names its code loads. After `engine`. |
| `player-image` | The player image and its installation. |
| `content-retarget` | Addressables content (or `player.bundles`) retargeted to Android, in place. |
| `toolchain` | A native game's tools: the native toolchain and the .NET runtime, without Unity. |
| `recomp-lift` | A native game's program lifted to C++ on the device by `tools/x86-recomp`. |
| `recomp-build` | The lifted program, `core/x86-recomp`, `core/dualscreen` and the game's `recomp/*.cpp` compiled into `libgame.so` on the device, and installed with `recomp-launch.txt`. |

`acquire`, `engine`, `il2cpp`, `native` and `player-image` are required, in
that order; the other steps' places are checked too, and so are the game.json
fields they need. A native game's recipe is exactly `acquire`, `toolchain`,
`recomp-lift`, `recomp-build`. The list of steps lives in `Recipe.kt` and is mirrored by
`knownSteps` in `build.gradle.kts`; a test keeps the two in step. A new kind
of step is added in both, and run from `PortJob`.

What a game's installation is made of includes the versions of the
transformations its recipe uses (`Recipe.versions`: `GamepadKeys.VERSION`,
`FmodLibrary.VERSION`, the Metal image pipeline), so changing one rebuilds the
games that use it and no other.

## Native games

A game whose program is native code rather than a Unity player -- its own
engine, compiled for a desktop -- is ported by recompiling that program for
the device. `"recomp"` in game.json marks one, and its recipe is
`acquire`, `toolchain`, `recomp-lift`, `recomp-build` (`Recomp.kt`):

```json
"dataDir": "data",
"recomp": { "exe": "data/FTL.amd64", "cwd": "data" },
"recipe": ["acquire", "toolchain", "recomp-lift", "recomp-build"]
```

- `recomp-lift` runs `tools/x86-recomp` (x86-64 Linux ELF to C++) on the
  device, on the user's own copy of the program, with the runtime's
  replacement manifest and the game's own `recomp/replace.txt` and
  `recomp/fields.txt`.
- `recomp-build` compiles that C++ with the runtime (`core/x86-recomp`: the
  system calls, X11, GLX/OpenGL to GLES, ALSA to AAudio the program uses),
  `core/dualscreen` and the game's `recomp/*.cpp`, into `libgame.so`
  (`tools/x86-recomp/ondevice/build-recomp.sh`). Both are incremental.
- `dev.unative.shell.NativeGameActivity` runs it, reading
  `recomp-launch.txt` (the program, its directory, its home) that the build
  and every launch write.

The game's `recomp/` folder is the port's own code: `replace.txt` names the
game's functions its code replaces (by symbol), `fields.txt` the struct fields
and functions it reads and calls (resolved from the binary's DWARF and symbols
into `fields.h`), and its `*.cpp` the code itself -- see `core/x86-recomp/README.md`
and `games/ftl/` for a worked example, including a second screen drawn by the
game itself (`core/dualscreen`).

## The player

```json
"player": { "graphicsApis": [21], "hdrMode": 2, "shaders": "metal" }
```

| Field | |
| --- | --- |
| `graphicsApis` | Optional, default `[21]` (Vulkan). BuildSettings' graphics API list. |
| `hdrMode` | Optional. The HDR buffer format the player is told to use (`2` = R11G11B10); without it the game's own stands. |
| `shaders` | Optional. `"metal"` for a depot whose shaders are Metal only (a macOS build): every top-level serialized file is copied and its shaders recompiled to SPIR-V (`bundle-surgery vulkan-shaders`, with `libshadertool.so`), and the content is retargeted with `--convert-shaders`, reading the originals from `StreamingAssets/aa-metal`. Without it the depot must already carry Vulkan shaders, whose slice is extracted (Silksong's road). |
| `bundles` | Optional. For a game whose content is a plain tree of AssetBundles it loads by path rather than Addressables: the folder, relative to the data directory (`"StreamingAssets/Assets"`). Every file in it is a bundle, extension or not; `content-retarget` retargets them in place (`retarget-tree --all-files`) and there is no catalog to repoint. The game itself has to be pointed at the depot, `<game external>/depot/<dataDir>`, by an IL patch of its own (the shell exports the game's external directory as `UNATIVE_GAME_EXTERNAL`). |

A game without `player` is built exactly as Silksong always has been. A JSON
Addressables catalog (`catalog.json`, older Addressables) is repointed
location by location; a binary one (`catalog.bin`) has its one content root
patched.

## Engines

The engine follows the game: the Unity version in its `globalgamemanagers`
(or `unity.engineForGame`). It is fetched per game, under the game's own
storage (`games/<id>/unity`, dexed into `games/<id>/unity-dex`), so two games
on different engines never share one. Pinned, with their files' digests:
2022.3.62f2 (Cult of the Lamb), 6000.0.52f1 and 6000.0.61f1 (Silksong); any
other public release is looked up in Unity's release list.

What differs between Unity lines is data: `core/unity/engines/<line>.json`, read by `EngineProfile` (see its fields for what each key means; a missing key is 6000.0's value). A new line is a new file there:

| | 6000.0 | 2022.3 | 2017.4 |
| --- | --- | --- | --- |
| Engine built-in resources (module and image) | `Data/Resources/unity default resources` | `Data/unity default resources` | `Data/unity default resources` |
| Extra libil2cpp defines (`IL2CPP_DEFINES` for `build-il2cpp.sh`) | none | `-DIL2CPP_HAVE_GNU_STRERROR_R=1` | (own script) |
| Depot assemblies taken | all of `Managed` | only `ScriptingAssemblies.json`'s project assemblies (type 16) | all of `Managed`, which is also the class library |
| Editor archive read (progress bar only) | ~640 MB | ~810 MB | ~670 MB, nearly all of it |
| Converter | `il2cpp/build/deploy/il2cpp.dll` | the same | `il2cpp/build/il2cpp.exe` (.NET Framework; runs on the same runtime), with an empty `MonoBleedingEdge` beside it |
| Class library, `--dotnetprofile` | the editor's `unityaot-linux` | the same | the depot's own (.NET 3.5), `net20` |
| Native build | `build-il2cpp.sh`, with `baselib.a` | the same | `core/unity/engines/build-il2cpp-2017.4.sh`: no baselib, Boehm 7.4, C++11 against libc++, API 21 |
| Missing engine API | -- | -- | stubbed (`bundle-surgery stub-missing`), as UnityLinker would |
| Player Java API | `UnityPlayerForActivityOrService` | `UnityPlayer(Context, IUnityPlayerLifecycleEvents)` | `UnityPlayer(Context)`, `start`/`stop`/`pause`/`resume`/`quit` |
| Mono's `etc` in `Managed/etc` | no | no | yes; the engine's extracted copy is dropped after each new image |

A newer line builds like the nearest known one below it until shown otherwise.

## Settings

Launch-on-open and the cloud toggles are the launcher's, for every game. The
rest belong to a game, are kept per game, are offered only when its
`features` lists them, and are written to `game-settings.txt` in the game's
external files directory before every launch -- only the keys of the features
it has.

| Feature | Key(s) in game-settings.txt | Default |
| --- | --- | --- |
| `perf-overlay` | `perf_overlay`, `perf_overlay_mode` | off |
| `skip-intro` | `skip_intro` | off |
| `dualscreen` | `dualscreen_enabled` | on |
| `top-hud` | `dualscreen_show_top_hud` | off |
| `wide-aspect` | `wide_aspect` | off |
| `direct-present` | `direct_present` | on |
| `performance-mode` | `performance_mode` | on |
| `mods` | (the Mods screen) | |

Only one game runs at a time: the game's process records `<pid> <game id>`
in `files/game-process.txt`, and a launch of another game -- or of a build
completed after that process started -- stops it first.
