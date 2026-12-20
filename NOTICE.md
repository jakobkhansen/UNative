# Notices

This project is MIT-licensed (see `LICENSE`). The APK it produces also
redistributes third-party components, listed below with their licences.

## What the APK does not contain

Stated first because it is the point of the whole design:

* **No Unity engine code.** The APK links against `com.unity3d.player.*` without
  containing it — Unity's `classes.jar` is a compile-time `--lib` only, and the
  classes it references are dexed on the device and injected into the app's
  class loader at process start. `apkanalyzer dex packages --defined-only`
  reports **zero** classes defined in the `com.unity3d` package.
* **No game code, art or audio.** Silksong is © Team Cherry; Cult of the Lamb
  is © Massive Monster / Devolver Digital; FTL: Faster Than Light is © Subset
  Games. Nothing of any of them travels in the APK; it is downloaded from the
  user's own Steam depot (or GOG installer, or a copy they made), on their own
  device, with their own account. A native game's program is translated to
  C++ and compiled on that device from the user's own copy: the APK carries
  only the translator and the runtime, which are this project's own.
* **No Unity binaries.** `libunity.so`, `libmain.so` and `libil2cpp.so` are
  fetched or built on the device.
* **No Steam code.** `lib/arm64-v8a/libunsteamstub.so` is this project's own
  offline stand-in for the Steam API (installed into a game that needs one as
  `libsteam_api.so`); it does not redistribute Valve's library. Steam sign-in,
  depot download and cloud saves use JavaSteam, an independent open-source
  implementation of Steam's network protocol, not Valve's client or the
  Steamworks SDK.
* **No FMOD implementation, SDK headers or depot-generated export list.**
  `lib/arm64-v8a/libfmodbridge.so` is this project's own loader, and the few
  FMOD constants it needs are defined in its own source. The
  `libfmodstudio.so` forwarding library it serves is generated and compiled on
  the user's device from their own game's assemblies, and the FMOD
  implementation it loads comes from that user's depot, never from the APK.
* **No mods, and no BepInEx.** The `BepInEx` and `0Harmony` assemblies a plugin
  references are this project's own shims (`tools/unity/bepinex-shim`, MIT), not
  BepInEx's — the real ones assume a runtime loader that does not exist here.
  Plugins are files the user downloaded and put in the mods folder, and it is
  the user's own device that compiles them into their own build of the game.

## Redistributed in the APK

### Apache License 2.0

* **D8** (`assets/d8.zip`) — Copyright (c) The Android Open Source Project
* **AndroidX** (annotation, startup, tracing, core, activity, lifecycle,
  savedstate, emoji2, appcompat-resources and their support libraries) and
  **Jetpack Compose** (runtime, ui, foundation, animation, Material 3 and
  Material icons core) — Copyright (c) The Android Open Source Project
