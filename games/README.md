# Games

Every game Unity Native can port is a folder here. The launcher's main screen
lists them, and everything the build needs to know about a game comes from its
folder. Nothing game-specific belongs in the launcher's Kotlin.

```
games/<name>/
  game.json        what the game is and how it is built (below)
  icon.png         shown on the main screen
  patches/         C# compiled on the device into the game (see core/patches/README.md)
    entrypoints.json
    dualscreen/    what this game draws on a second screen, if it has one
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
    "steam": { "appId": 1030300, "depotId": 1030303, "os": "linux", "branch": "public" },
    "gog": { "productId": "1558393671", "installerPrefix": "data/noarch/game/" }
  },
  "cloud": { "steam": { "root": "%WinAppDataLocalLow%Team Cherry/Hollow Knight Silksong/" } },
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
| `dataDir` | The depot's `<Game>_Data` folder. |
| `unity.engineForGame` | Optional. Maps the Unity version the game was made with to the engine to build it with, when Unity does not publish the game's own (a private branch build, for example). |
| `stores.steam` | Optional. The app, the depot to download and its `os` (`linux`, `windows` or `macos`). |
| `stores.gog` | Optional. The product and the path of the game inside its offline installer. |
| `cloud.steam.root` | Optional. Where Steam Cloud keeps the saves, as the desktop client names it. |
| `patches.assembly` | The assembly the patches compile into. |
| `patches.core` | The shared modules from `core/patches/` compiled in with the game's own. |
| `features` | Which per-game options the launcher offers. |
| `recipe` | The build, step by step: `"standard"` for `core/recipes/standard.json`, or a list. |

## Recipes

Every port is the same formula: get the game's files, fetch the Unity engine,
convert the game's code to C++ with IL2CPP, compile it on the device, and
assemble the player. A game adds steps around that where it needs them.

| Step | |
| --- | --- |
| `acquire` | The game's files: a Steam download, a GOG installer, or a folder copy. |
| `engine` | Unity's Android player and IL2CPP, the player's dex, the native toolchain, the .NET runtime. |
| `unity-package:inputsystem` | Unity's Input System, compiled for Android from source (a desktop build has its Android backend compiled out). |
| `safe-io` | Points the game's `File.Replace` calls at `core/safe-io`, for storage without hard links. |
| `patches` | Compiles the core modules and the game's `patches/` into one assembly. |
| `mods` | BepInEx plugins, woven in at build time. |
| `il2cpp` | IL to C++. |
| `native` | C++ to `libil2cpp.so`. |
| `player-image` | The player image and its installation. |
| `content-retarget` | Addressables content retargeted to Android, in place. |

`acquire`, `engine`, `il2cpp`, `native` and `player-image` are required, in
that order. The list of steps lives in `Recipe.kt` and is mirrored by
`knownSteps` in `build.gradle.kts`; a test keeps the two in step. A new kind
of step is added in both, and run from `SetupActivity`.
