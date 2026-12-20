# Enter the Gungeon

Unity 2017.4.27f1, .NET 3.5 (Mono 2.x "net20" profile), Windows depot 311691
(x86; only its IL and data are used). Built with the generic 2017.4 engine line
(`core/engines/2017.4.json`) and these game-specific pieces:

| | |
| --- | --- |
| `game.json` | Steam depot, `player.bundles` (the game's content is a plain AssetBundle tree, `StreamingAssets/Assets`, retargeted in place by `content-retarget`), `ilPatches`, `nativeLibraries` (the Wwise stand-in) and the recipe. |
| `il-patches/` | Cecil patches, compiled into bundle-surgery (`patch-game enterthegungeon`): `Screen.resolutions` is never empty (it is on Android, and `Pixelator.Start` threw before starting the fog-of-war coroutine, leaving every level black); runtime ARGB32 textures are RGBA32; the Android pad profiles' Menu/View are Start/Back; `Application.streamingAssetsPath` reads go to the depot (`$UNITYNATIVE_GAME_EXTERNAL/depot/EtG_Data/StreamingAssets`, so the asset bundles, `version.txt` and the sound banks are real files); InControl's platform string is `SystemInfo.operatingSystem` (so its Android pad profiles match); every `user32.dll` import is a no-op (cursor clipping, window resizing); the wmplayer.exe kiosk button does nothing; the obfuscator's `String::get_Length` on a `StringBuilder` becomes `StringBuilder::get_Length` (IL2CPP's C++ does not compile the original). |
| `native/akwwise/` | The Wwise 2017.2 stand-in installed as `libAkSoundEngine.so`: all 1008 `CSharp_*` exports of the Unity integration, a runtime interpreter for the game's own `Init.bnk`/`SFX.bnk` (events, containers, RTPCs, states, interactive music) with ADPCM and Wwise-Vorbis decoding, and AAudio output. `standin/` is a copy of the standalone wwise-standin project; see `standin/README.md`. |

No Steam stub: the game picks Steam only when `steam_api.dll` sits beside its
data folder, which on Android it never does. No C# patches assembly.

The 2017.4 Android engine lacks `UnityEngine.MovieTexture` and
`WWW.GetMovieTexture`, which the game references; the engine line's
`stubMissingApi` has bundle-surgery `stub-missing` give them throwing stubs.

The original analysis of the game (P/Invokes, Wwise, hazards) is outside the
repository; nothing extracted from the game is committed.
