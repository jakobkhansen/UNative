#!/usr/bin/env bash
# Assemble the APK: manifest, resources, dex, sign.
#
# The APK contains no game content and nothing Unity-made. It is the app that
# builds the game, and it does that on the device: the engine, the player
# classes, the toolchain and the user's own depot are all fetched there, and
# libil2cpp.so is compiled there from the depot's own assemblies.
#
# This once did that work on a PC too, as steps 1-4 -- stage the assemblies,
# IL -> C++, compile, build the player image. The device does all of it now,
# so those steps were dead weight and are gone; what is left is the two steps
# that make the APK itself.
#
# Usage:
#   bash tools/depot-to-apk/build.sh              # both steps
#   STEPS=6 bash tools/depot-to-apk/build.sh      # repackage only
#
#   5  apk_shell         manifest + resources + classes.dex
#   6  package           zip + align + sign
#
# Required (override any of these):
#   AP           Unity's Android player module (see `make player`)
#   ANDROID_SDK  build-tools + platforms
#
# Everything lands in $OUT, except the signed APK, which lands in $APK_DIR.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

ANDROID_SDK="${ANDROID_SDK:-$HOME/Android/Sdk}"
# Outside the checkout: the staging tree carries game data lifted out of the
# depot. dev.sh exports this, so the default here only matters when build.sh
# is run on its own.
BUILD_ROOT="${BUILD_ROOT:-${UNATIVE_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/unative}/build}"
OUT="${OUT:-$BUILD_ROOT/depot-apk}"
# Where the signed APK is dropped, as opposed to where it is assembled. The
# working tree above holds the staging directory, which carries game data
# lifted out of the depot -- that cannot live in the checkout. The finished
# APK has no game data in it at all, so it can, and it is the one artefact
# anybody actually wants to reach for.
APK_DIR="${APK_DIR:-$REPO_ROOT/build}"
STEPS="${STEPS:-5,6}"

PKG="${PKG:-com.jakobkhansen.unative}"
APP_LABEL="${APP_LABEL:-UNative}"
# The version the engine reports, which every serialized file is normalised to:
# the game's files may carry another (the game before its 6000.0.61f1 update
# was stamped with an internal 6000.0.50f1 branch, and is built with
# UNITY_VERSION=6000.0.52f1). Must be the engine fetch-unity.sh fetched.
UNITY_VERSION="${UNITY_VERSION:-6000.0.61f1}"
# GraphicsDeviceType: 21=Vulkan. Android has no OpenGLCore(17), which is what a
# Linux build leaves behind.
GFX_APIS="${GFX_APIS:-21}"
ANDROID_API="${ANDROID_API:-33}"

# targetSdkVersion, deliberately *not* ANDROID_API (which is the native
# compile target and stays current).
#
# The on-device build has to run a compiler, and Android decides whether a
# process may exec() a file it wrote itself from the app's targetSdkVersion.
# The mapping lives in seapp_contexts: targetSdk >= 29 lands in the
# "untrusted_app" SELinux domain, 26-28 in "untrusted_app_27". Only the latter
# carries
#
#     allow untrusted_app_27 app_data_file:file execute_no_trans;
#
# so at 29 or above every exec of a fetched toolchain binary fails with
# EACCES, no matter what the file's mode bits say. 28 is the highest value
# that keeps the permission -- the same reason Termux pins targetSdk 28.
#
# The alternative is shipping the toolchain inside lib/arm64-v8a/, which the
# installer extracts to an executable directory; that would mean carrying
# a few hundred MB of clang in an APK whose whole point is to be small.
TARGET_SDK="${TARGET_SDK:-28}"

# Debug builds get android:debuggable, which is what lets `run-as` open a
# shell inside the app's own uid and SELinux domain -- the only practical way
# to iterate on the toolchain staging without a rebuild per attempt.
DEBUGGABLE="${DEBUGGABLE:-0}"

# Where the Addressables content ends up on the device. The catalog keeps its
# content root as a single length-prefixed string, stored once and shared by
# every location, so repointing that one string in step 4 moves the whole
# content set -- which is far too large to ship inside the APK.
CONTENT_ROOT="${CONTENT_ROOT:-/data/user/0/$PKG/files/aa}"

log()  { printf '\033[36m[forge]\033[0m %s\n' "$*" >&2; }
warn() { printf '\033[33m[forge] WARN:\033[0m %s\n' "$*" >&2; }
fail() { printf '\033[31m[forge] FAIL:\033[0m %s\n' "$*" >&2; exit 1; }
# Where the launcher's build output lands. Both the shell step and the
# packaging step need it -- one for the classes, the other for the native
# libraries that come with them -- so it is resolved once, here.
LAUNCHER_OUT="$REPO_ROOT/src/UNative.Launcher/app/build/outputs"
LAUNCHER_AAR="${LAUNCHER_AAR:-$LAUNCHER_OUT/aar/app-release.aar}"
LAUNCHER_DEPS="${LAUNCHER_DEPS:-$LAUNCHER_OUT/runtime-deps}"

# ── The app's own version, as Android sees it ───────────────────────────────
#
# VERSION at the repo root is the single source of truth, so bumping a release
# is a one-line commit and CI reads the same file to name the tag.
#
# A semantic version may carry a prerelease suffix (0.2.0-rc.1). versionName
# takes it verbatim; versionCode must be a plain increasing integer, so it is
# derived as major*10000 + minor*100 + patch. That keeps increasing as long as
# minor and patch stay below 100, which is checked rather than assumed.
#
# The suffix deliberately does NOT change versionCode: 0.2.0-rc.1 and 0.2.0
# are the same integer, so installing the final build over the candidate reads
# as an update rather than the downgrade Android would refuse.
if [[ -z "${VERSION_NAME:-}" ]]; then
    if [[ -f "$REPO_ROOT/VERSION" ]]; then
        VERSION_NAME="$(tr -d ' \t\r\n' < "$REPO_ROOT/VERSION")"
    else
        VERSION_NAME="0.0.0"
    fi
