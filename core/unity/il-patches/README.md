# Shared IL patch modules

Cecil rewrites that are not about one game: a fix for an engine line's own
player, for a middleware library on Android, for Windows-only API. Each module
is a folder here with one `IIlPatchModule` (its `Name` is the folder's name),
compiled into bundle-surgery and applied by `patch-game --module <name>` to
the game's staged assemblies before IL2CPP converts them, before the game's
own `il-patches/`.

A game opts in with `game.json` `"ilPatches": {"core": [names]}`; an engine
line applies its modules to every game on it (`core/unity/engines/<line>.json`
`"ilPatches"`). A module looks through every assembly the game brought
(`GamePatchContext.GameAssemblies`), reports what it changed, and changes
nothing in a game that does not have what it fixes.

| Module | What it fixes |
| --- | --- |
| `argb32-textures` | Runtime `Texture2D`s made as ARGB32 are made as RGBA32 (an engine line whose Vulkan upload swaps ARGB32's channels). |
| `incontrol-android` | InControl on Android: its platform string, the Xbox-style pads' Menu/View as Start/Back, and L2/R2 read as the buttons they arrive as. |
| `screen-resolutions` | `Screen.resolutions` is empty on Android; reads get the screen's exact integer fractions and its own size instead. |
| `streaming-assets` | `Application.streamingAssetsPath` reads go to `<data folder>/StreamingAssets` in the game's files (`UNATIVE_GAME_DATA`), for games that read StreamingAssets with System.IO. |
| `stringbuilder-length` | Obfuscator output that calls `String::get_Length` on a `StringBuilder`, which IL2CPP cannot compile. |
| `windows-imports` | P/Invokes into Windows' UI libraries (user32, gdi32, shell32, ...) become no-ops. |

Rules, the same as for everything under `core/`: nothing here names a game.
A fix that is only true of one game belongs in that game's `il-patches/`.
Check a module on the PC against a copy of a game's assemblies:

```sh
dotnet tools/unity/bundle-surgery/bin/Release/net8.0/BundleSurgery.dll patch-game <copy of Managed> --module <name>
```
