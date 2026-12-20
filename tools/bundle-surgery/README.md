# bundle-surgery

A .NET 8 command-line tool that rewrites Unity serialized files, bundles and
assemblies so a desktop build's data loads in an Android player. The launcher
carries the Release build in the APK (`assets/ondevice/bundle-surgery/`, staged
by `stageBundleSurgery` in `app/build.gradle.kts`) and runs it on the device;
a PC runs the same build.

```sh
make surgery      # dotnet build -c Release tools/bundle-surgery/BundleSurgery.csproj
dotnet tools/bundle-surgery/bin/Release/net8.0/BundleSurgery.dll   # usage
```

## Layout

| Path | |
| --- | --- |
| `Program.cs` | Entry point, usage text and command dispatch |
| `Surgery.cs` | Helpers every command shares (class database, bundle detection, safe replace) |
| `UnityFs.cs` | Raw UnityFS layout: byte-level retarget and repacking with the source's blocks |
| `Commands/` | One file per command or family of commands |
| `Shaders/` | Metal/D3D11 to Vulkan conversion through libshadertool (`tools/shadertool`) |
| `tests/` | Python unittests with synthetic fixtures |
| `../../games/<name>/il-patches/` | A game's own IL patches, compiled in by the csproj |

## Commands

| Command | Used by |
| --- | --- |
| `extract-vulkan-android <in> <out>` | Player image of a depot that already ships Vulkan (Silksong) |
| `retarget-tree <src> <dst>` | Content retarget, Vulkan slice (Silksong). Unchanged by the flags below |
| `retarget-tree <src> <dst> --all-files` | The same over every file, for AssetBundles without a `.bundle` extension (game.json `player.bundles`) |
| `retarget-tree <src> <dst> --convert-shaders [--originals <dir>]` | Content retarget with shader recompilation (Cult of the Lamb). The original of every converted bundle is kept under `<dir>` and is the input of every later run |
| `vulkan-shaders <in> <out>` | Player image of a Metal/D3D11 depot |
| `set-unity-version <file> <version>` | Player image |
| `set-graphics-apis <globalgamemanagers> <ids>` | Player image (`21` = Vulkan) |
| `set-build-version <globalgamemanagers> <version>` | Player image |
| `set-hdr-mode <globalgamemanagers> <mode>` | Player image (`2` = R11G11B10) |
| `patch-catalog-path <in> <out> <abs-path>` | Addressables catalog |
| `redirect-file-replace <Assembly-CSharp.dll> <SafeIo.dll>` | `safe-io` step (`core/safe-io`) |
| `add-facades <asm-dir> <facades-dir>` | IL2CPP staging of a game whose assemblies need .NET facades |
| `patch-game <game-id> <asm-dir>` | `il-patches` step |
| `stub-missing <asm-dir> <reference-dir>` | IL2CPP staging on an engine line without UnityLinker (2017.4): throwing stubs for the engine types and members the assemblies use and the Android engine lacks, shaped after `<reference-dir>` (the depot's own assemblies) |
| `native-exports <asm-dir> <library> <out>` | `fmod-bridge` step: `X(name, index)` lines for `fmod_exports.inc` |
| `shader-report <file> [--programs]`, `sampler-probe <file>`, `metal-probe <in> <out-dir>` | Diagnostics |

Shader recompilation loads libshadertool from `$SHADERTOOL` (on the device
`<nativeLibraryDir>/libshadertool.so`). `UNITYNATIVE_SHADER_DUMP=<dir>` keeps
every converted variant's SMOL-V (and, for Metal input, the generated HLSL);
`SHADERTOOL_DUMP=<dir>` makes libshadertool write the GLSL of every program
that fails. Never commit either output.

## A game's IL patches

`patch-game <id>` runs the `IGamePatches` implementation whose `GameId` is
`<id>` (`Commands/PatchGame.cs`). Each lives in `games/<name>/il-patches/*.cs`;
the csproj compiles those in and the registry finds them by reflection, so
the tool itself names no game. `GamePatchContext.Patch` loads, patches and
writes back one assembly; `AssemblyMethod` imports a method of the port's own
runtime assembly for the patch to call; `Il` has the Cecil helpers.

## Testing on a PC

Build libshadertool for the host (`make shadertool`; on Windows from a Visual
Studio developer environment matching dotnet's architecture, which yields
`shadertool.dll`), then:

```sh
SHADERTOOL=$HOME/.cache/unitynative/build/shadertool-host/libshadertool.so \
  dotnet tools/bundle-surgery/bin/Release/net8.0/BundleSurgery.dll \
  vulkan-shaders "<depot>/<Game>.app/Contents/Resources/Data/sharedassets0.assets" /tmp/out.assets
python -m unittest discover -s tools/bundle-surgery/tests
python -m unittest discover -s tools/metal-probe
```

`test_metal_shader.py` is skipped unless `SHADERTOOL` is set. The others need
the Release build. Inputs and outputs derived from a depot stay outside the
repository.
