# UNative.Launcher

The app. An Android library module, built into an AAR and packaged into the
APK by `tools/depot-to-apk/build.sh`.

It is not a menu in front of the game — it is what builds the game. On first
run it fetches Unity's toolchain, signs in to Steam, downloads the user's own
depot, converts the game's assemblies to C++, compiles them with clang, and
assembles the player image, all on the device.

## Layout

```
app/src/main/
├── kotlin/dev/unative/launcher/
│   ├── HomeActivity.kt         # the front door: game covers, search, filter (Compose)
│   ├── GamePageActivity.kt     # one game: Play/Port, cloud saves, its settings, mods, uninstall
│   ├── SettingsActivity.kt     # accounts, cloud-save toggles, storage, logs, licences
│   ├── PlayShortcutActivity.kt # where a home-screen shortcut lands
│   ├── GameLauncher.kt         # starting a game: checks, cloud pull/push, DLC, the game's process
│   ├── LauncherUi.kt           # theme and the gamepad-first controls the screens share
│   ├── SetupActivity.kt        # porting flow: where are the game's files, then one button
│   ├── BuildService.kt         # runs a port in the background (":porter"), under a notification
│   ├── PortJob.kt              # the port itself: the game's recipe, step by step
│   ├── BuildStatus.kt          # files/build-status.json: how far the build has got, for the screens
│   ├── LoginActivity.kt        # Steam sign-in, incl. QR
│   ├── SteamConnection.kt      # the one Steam session cloud saves, DLC, achievements and the library share
│   ├── SteamPresence.kt        # "Playing <game>" on the Steam profile while a game runs (a service)
│   ├── UnityFetcher.kt         # Unity's editor pieces and Android module
│   ├── UnityDex.kt             # dexes Unity's player classes on the device
│   ├── ToolchainFetcher.kt     # clang + NDK sysroot
│   ├── MonoRuntime.kt          # .NET for android-arm64 (bionic)
│   ├── DepotFetcher.kt         # the game, from Steam, via JavaSteam
│   ├── Il2cppConverter.kt      # IL -> C++
│   ├── NativeBuild.kt          # C++ -> libil2cpp.so
│   ├── PlayerImage.kt          # assembles the player image and data package
│   ├── PackageCompiler.kt      # compiles the port's patches and the Input System
│   └── Toolchain.kt            # running fetched binaries at all (see targetSdk 28)
├── java/dev/unative/dualscreen/   # the presentation the DualScreen patch drives
└── assets/ondevice/                # the patch sources and build script shipped to the device
```

## Building

Normally not directly — `make dev` builds this and packages it in one step.
On its own:

```bash
cd src/UNative.Launcher
java -classpath "<player-module>/Tools/gradle/lib/gradle-launcher-8.11.jar" \
     org.gradle.launcher.GradleMain :app:assembleRelease :app:collectRuntimeDeps
```

No Gradle wrapper is checked in; the Android player module carries Gradle
8.11, which is what the build uses. `collectRuntimeDeps` materialises the
runtime classpath so the packaging step can dex it, and unpacks each AAR's
resources (`runtime-deps/aar-res/`) with the list of packages that need an R
class, which `build.sh` compiles and links (Compose and Material 3 look their
own resources up at runtime).

## Notes

- **The APK contains no Unity classes.** This module compiles against
  `classes.jar` as a library only; `UnityDex` dexes it on the device and
  injects the result into the app's class loader from
  `UNativeApp.attachBaseContext`, before any activity is loaded.
- **targetSdk 28 is load-bearing.** `untrusted_app_27` is the only SELinux
  domain that permits `execute_no_trans` on app data, which is what lets the
  fetched clang and .NET run at all.
- **The patches are C# source**, compiled on the device against the depot's
  own assemblies, which is what gives them typed access to the game's classes.