* **Coil** (image loading for the launcher's cover art) — Copyright (c) Coil
  Contributors
* **Kotlin standard library** and **kotlinx** (coroutines, serialization, io) —
  Copyright (c) JetBrains s.r.o. and Kotlin Programming Language contributors
* **Ktor** — Copyright (c) JetBrains s.r.o.
* **JetBrains Java Annotations** — Copyright (c) JetBrains s.r.o.
* **OkHttp** and **Okio** — Copyright (c) Square, Inc.
* **Apache Commons Compress** — Copyright (c) The Apache Software Foundation
* **ZXing** ("Zebra Crossing") — Copyright (c) ZXing authors

A copy of the Apache License 2.0 is at
<https://www.apache.org/licenses/LICENSE-2.0>.

### MIT License

* **.NET** — Copyright (c) .NET Foundation and Contributors. The Mono build of
  the .NET runtime for `android-arm64`, from
  `Microsoft.NETCore.App.Runtime.Mono.android-arm64`: the native libraries in
  `lib/arm64-v8a/` (`libmonosgen-2.0.so`, its components, and the
  `libSystem.*.so` shims) and the class library in `assets/mono-bcl/`. The
  launcher runs il2cpp, Roslyn and bundle-surgery on it, on the device.

  Upstream's own `LICENSE.TXT` and `THIRD-PARTY-NOTICES.TXT` are shipped
  beside the assemblies, in `assets/mono-bcl/`.
* **JavaSteam** and **JavaSteam Depot Downloader** — Copyright (c) Lossy and
  JavaSteam contributors
* **AssetsTools.NET** — Copyright (c) nesrak1
* **Mono.Cecil** — Copyright (c) Jb Evain
* **Iced** — Copyright (c) 2018-present iced project and contributors
* **AssetRipper.Primitives** — Copyright (c) AssetRipper contributors
* **SLF4J** — Copyright (c) QOS.ch

### BSD family

* **protobuf-java** — Copyright (c) Google Inc. — BSD 3-Clause
* **zstd-jni** — Copyright (c) Luben Karavelov — BSD 2-Clause
* **XZ for Java** — 0BSD

### Bouncy Castle Licence

* **Bouncy Castle** (`bcprov-jdk18on`) — Copyright (c) The Legion of the Bouncy
  Castle Inc. The Bouncy Castle Licence is an adaptation of the MIT licence;
  see <https://www.bouncycastle.org/licence.html>.

### Native libraries built from source (`lib/arm64-v8a/`)

| File | Contents | Licence | Copyright |
|---|---|---|---|
| `libshadertool.so` | This project's shader compiler (`tools/unity/shadertool`), linking the components below | MIT | This project |
| ↳ glslang, commit `2ff6f60` | GLSL/HLSL front end | BSD-3-Clause, with parts under BSD-2-Clause, MIT and Apache-2.0 (see its `LICENSE.txt`) | The Khronos Group Inc., 3Dlabs Inc. Ltd., Google Inc., LunarG Inc., ARM Limited and others |
| ↳ SPIRV-Tools, commit `1d0401c` | SPIR-V optimizer and validator | Apache-2.0 | Google LLC, The Khronos Group Inc., LunarG Inc. and contributors |
| ↳ SPIRV-Headers, commit `cb42dec` | SPIR-V headers | MIT-style Khronos licence | The Khronos Group Inc. |
| ↳ SPIRV-Cross, commit `aa217ae` | SPIR-V to GLSL | Apache-2.0 (the Apache-2.0 option of its Apache-2.0 / MIT dual licence); text in `assets/notices/SPIRV-Cross-LICENSE` | Arm Limited, Hans-Kristian Arntzen and contributors |
| ↳ HLSLcc, commit `3ea1fcd` | D3D11 bytecode translation path | MIT | 2012 James Jones; 2014-2016 Unity Technologies |
| ↳ bstrlib (inside HLSLcc) | String library | BSD-3-Clause | 2002-2008 Paul Hsieh |
| ↳ SMOL-V, commit `55000ef` | SPIR-V compression | MIT, or public domain at the user's choice | 2016-2024 Aras Pranckevičius |
| ↳ LLVM libc++ (from NDK r27c, linked statically) | C++ standard library | Apache-2.0 WITH LLVM-exception | The LLVM Project |
| `libmonojni.so`, `libdirectpresent.so`, `libfmodbridge.so`, `libunsteamstub.so` | This project's .NET host, presentation helper, FMOD loader and Steam API stand-in | MIT | This project |

The six source archives behind `libshadertool.so` are pinned by commit and
SHA-256 in `tools/unity/shadertool/CMakeLists.txt`; update this table whenever they
change.

### Assets

| Path | Contents | Licence |
|---|---|---|
| `assets/ondevice/bundle-surgery/` | bundle-surgery (this project, including the shared IL patch modules from `core/unity/il-patches`), AssetsTools.NET 3.0.0, Mono.Cecil 0.11.6 (with Mono.Cecil.Rocks), `classdata.tpk` | MIT; see below for `classdata.tpk` |
| `assets/ondevice/fmod/` | This project's FMOD forwarding-stub sources (`exports.S`, `export_table.c`), compiled on the device | MIT |
| `assets/ondevice/recomp/` | x86-recomp (this project) with Iced 1.21.0, and the sources of this project's `core/x86-recomp`, `core/dualscreen` and on-device build script, compiled on the device | MIT |
| `assets/notices/` | `LICENSE`, this file, `D8-LICENSE` (the licence of `d8.jar` and the libraries bundled into it, shipped beside `assets/d8.zip`) and `SPIRV-Cross-LICENSE` | — |

## Used only to build, not redistributed

| Component | Version | Licence |
|---|---|---|
| Android NDK (compiles `lib/arm64-v8a/` above) | 27.2.12479018 (r27c) | Android SDK terms |
| CMake | 3.22.1 | BSD-3-Clause |
| Python (glslang and SPIRV-Tools generate sources with it) | 3 | PSF-2.0 |

## Development tools in this repository, not part of the APK

| Tool | Depends on | Licence |
|---|---|---|
| `tools/unity/metal-probe` (diagnostic) | `glslc` (shaderc) and `spirv-val` (SPIRV-Tools), run as external commands | Apache-2.0 |
| Python tests and tools | Python standard library | PSF-2.0 |

Nothing from these is redistributed; the repository contains only this
project's source for them.

## A note on `classdata.tpk`

`assets/ondevice/bundle-surgery/classdata.tpk` is a type-package database that
AssetsTools.NET uses to deserialise Unity asset bundles whose type trees have
been stripped, as Silksong's are. It describes Unity's **serialisation layouts**
— class identifiers, field names and their types — and contains no Unity code,
no Unity assemblies and no game data. It is redistributed from the
AssetsTools.NET ecosystem under the MIT licence.

It is included because parsing a type-tree-stripped bundle is impossible
without it, and it is the same kind of artefact as a file-format description.