fi

# The APK's filename, which is what a person downloading it sees.
#
# Named after the project and its version rather than the application id: a
# file called com.jakobkhansen.unative.apk says nothing useful in a downloads
# folder, and says nothing at all about which build it is. VERSION at the repo
# root is the single source of truth, and dev.sh and the Makefile derive the
# same name from the same file.
APK_NAME="${APK_NAME:-UNative-$VERSION_NAME.apk}"

if [[ -z "${VERSION_CODE:-}" ]]; then
    _core="${VERSION_NAME%%-*}"
    IFS='.' read -r _maj _min _pat <<< "$_core"
    _maj="${_maj:-0}"; _min="${_min:-0}"; _pat="${_pat:-0}"
    [[ "$_maj" =~ ^[0-9]+$ && "$_min" =~ ^[0-9]+$ && "$_pat" =~ ^[0-9]+$ ]] \
        || fail "VERSION '$VERSION_NAME' is not major.minor.patch[-prerelease]"
    (( _min < 100 && _pat < 100 )) \
        || fail "VERSION '$VERSION_NAME': minor and patch must be below 100, or versionCode stops increasing"
    VERSION_CODE=$(( _maj * 10000 + _min * 100 + _pat ))
fi

should_run() { case ",$STEPS," in *",$1,"*) return 0 ;; *) return 1 ;; esac; }

# A path as the tools themselves will read it. Git Bash rewrites /c/... paths
# on a command line for a native program, but not inside a file the program
# reads, such as d8's argument file.
native_path() {
    if command -v cygpath >/dev/null 2>&1; then cygpath -w "$1"; else printf '%s\n' "$1"; fi
}

# Android's build-tools ship .bat wrappers on Windows and bare executables
# everywhere else, so the same name is not directly runnable in both places.
# Resolving it here keeps one script usable from Git Bash, Linux and Termux.
bt_tool() {
    local dir=$1 name=$2 c
    for c in "$dir/$name" "$dir/$name.exe" "$dir/$name.bat"; do
        [[ -f "$c" ]] && { printf '%s\n' "$c"; return 0; }
    done
    fail "no $name under $dir"
}

