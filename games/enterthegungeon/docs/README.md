# Enter the Gungeon

Unity 2017.4.27f1, .NET 3.5 (Mono 2.x "net20" profile), Windows depot 311691
(x86; only its IL and data are used). Built with the generic 2017.4 engine line
(`core/unity/engines/2017.4.json`, which also applies the `argb32-textures` IL patch
module) and these game-specific pieces:

| | |
| --- | --- |
| `game.json` | Steam depot, `player.bundles` (the game's content is a plain AssetBundle tree, `StreamingAssets/Assets`, retargeted in place by `content-retarget`), `ilPatches`, `nativeLibraries` and the recipe. No `cloud` section: Steam's Auto-Cloud rules describe its saves. |
| `ilPatches.core` | Shared modules (`core/unity/il-patches/`): `streaming-assets` (the asset bundles, `version.txt` and the sound banks are read from the depot with System.IO), `screen-resolutions` (an empty `Screen.resolutions` made `Pixelator.Start` throw before it started the fog-of-war coroutine, so every level was black), `windows-imports` (cursor clipping and window resizing in user32), `incontrol-android` (pad profiles, Start/Back, triggers), `stringbuilder-length` (the obfuscator's string decryption). |
| `il-patches/` | The game's own: the wmplayer.exe kiosk button does nothing, and `GameManager.Awake` applies the saved resolution on Android too (it did only on Windows, Linux and Metro). |
| `nativeLibraries` | `wwise2017` (`core/unity/native/wwise2017`), the Wwise 2017.2 stand-in, installed as `libAkSoundEngine.so`. |

No Steam stub: the game picks Steam only when `steam_api.dll` sits beside its
data folder, which on Android it never does. No C# patches assembly.

The 2017.4 Android engine lacks `UnityEngine.MovieTexture` and
`WWW.GetMovieTexture`, which the game references; the engine line's
`stubMissingApi` has bundle-surgery `stub-missing` give them throwing stubs.

The original analysis of the game (P/Invokes, Wwise, hazards) is outside the
repository; nothing extracted from the game is committed.
