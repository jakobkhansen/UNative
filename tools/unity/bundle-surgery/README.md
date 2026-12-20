# bundle-surgery

A .NET 8 command-line tool that rewrites Unity serialized files, bundles and
assemblies so a desktop build's data loads in an Android player. The launcher
carries the Release build in the APK (`assets/ondevice/bundle-surgery/`, staged
by `stageBundleSurgery` in `app/build.gradle.kts`) and runs it on the device;
a PC runs the same build.

```sh
make surgery      # dotnet build -c Release tools/unity/bundle-surgery/BundleSurgery.csproj
dotnet tools/unity/bundle-surgery/bin/Release/net8.0/BundleSurgery.dll   # usage
```

## Layout

| Path | |
| --- | --- |
| `Program.cs` | Entry point, usage text and command dispatch |
| `Surgery.cs` | Helpers every command shares (class database, bundle detection, safe replace) |
| `UnityFs.cs` | Raw UnityFS layout: byte-level retarget and repacking with the source's blocks |
| `Commands/` | One file per command or family of commands |
| `Shaders/` | Metal/D3D11 to Vulkan conversion through libshadertool (`tools/unity/shadertool`) |
| `tests/` | Python unittests with synthetic fixtures |
| `../../../core/unity/il-patches/<name>/` | The shared IL patch modules, compiled in by the csproj |
| `GamePatches/` | Builds each game's own IL patches (`games/<name>/il-patches/`) into an assembly of its own |

## Commands

| Command | Used by |
| --- | --- |
| `extract-vulkan-android <in> <out>` | Player image of a depot that already ships Vulkan |
| `retarget-tree <src> <dst>` | Content retarget, Vulkan slice. Unchanged by the flags below |
| `retarget-tree <src> <dst> --all-files` | The same over every file, for AssetBundles without a `.bundle` extension (game.json `player.bundles`) |
| `retarget-tree <src> <dst> --convert-shaders [--originals <dir>]` | Content retarget with shader recompilation (a depot without Vulkan shaders). The original of every converted bundle is kept under `<dir>` and is the input of every later run |
| `vulkan-shaders <in> <out>` | Player image of a Metal/D3D11 depot |
| `set-unity-version <file> <version>` | Player image |
| `set-graphics-apis <globalgamemanagers> <ids>` | Player image (`21` = Vulkan) |
| `set-build-version <globalgamemanagers> <version>` | Player image |
| `set-hdr-mode <globalgamemanagers> <mode>` | Player image (`2` = R11G11B10) |
| `patch-catalog-path <in> <out> <abs-path>` | Addressables catalog |
| `redirect-file-replace <Assembly-CSharp.dll> <SafeIo.dll>` | `safe-io` step (`core/unity/safe-io`) |
| `add-facades <asm-dir> <facades-dir>` | IL2CPP staging of a game whose assemblies need .NET facades |
| `patch-game <asm-dir> [--module <name>]... [--plugin <dll>]...` | IL2CPP staging: the engine line's and game's shared modules, then the game's own patch assembly |
| `stub-missing <asm-dir> <reference-dir>` | IL2CPP staging on an engine line without UnityLinker (2017.4): throwing stubs for the engine types and members the assemblies use and the Android engine lacks, shaped after `<reference-dir>` (the depot's own assemblies) |
| `native-exports <asm-dir> <library> <out>` | `fmod-bridge` step: `X(name, index)` lines for `fmod_exports.inc` |
| `shader-report <file> [--programs]`, `sampler-probe <file>`, `metal-probe <in> <out-dir>` | Diagnostics |

Shader recompilation loads libshadertool from `$SHADERTOOL` (on the device
`<nativeLibraryDir>/libshadertool.so`). `UNATIVE_SHADER_DUMP=<dir>` keeps
every converted variant's SMOL-V (and, for Metal input, the generated HLSL);
`SHADERTOOL_DUMP=<dir>` makes libshadertool write the GLSL of every program
that fails. Never commit either output.

## A game's IL patches

`patch-game` runs, in order, the shared modules named with `--module`
(`IIlPatchModule` implementations in `core/unity/il-patches/<name>/`, compiled into
this tool and found by reflection) and then every `IGamePatches` in the
assemblies given with `--plugin`. A game's own patches
(`games/<name>/il-patches/*.cs`) are not compiled into this tool:
`GamePatches/GamePatches.csproj`, run by `make surgery` through
`GamePatches/build-game-patches.sh`, builds them into
`bin/games/<id>/IlPatches.dll`, which Gradle stages into the game's assets.
So changing one game's patches changes that game's build and no other, and
the tool itself names no game. `GamePatchContext.GameAssemblies` lists the
game's own assemblies for a module that has to look through all of them. `GamePatchContext.Patch` loads, patches and
writes back one assembly; `AssemblyMethod` imports a method of the port's own
runtime assembly for the patch to call; `Il` has the Cecil helpers.

## Testing on a PC

Build libshadertool for the host (`make shadertool`; on Windows from a Visual
Studio developer environment matching dotnet's architecture, which yields
`shadertool.dll`), then:

```sh
SHADERTOOL=$HOME/.cache/unative/build/shadertool-host/libshadertool.so \
  dotnet tools/unity/bundle-surgery/bin/Release/net8.0/BundleSurgery.dll \
  vulkan-shaders "<depot>/<Game>.app/Contents/Resources/Data/sharedassets0.assets" /tmp/out.assets
python -m unittest discover -s tools/unity/bundle-surgery/tests
python -m unittest discover -s tools/unity/metal-probe
```

`test_metal_shader.py` is skipped unless `SHADERTOOL` is set. The others need
the Release build. Inputs and outputs derived from a depot stay outside the
repository.