# The Android player module. dev.sh resolves this -- from a Unity install if
# there is one, otherwise from the module fetched by `make player` -- and
# exports it, because the two are interchangeable here and only the caller
# knows which exists. Falls back to the Unity layout when run directly.
AP="${AP:-$UNITY_DIR/PlaybackEngines/AndroidPlayer}"
VARIATION="$AP/Variations/il2cpp/Release"
# ─── Step 5: the APK shell ──────────────────────────────────────────────────
#
# Unity's classes.jar contains the player but no activity to host it; the
# Editor generates that into the Gradle project. The shell's own
# PlayerActivity does that job instead (see shell/PlayerActivity.java).
#
# One shell serves every engine a game may use. It is compiled once, against
# the Unity 6 player module in $AP, and binds at runtime to whichever player
# classes the game's process was given (UnityDex grafts that game's own
# classes.jar on at start). It must therefore also compile against the other
# engines' jars; CHECK_PLAYER_JARS lists them (colon-separated), and defaults
# to the Unity 2022.3 module (e.g. fetched for Cult of the Lamb) when it is present.
# tools/unity/patches/test.ps1 runs the Unity 6 build of the shell against each.
#
# The manifest below is the same for both engines: they read the same
# optional unity.* meta-data (none of which is set, so both take their
# defaults), need the same game_view_content_description string, and accept
# the same activity attributes. What cannot be shared is the process: an
# engine, once loaded, stays loaded, so the game activity's process runs one
# game for its whole life (GameActivity.claimProcess; the launcher ends it
# before starting a different game).
#
# The launcher is merged in here too, when its AAR has been built. There is no
# Gradle in this pipeline, so the parts AGP would normally do are done by hand:
# unpack the AAR, compile its resources alongside ours -- and those of the
# AARs it depends on (Compose, Material 3, androidx), from runtime-deps/aar-res
# -- generate the R class for each of their packages with the same IDs (aapt2
# --extra-packages), and dex its classes together with the runtime JARs its
# dependencies need. Build it with:
#
#   cd src/UNative.Launcher && gradle :app:assembleRelease :app:collectRuntimeDeps
#
# Without it the APK still builds and boots straight into the game, which is
# what the on-device pipeline wants -- it has no Kotlin toolchain.
step_5_apk_shell() {
    log "step 5: building the APK shell"
    local sh="$OUT/shell" bt android_jar jdk launcher_aar launcher_deps
    bt=$(find "$ANDROID_SDK/build-tools" -maxdepth 1 -mindepth 1 -type d | sort -V | tail -1)
    [[ -d "$bt" ]] || fail "no build-tools under $ANDROID_SDK/build-tools"
    android_jar=$(find "$ANDROID_SDK/platforms" -name android.jar | sort -V | tail -1)
    [[ -f "$android_jar" ]] || fail "no android.jar under $ANDROID_SDK/platforms"
    jdk="${JDK:-$AP/OpenJDK}/bin"

    launcher_aar="$LAUNCHER_AAR"
    launcher_deps="$LAUNCHER_DEPS"

    rm -rf "$sh"; mkdir -p "$sh/res/values" "$sh/javaout" "$sh/dex"

    local have_launcher=0
    if [[ -f "$launcher_aar" ]]; then
        have_launcher=1
        # From empty: unzip -o adds and overwrites but never deletes, so an asset
        # moved or removed in the launcher would otherwise ship on in every APK
        # (a patch moved between core modules compiled twice on the device).
        rm -rf "$sh/aar"
        mkdir -p "$sh/aar"
        ( cd "$sh/aar" && unzip -qo "$launcher_aar" )
        log "  launcher: $launcher_aar ($(ls "$launcher_deps"/*.jar 2>/dev/null | wc -l) runtime JARs)"
    else
        log "  launcher: not built, the APK will boot straight into the game"
    fi

    # With the launcher present it owns the app icon and the game is reached
    # through it; without it the game has to be launchable on its own.
    local game_filter="" launcher_block="" app_attrs=""
    if (( DEBUGGABLE )); then
        app_attrs='android:debuggable="true"'
    fi
    if (( have_launcher )); then
        app_attrs="$app_attrs"' android:name="dev.unative.launcher.UNativeApp" android:appCategory="game"'
        # The launcher screens sit in their own process so that the game
        # calling System.exit on quit does not take them with it.
        launcher_block=$(cat <<'XML'
        <meta-data android:name="android.game_mode_config"
                   android:resource="@xml/game_mode_config" />
        <!--
          Home, the game page, Settings and the shortcut trampoline are the
          Compose screens; they take the launcher's dark theme so that no
          white window flashes up before the first frame.
        -->
        <activity android:name="dev.unative.launcher.HomeActivity"
            android:exported="true" android:process=":launcher"
            android:configChanges="orientation|screenSize|screenLayout|keyboardHidden|keyboard|navigation"
            android:windowSoftInputMode="adjustNothing"
            android:theme="@style/Theme.UNative">
            <intent-filter>
                <action android:name="android.intent.action.MAIN" />
                <category android:name="android.intent.category.LAUNCHER" />
            </intent-filter>
        </activity>
        <activity android:name="dev.unative.launcher.GamePageActivity"
            android:exported="false" android:process=":launcher"
            android:configChanges="orientation|screenSize|screenLayout|keyboardHidden|keyboard|navigation"
            android:theme="@style/Theme.UNative" />
        <!--
          The home-screen shortcut's target: exported, because a launcher
          starts it. It plays the game named in its intent, or opens that
          game's page when there is nothing to play yet.
        -->
        <activity android:name="dev.unative.launcher.PlayShortcutActivity"
            android:exported="true" android:process=":launcher"
            android:excludeFromRecents="true"
            android:configChanges="orientation|screenSize|screenLayout|keyboardHidden|keyboard|navigation"
            android:theme="@style/Theme.UNative" />
        <activity android:name="dev.unative.launcher.SettingsActivity"
            android:exported="false" android:process=":launcher"
            android:configChanges="orientation|screenSize|screenLayout|keyboardHidden|keyboard|navigation"
            android:theme="@style/Theme.UNative" />
        <activity android:name="dev.unative.launcher.SetupActivity"
            android:exported="false" android:process=":launcher"
            android:configChanges="orientation|screenSize|screenLayout|keyboardHidden"
            android:theme="@android:style/Theme.DeviceDefault.NoActionBar" />
        <activity android:name="dev.unative.launcher.LoginActivity"
            android:exported="false" android:process=":launcher"
            android:configChanges="orientation|screenSize|screenLayout|keyboardHidden"
            android:theme="@android:style/Theme.DeviceDefault.NoActionBar" />
        <activity android:name="dev.unative.launcher.GogLoginActivity"
            android:exported="false" android:process=":launcher"
            android:configChanges="orientation|screenSize|screenLayout|keyboardHidden"
            android:theme="@android:style/Theme.DeviceDefault.NoActionBar" />
        <activity android:name="dev.unative.launcher.LogActivity"
            android:exported="false" android:process=":launcher"
            android:configChanges="orientation|screenSize|screenLayout|keyboardHidden"
            android:theme="@android:style/Theme.DeviceDefault.NoActionBar" />
        <activity android:name="dev.unative.launcher.ModsActivity"
            android:exported="false" android:process=":launcher"
            android:configChanges="orientation|screenSize|screenLayout|keyboardHidden"
            android:theme="@android:style/Theme.DeviceDefault.NoActionBar" />
        <activity android:name="dev.unative.launcher.AchievementsActivity"
            android:exported="false" android:process=":launcher"
            android:configChanges="orientation|screenSize|screenLayout|keyboardHidden|keyboard|navigation"
            android:theme="@style/Theme.UNative" />
        <activity android:name="dev.unative.launcher.GameSettingsActivity"
            android:exported="false" android:process=":launcher"
            android:configChanges="orientation|screenSize|screenLayout|keyboardHidden|keyboard|navigation"
            android:theme="@style/Theme.UNative" />
        <!--
          Sends achievement unlocks that are waiting, once the device has a
          network (JobScheduler). In the launcher's process, never the game's.
          See AchievementSyncJob.
        -->
        <service android:name="dev.unative.launcher.AchievementSyncJob"
            android:exported="false" android:process=":launcher"
            android:permission="android.permission.BIND_JOB_SERVICE" />
        <!--
          "Playing <game>" on the account's Steam profile while a game runs: a
          foreground service in the launcher's process, which holds the Steam
          session while the game's process plays. See SteamPresence.
        -->
        <service android:name="dev.unative.launcher.SteamPresenceService"
            android:exported="false" android:process=":launcher" />
        <!--
          The two builder processes. See MonoService: the .NET runtime needs a
          process of its own, cannot be started twice in one, and a run
          therefore ends by killing the process it ran in. There are two so
          that the next run never asks for a process whose predecessor is
          still being reaped.
        -->
        <service android:name="dev.unative.launcher.MonoService"
            android:exported="false" android:process=":builder" />
        <service android:name="dev.unative.launcher.MonoServiceAlt"
            android:exported="false" android:process=":builder2" />
        <!--
          Where a port runs: a foreground service, so that it outlives the
          screens (minimised, swiped away, screen off), in a process of its
          own, so that it can pin the game it is building while the screens
          select others. See BuildService. Its name is BuildStatus.PROCESS_SUFFIX,
          which is how the screens tell a running build from a dead one.
        -->
        <service android:name="dev.unative.launcher.BuildService"
            android:exported="false" android:process=":porter" />
XML
)
        # The heredoc above is quoted, so that the XML is taken literally and
        # cannot be surprised by a $ in it. Nothing in there varies with the
        # package any more.
    else
        game_filter=$(cat <<'XML'
            <intent-filter>
                <action android:name="android.intent.action.MAIN" />
                <category android:name="android.intent.category.LAUNCHER" />
            </intent-filter>
XML
)
    fi

    cat > "$sh/AndroidManifest.xml" <<EOF
<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="http://schemas.android.com/apk/res/android"
    package="$PKG" android:versionCode="$VERSION_CODE" android:versionName="$VERSION_NAME">
    <uses-sdk android:minSdkVersion="26" android:targetSdkVersion="$TARGET_SDK" />
    <uses-feature android:glEsVersion="0x00030002" android:required="true" />
    <uses-permission android:name="android.permission.INTERNET" />
    <!--
      Haptics. The game mixes vibration every frame and hands it to InControl,
      whose UnityInputDevice.Vibrate is an empty method on Android, so
      AndroidRumble plays it through the platform Vibrator instead, and that
      needs this. A normal permission: granted at install, never prompted for,
      and inert if the device has no actuator.
    -->
    <uses-permission android:name="android.permission.VIBRATE" />
    <!--
      Ending a builder process when a build is cancelled goes down the
      binding now, but this is still what clears a straggler left by a run
      that would not stop. A normal permission: granted at install, never
      prompted for.
    -->
    <uses-permission android:name="android.permission.KILL_BACKGROUND_PROCESSES" />
    <!--
      A port runs as a foreground service (BuildService) with a partial wake
      lock, so that it carries on with the app minimised and the screen off.
      All three are normal permissions or, for notifications on Android 13,
      asked for by the system the first time a build creates its channel;
      refusing that hides the notification and nothing else.
    -->
    <uses-permission android:name="android.permission.FOREGROUND_SERVICE" />
    <uses-permission android:name="android.permission.WAKE_LOCK" />
    <uses-permission android:name="android.permission.POST_NOTIFICATIONS" />
    <!--
      Storage, for the folder a user may pick to say where their copy of the
      game already is. The picker hands back a URI; what every step after it
      needs is a path, because the catalog is repointed at a symlink to the
      depot's own content tree and the retarget rewrites that tree in place
      through a .NET process. Neither of those can go through a provider.

      Plain file access to a picked folder is available because this app
      targets SDK 28, which SELinux forces on us anyway (see TARGET_SDK
      above): the platform gives an app below 29 the legacy storage view,
      which is the whole volume once READ_EXTERNAL_STORAGE is granted. The two
      constraints happen to want the same thing.

      Requested at runtime, and refusing costs nothing. The app's own external
      directory needs no permission, is still where a download goes, and is
      still the first place a hand copied depot is looked for.
    -->
    <uses-permission android:name="android.permission.READ_EXTERNAL_STORAGE" />
    <uses-permission android:name="android.permission.WRITE_EXTERNAL_STORAGE" />
    <!--
      Steam's CDN serves depot chunks over plain HTTP, and its own clients
      download them that way: each chunk is encrypted with the depot key and
      checksummed before anything is written, so the transport adds nothing
      the format does not already provide.

      This is deliberately the blunt attribute rather than a network security
      config naming Valve's hosts. Declaring any <domain-config> switches the
      platform to a domain-aware TrustManager, and any TLS stack that calls
      the two-argument checkServerTrusted then fails with "Domain specific
      configurations require that hostname aware checkServerTrusted is used".
      That is what the Steam login connection does, so the scoped version
      fixed the chunks and broke the sign-in.

      Nothing is downgraded by this: it permits cleartext where a URL asks for
      it, and every other connection here (the Steam login, the fetches from
      Unity) asks for https and stays encrypted.

      hasFragileUserData puts a "Keep app data?" checkbox on the uninstall
      dialog (Android 10+). Without it an uninstall silently takes the depot
      with it, and that is a multi-gigabyte download and a ~27 minute rebuild
      to get back, along with any save that was not synced to Steam Cloud.
      The data this app accumulates is far more expensive than the app.

      (Note for editors: this is an XML comment, so it may not contain a
      double hyphen anywhere. One in the prose above cost a build.)
    -->
    <application android:label="@string/app_name" android:hasCode="true"
                 android:icon="@mipmap/ic_launcher"
                 android:roundIcon="@mipmap/ic_launcher"
                 android:extractNativeLibs="true"
                 android:usesCleartextTraffic="true"
                 android:largeHeap="true"
                 android:hasFragileUserData="true" $app_attrs>
$launcher_block
        <!--
          resizeableActivity is TRUE, and that is a fix rather than a default.
          A non-resizeable activity on a large screen (a foldable's inner
          display, a tablet) is put into size compatibility mode: the system
          gives it a phone-shaped window in the middle of the panel and fills
          the rest with black. That is the "black bars top and bottom" report
          from a Galaxy Z Fold 6, and it happens before a single line of the
          game runs.

          The usual reason to opt out is that a resizeable activity can be put
          into split screen and resized under you. Both are handled: every
          config that can change is in configChanges above, so the activity is
          never recreated (a recreation here would restart the game), and
          ResolutionGuard follows the window's shape whatever it becomes.

          screenOrientation stays sensorLandscape. It is honoured in full
          screen and ignored in split screen, which is the right behaviour in
          both: the game is landscape, and a window the user has shaped by
          hand is the user's business.
        -->
        <activity android:name="dev.unative.shell.GameActivity"
            android:exported="true" android:launchMode="singleTask"
            android:configChanges="mcc|mnc|locale|touchscreen|keyboard|keyboardHidden|navigation|orientation|screenLayout|uiMode|screenSize|smallestScreenSize|fontScale|layoutDirection|density"
            android:screenOrientation="sensorLandscape"
            android:resizeableActivity="true"
            android:theme="@android:style/Theme.NoTitleBar.Fullscreen">
$game_filter
            <meta-data android:name="unityplayer.UnityActivity" android:value="true" />
        </activity>
        <!--
          The window of a game recompiled from its native code rather than
          built on Unity (NativeGameActivity.java). Same process, same
          configuration as GameActivity; the game is one library it loads.
        -->
        <activity android:name="dev.unative.shell.NativeGameActivity"
            android:exported="true" android:launchMode="singleTask"
            android:configChanges="mcc|mnc|locale|touchscreen|keyboard|keyboardHidden|navigation|orientation|screenLayout|uiMode|screenSize|smallestScreenSize|fontScale|layoutDirection|density"
            android:screenOrientation="sensorLandscape"
            android:resizeableActivity="true"
            android:theme="@android:style/Theme.NoTitleBar.Fullscreen" />
    </application>
</manifest>
EOF

    # game_view_content_description is required: UnityPlayer looks it up during
    # construction and throws Resources\$NotFoundException without it.
    cat > "$sh/res/values/strings.xml" <<EOF
<?xml version="1.0" encoding="utf-8"?>
<resources>
    <string name="app_name">$APP_LABEL</string>
    <string name="game_view_content_description">Game view</string>
</resources>
EOF

    mkdir -p "$sh/res/xml"
    cp -f "$SCRIPT_DIR/shell/res/xml/game_mode_config.xml" "$sh/res/xml/"

    # The launcher icon, at every density plus the adaptive variant. Copied
    # rather than generated: they are ours, they do not change per build, and
    # aapt2 wants them in the tree it compiles.
    for d in "$SCRIPT_DIR"/shell/res/mipmap-*; do
        [[ -d "$d" ]] || continue
        mkdir -p "$sh/res/$(basename "$d")"
        cp -f "$d"/* "$sh/res/$(basename "$d")/"
    done

    local link_res=(-R "$sh/res.zip") extra_pkg=()
    "$(bt_tool "$bt" aapt2)" compile -o "$sh/res.zip" --dir "$sh/res"
    if (( have_launcher )); then
        # The resources of the launcher's AAR dependencies (Compose, Material
        # 3, androidx core...), which collectRuntimeDeps unpacks into
        # aar-res/<artifact>/res. Their code looks them up through their own
        # packages' R classes, so each package listed in aar-res/packages.txt
        # gets one with the final IDs, exactly as the launcher's own does.
        #
        # Compiled once and cached: these are the same bytes every build, and
        # compiling every locale of androidx's strings is most of the time.
        local aar_res="$launcher_deps/aar-res" pkg
        if [[ -d "$aar_res" ]]; then
            local res_key res_cache d
            res_key=$(cd "$aar_res" && find . -type f -printf '%P %s\n' | sort | sha256sum | cut -c1-16)
            res_cache="$OUT/rescache/$res_key"
            if [[ ! -f "$res_cache/.done" ]]; then
                log "  compiling the dependencies' resources (cached as $res_key)"
                rm -rf "$OUT/rescache"; mkdir -p "$res_cache"
                for d in "$aar_res"/*/; do
                    [[ -d "$d/res" ]] || continue
                    "$(bt_tool "$bt" aapt2)" compile -o "$res_cache/$(basename "$d").zip" --dir "$d/res"
                done
                touch "$res_cache/.done"
            fi
            for d in "$res_cache"/*.zip; do
                [[ -f "$d" ]] && link_res+=(-R "$d")
            done
            while IFS= read -r pkg; do
                [[ -n "$pkg" ]] && extra_pkg+=(--extra-packages "$pkg")
            done < "$aar_res/packages.txt"
            log "  dependency resources: $(ls "$res_cache"/*.zip 2>/dev/null | wc -l) AAR(s), $(( ${#extra_pkg[@]} / 2 )) R package(s)"
        fi
        # The launcher's own layouts and strings. Its compiled code refers to
        # them through dev.unative.launcher.R, which AGP would normally
        # regenerate at app-build time with the final IDs; --extra-packages is
        # the same thing, emitting a second R.java for that package. Linked
        # after the dependencies', so the launcher's win any clash.
        "$(bt_tool "$bt" aapt2)" compile -o "$sh/res-launcher.zip" --dir "$sh/aar/res"
        link_res+=(-R "$sh/res-launcher.zip")
        extra_pkg+=(--extra-packages dev.unative.launcher)
    fi
    "$(bt_tool "$bt" aapt2)" link -o "$sh/base.apk" -I "$android_jar" \
        --manifest "$sh/AndroidManifest.xml" "${link_res[@]}" --auto-add-overlay \
        --java "$sh/gen" "${extra_pkg[@]}"


    # GameActivity and the activity that hosts the player (shell/*.java) are
    # ours, and are compiled here together with the generated R classes the
    # launcher's code resolves against.
    #
    # Unity's classes.jar is on the compile classpath and is NOT an input to
    # the dexer: com.unity3d.player.* resolves at runtime from a dex the app
    # builds on the device out of the module it downloads. That is the whole
    # point -- the APK links against those types without carrying them.
    # Unity's own UnityPlayerActivity.java used to be compiled in here too;
    # PlayerActivity replaces it for the same reason.
    mkdir -p "$sh/src"
    cp -f "$SCRIPT_DIR/shell/GameActivity.java" "$sh/src/"
    cp -f "$SCRIPT_DIR/shell/PlayerActivity.java" "$sh/src/"
    cp -f "$SCRIPT_DIR/shell/SecondaryDisplay.java" "$sh/src/"
    cp -f "$SCRIPT_DIR/shell/DirectPresent.java" "$sh/src/"
    cp -f "$SCRIPT_DIR/shell/FrameDeadline.java" "$sh/src/"
    cp -f "$SCRIPT_DIR/shell/NativeGameActivity.java" "$sh/src/"
    cp -f "$SCRIPT_DIR/shell/DualScreenPanel.java" "$sh/src/"
    cp -f "$SCRIPT_DIR/shell/AchievementPopup.java" "$sh/src/"

    local unity_classes="$VARIATION/Classes/classes.jar"
    local cp="$unity_classes:$android_jar"
    # fixed: never changes between rebuilds. changed: rebuilt every time.
    local fixed=() changed=()
    local srcs=("$sh/src/PlayerActivity.java" "$sh/src/GameActivity.java" "$sh/src/SecondaryDisplay.java"
                "$sh/src/DirectPresent.java" "$sh/src/FrameDeadline.java" "$sh/src/NativeGameActivity.java"
                "$sh/src/DualScreenPanel.java" "$sh/src/AchievementPopup.java")
    if (( have_launcher )); then
        cp="$cp:$sh/aar/classes.jar"
        changed+=("$sh/aar/classes.jar")
        local jar
        for jar in "$launcher_deps"/*.jar; do
            [[ -f "$jar" ]] || continue
            cp="$cp:$jar"
            fixed+=("$jar")
        done
        while IFS= read -r f; do srcs+=("$f"); done < <(find "$sh/gen" -name 'R.java')
    fi

    # Both compiles below are skipped when nothing they read has changed: the
    # sources (the shell's and the generated R classes) and every jar on the
    # classpath, by content. A rebuild for anything else -- bundle-surgery,
    # a game's patches -- then reuses the jar.
    local check_jars="${CHECK_PLAYER_JARS-${XDG_CACHE_HOME:-$HOME/.cache}/unative/unity-player-2022.3.62f2/android/Variations/il2cpp/Release/Classes/classes.jar}"
    local shell_key shell_cache
    shell_key=$( { printf '%s\n' "${srcs[@]}" | sort | xargs sha256sum | awk '{ print $1 }'
                   tr ':' '\n' <<< "$cp:$check_jars" | sort -u | while IFS= read -r j; do [[ -f "$j" ]] && echo "$j"; done \
                     | xargs -r sha256sum | awk '{ print $1 }'; } | sha256sum | cut -c1-16)
    shell_cache="$OUT/shellcache/$shell_key"
    if [[ -f "$shell_cache/activity.jar" ]]; then
        cp -f "$shell_cache/activity.jar" "$sh/activity.jar"
        log "  shell unchanged (cached as $shell_key)"
    else
        # --release 17 pins the bytecode level to what d8 accepts. Without it
        # javac targets whatever JDK was found -- a JDK 25 emits class file major
        # 69 and d8 refuses it. Unity's bundled JDK happened to be 17, which is
        # why this only surfaced once the build stopped depending on Unity.
        "$jdk/javac" --release 17 -nowarn -cp "$cp" -d "$sh/javaout" "${srcs[@]}"
        "$jdk/jar" --create --file "$sh/activity.jar" -C "$sh/javaout" .

        # The same sources against every other engine's player classes, into a
        # throwaway directory: a call that only Unity 6 has would compile above
        # and fail at runtime under the other engine. See the step's header.
        local other_jar
        local -a other_jars
        IFS=':' read -r -a other_jars <<< "$check_jars"
        for other_jar in "${other_jars[@]}"; do
            [[ -n "$other_jar" && -f "$other_jar" ]] || continue
            rm -rf "$sh/javacheck"; mkdir -p "$sh/javacheck"
            "$jdk/javac" --release 17 -nowarn -cp "$other_jar${cp#"$unity_classes"}" -d "$sh/javacheck" "${srcs[@]}" \
                || fail "the shell does not compile against $other_jar"
            log "  shell also compiles against $other_jar"
        done
        rm -rf "$sh/javacheck"
        rm -rf "$OUT/shellcache"; mkdir -p "$shell_cache"
        cp -f "$sh/activity.jar" "$shell_cache/activity.jar"
    fi
    changed+=("$sh/activity.jar")
    # Dexing dominates a rebuild, and almost none of its input moves: the
    # launcher's runtime JARs are the same bytes every time. They are dexed
    # once into a cache keyed by that input set, and later builds dex only
    # what actually changed and put the cached files beside it.
    #
    # --lib on Unity's classes.jar, on every d8 call: our activities reference
    # com.unity3d.player.*, and the dexer has to resolve those types to
    # desugar and verify against them. A --lib is a compile-time reference
    # only; nothing from it lands in the output. That is the difference
    # between linking against the player classes and shipping them.
    #
    # Native multidex: min-api 26 means the platform loads classes2.dex and
    # beyond on its own, which this needs -- JavaSteam alone brings in ktor,
    # protobuf and the Kotlin runtime.
    #
    # Keyed by the jars' CONTENT, not their size and mtime: Gradle extracts
    # them afresh on every build (collectRuntimeDeps), so their mtimes always
    # move, and a key on mtimes missed every time -- re-dexing 50 MB, about
    # two and a half minutes of every `make dev`.
    #
    # And not merged again: the cached dex files go into the APK as they are,
    # after the ones dexed from what changed. Every class is in exactly one
    # of the two sets, and min-api 26 loads classes2.dex.. natively, so
    # numbering the files on is all a merge did -- for another half minute.
    local cache key
    if (( ${#fixed[@]} )); then
        # One sha256sum over all of them: a process per jar costs seconds under Git Bash.
        key=$(sha256sum "${fixed[@]}" | awk '{ n = $2; sub(/.*\//, "", n); print $1, n }' | sha256sum | cut -c1-16)
        cache="$OUT/dexcache/$key"
        if [[ ! -f "$cache/.done" ]]; then
            log "  dexing the fixed input set (cached as $key)"
            rm -rf "$OUT/dexcache"; mkdir -p "$cache"
            # Through an argument file: a hundred-odd jars overflow the 8191
            # characters cmd.exe allows d8.bat on Windows.
            local argfile="$OUT/dexcache/inputs.txt" f
            : > "$argfile"
            for f in "${fixed[@]}"; do native_path "$f" >> "$argfile"; done
            "$(bt_tool "$bt" d8)" --min-api 26 --lib "$android_jar" --lib "$unity_classes" \
                --output "$cache" "@$(native_path "$argfile")"
            touch "$cache/.done"
        fi
    fi
    # The launcher's own classes, the same way: a change to the shell, to
    # build.sh or to anything the APK merely carries (bundle-surgery and the
    # games' patches among them) leaves them byte-identical, and dexing them
    # was most of what such a rebuild still spent.
    local launcher_cache=""
    if (( have_launcher )); then
        local lkey
        lkey=$(sha256sum < "$sh/aar/classes.jar" | cut -c1-16)
        launcher_cache="$OUT/launcherdex/$lkey"
        if [[ ! -f "$launcher_cache/.done" ]]; then
            rm -rf "$OUT/launcherdex"; mkdir -p "$launcher_cache"
            # The dependencies as classpath, so d8 resolves what it desugars
            # against; through an argument file for the same reason as above.
            local cpfile="$OUT/launcherdex/classpath.txt"
            : > "$cpfile"
            for f in "${fixed[@]}"; do printf -- '--classpath\n%s\n' "$(native_path "$f")" >> "$cpfile"; done
            "$(bt_tool "$bt" d8)" --min-api 26 --lib "$android_jar" --lib "$unity_classes" \
                "@$(native_path "$cpfile")" --output "$launcher_cache" "$sh/aar/classes.jar"
            touch "$launcher_cache/.done"
        fi
        local keep=()
        for f in "${changed[@]}"; do [[ "$f" == "$sh/aar/classes.jar" ]] || keep+=("$f"); done
        changed=("${keep[@]}")
    fi
    "$(bt_tool "$bt" d8)" --min-api 26 --lib "$android_jar" --lib "$unity_classes" \
        $( (( have_launcher )) && printf -- '--classpath %s ' "$(native_path "$sh/aar/classes.jar")") \
        --output "$sh/dex" "${changed[@]}"
    # classes.dex is what was dexed just now; the cached sets follow it,
    # numbered on.
    local next=$(( $(ls "$sh/dex"/classes*.dex | wc -l) + 1 )) set n cached
    for set in "$launcher_cache" "${cache:-}"; do
        [[ -n "$set" ]] || continue
        for (( n = 1; ; n++ )); do
            cached="$set/classes$([[ $n == 1 ]] || echo "$n").dex"
            [[ -f "$cached" ]] || break
            cp -f "$cached" "$sh/dex/classes$next.dex"
            next=$(( next + 1 ))
        done
    done

    log "  dex: $(ls "$sh/dex"/classes*.dex | wc -l) file(s), $(du -ch "$sh/dex"/classes*.dex | tail -1 | cut -f1)"

    # D8, dexed, so the device can run it.
    #
    # The device has to turn Unity's classes.jar into dex, because that jar is
    # downloaded there rather than shipped here. A dexer is an ordinary Java
    # program, and ART runs dex -- so d8 dexed with itself runs on the phone
    # with no JVM to install. Verified on device: it dexes Unity's classes.jar
    # in about two seconds.
    #
    # This is Google's tool, BSD-3-Clause with its bundled libraries under their
    # own licences, not Unity's and not the game's, so unlike everything else
    # here it can travel in the APK. ~3.5 MB. The jar's own LICENSE, which
    # lists those bundled libraries, travels with it into assets/notices.
    #
    # Cached on the jar's identity: dexing it takes ~40s and it never changes
    # between builds.
    local d8jar="$bt/lib/d8.jar" d8key d8cache
    if [[ -f "$d8jar" ]]; then
        d8key=$(stat -c '%s %Y' "$d8jar" | sha256sum | cut -c1-16)
        d8cache="$OUT/d8dex/$d8key"
        if [[ ! -f "$d8cache/d8.zip" ]]; then
            log "  dexing d8 for the device (cached as $d8key)"
            rm -rf "$OUT/d8dex"; mkdir -p "$d8cache/raw"
            "$(bt_tool "$bt" d8)" --release --min-api 26 --lib "$android_jar" \
                --output "$d8cache/raw" "$d8jar"
            ( cd "$d8cache/raw" && "$jdk/jar" --create --file "$d8cache/d8.zip" \
                --no-manifest classes*.dex )
            rm -rf "$d8cache/raw"
        fi
        cp -f "$d8cache/d8.zip" "$sh/d8.zip"
        unzip -p "$d8jar" LICENSE > "$sh/D8-LICENSE"
        [[ -s "$sh/D8-LICENSE" ]] || fail "d8.jar has no LICENSE to ship beside it"
        log "  d8 for the device: $(du -h "$sh/d8.zip" | cut -f1)"
    else
        fail "no d8.jar under $bt/lib -- the device cannot dex Unity's classes without it"
    fi
}

# ─── Step 6: package, align, sign ───────────────────────────────────────────
step_6_package() {
    log "step 6: packaging"
    local sh="$OUT/shell" stage="$OUT/staging" bt unsigned="$OUT/unsigned.apk" jdk
    bt=$(find "$ANDROID_SDK/build-tools" -maxdepth 1 -mindepth 1 -type d | sort -V | tail -1)
    jdk="${JDK:-$AP/OpenJDK}/bin"

    # Rebuilt in place rather than from scratch: the player image is ~60 MB and
    # re-copying it is most of the packaging time, while everything else here
    # is small enough to just replace. Only the parts that can change are
    # cleared out.
    mkdir -p "$stage/lib/arm64-v8a" "$stage/assets/bin/Data"
    # Everything the AAR provides is cleared before it is copied back in.
    # Merging over what is already there looks equivalent and is not: a
    # packaging run that did not refresh one of these files shipped a stale
    # copy of the on-device build script, and the only symptom was the game
    # crashing on launch twenty minutes later.
    rm -rf "$stage/lib" "$stage/assets/aa" "$stage/assets/ondevice" "$stage/assets/notices" \
        "$stage/assets/games" "$stage/assets/core"
    rm -f "$stage"/classes*.dex "$stage/AndroidManifest.xml" "$stage/resources.arsc"
    mkdir -p "$stage/lib/arm64-v8a"
    # Nothing Unity-made and nothing game-derived is staged here, and there is
    # no switch to make it happen: libunity.so, libmain.so and the player
    # classes are fetched on the device, libil2cpp.so is compiled there, and
    # the player image and data package are built there. This used to be a
    # choice (ENGINE=/DATA=apk put them in the APK, external left them out)
    # back when a PC could produce them. The PC cannot any more -- steps 1-4
    # are gone -- so the switch had one reachable setting and is better as a
    # property of the build than an option someone can get wrong.
    #
    # classes.dex, classes2.dex, ... -- the launcher's dependencies push this
    # well past one file.
    cp -f "$sh/dex"/classes*.dex "$stage/"
    # The dexer the device needs to turn Unity's downloaded classes.jar into
    # dex. Google's tool, so it can ship here; see the d8 step for its licence.
    if [[ -f "$sh/d8.zip" ]]; then
        mkdir -p "$stage/assets"
        cp -f "$sh/d8.zip" "$stage/assets/d8.zip"
    fi
    # The launcher's own assets, and the native halves of its dependencies.
    # These are ours, not Unity's, so they travel in the APK.
    if [[ -d "$sh/aar" ]]; then
        cp -f "$sh/aar/jni/arm64-v8a"/*.so "$stage/lib/arm64-v8a/" 2>/dev/null || true
        if [[ -d "$sh/aar/assets" ]]; then cp -r "$sh/aar/assets/." "$stage/assets/"; fi
    fi
    # And the native halves of the launcher's dependencies -- zstd-jni, which
    # JavaSteam needs to decompress depot chunks. Without these the download
    # dies on the first zstd chunk with a NoClassDefFoundError.
    if [[ -d "$LAUNCHER_DEPS/jni/arm64-v8a" ]]; then
        cp -f "$LAUNCHER_DEPS/jni/arm64-v8a"/*.so "$stage/lib/arm64-v8a/" 2>/dev/null || true
    fi
    # The licences of what ships, as NOTICE.md lists them. SPIRV-Cross is
    # compiled into libshadertool.so (the Metal/D3D11 shader conversion), so
    # its licence is required exactly when that library is in the APK; CMake
    # leaves a copy in the launcher's native build tree.
    mkdir -p "$stage/assets/notices"
    cp -f "$REPO_ROOT/LICENSE" "$REPO_ROOT/NOTICE.md" "$stage/assets/notices/"
    if [[ -f "$sh/d8.zip" ]]; then cp -f "$sh/D8-LICENSE" "$stage/assets/notices/"; fi
    if [[ -f "$stage/lib/arm64-v8a/libshadertool.so" ]]; then
        local cross_license
        cross_license=$(find "$REPO_ROOT/src/UNative.Launcher/app/.cxx" "$REPO_ROOT/src/UNative.Launcher/app/build" \
            -name SPIRV-Cross-LICENSE -type f -print -quit 2>/dev/null || true)
        [[ -n "$cross_license" ]] || fail "libshadertool.so ships but its SPIRV-Cross licence is missing; rebuild the launcher"
        cp -f "$cross_license" "$stage/assets/notices/"
    fi
    ( cd "$stage" && unzip -qo "$sh/base.apk" )

    # Everything is stored rather than deflated: Android R+ wants
    # resources.arsc uncompressed and 4-byte aligned, the natives have to stay
    # mappable, and the assets are already-compressed bundles that deflate
    # would only make slower. The JDK's jar does that with --no-compress, so
    # packaging needs nothing step 5 does not already need -- one less thing to
    # install on the device, where this pipeline also has to run.
    rm -f "$unsigned" "$OUT/aligned.apk"
    "$jdk/jar" --create --file "$unsigned" --no-manifest --no-compress -C "$stage" .

    "$(bt_tool "$bt" zipalign)" -p -f 4 "$unsigned" "$OUT/aligned.apk"

    # Signing.
    #
    # The default is the local debug keystore, which is what makes a dev build
    # installable with no setup. A RELEASE must not use it: the signing key is
    # the identity Android checks on every update, so a key that differs
    # between releases -- or one everybody has a copy of -- means users cannot
    # upgrade in place. CI therefore passes its own keystore through KEYSTORE,
    # with the passwords from secrets.
    #
    # KEY_ALIAS is optional. apksigner picks the only key in a single-key
    # store by itself, which is true of debug.keystore; a release store with
    # more than one needs to be told.
    local ks="${KEYSTORE:-$HOME/.android/debug.keystore}"
    [[ -f "$ks" ]] || fail "no keystore at $ks (set KEYSTORE=)"
    mkdir -p "$APK_DIR"
    local -a sign_args=(sign --ks "$ks"
        --ks-pass "pass:${KS_PASS:-android}"
        --key-pass "pass:${KEY_PASS:-android}")
    [[ -n "${KEY_ALIAS:-}" ]] && sign_args+=(--ks-key-alias "$KEY_ALIAS")
    "$(bt_tool "$bt" apksigner)" "${sign_args[@]}" \
        --out "$APK_DIR/$APK_NAME" "$OUT/aligned.apk"

    log "  APK: $APK_DIR/$APK_NAME ($(du -h "$APK_DIR/$APK_NAME" | cut -f1))"
    log "  install: adb install -r $APK_DIR/$APK_NAME"
}

# ─── Driver ─────────────────────────────────────────────────────────────────
mkdir -p "$OUT"
log "player: $AP"
log "out:    $OUT"
log "steps:  $STEPS"
log "version: $VERSION_NAME (code $VERSION_CODE)"

should_run 5 && step_5_apk_shell
should_run 6 && step_6_package
log "done"
