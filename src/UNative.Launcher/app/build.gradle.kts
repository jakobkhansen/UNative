// UNative.Launcher.app — Android library module producing
// unative-launcher.aar, which tools/depot-to-apk/build.sh unpacks into
// the APK it assembles (classes, JNI libraries and assets alike).

import java.security.MessageDigest

plugins {
    id("com.android.library")
    id("org.jetbrains.kotlin.android")
    id("org.jetbrains.kotlin.plugin.compose")
}

android {
    namespace = "dev.unative.launcher"
    compileSdk = 36

    // Pinned to the NDK Unity's Android player ships, which is what
    // tools/depot-to-apk builds against. Left unset, AGP picks its own
    // default and then refuses to run when ndk.dir disagrees with it.
    ndkVersion = "27.2.12479018"

    defaultConfig {
        // Must match the game player's minSdk so AGP doesn't reject
        // the merged manifest.
        minSdk = 26

        // arm64 only, matching the rest of the APK. Building the other ABIs
        // would double the work to produce something no device a port targets runs.
        ndk {
            abiFilters += "arm64-v8a"
        }

        // AGP builds every shared library a CMake project defines, and the
        // shader compiler's dependencies define some of their own. Name the
        // ones the APK carries: the app's own, and every game's
        // ("nativeLibraries" in its game.json, built from games/<name>/native/).
        externalNativeBuild {
            cmake {
                targets += listOf("monojni", "directpresent", "shadertool", "unsteamstub", "fmodbridge") +
                    gameNativeLibraries()
            }
        }
    }

    // monohost, the .NET host, plus the native libraries the games' build
    // steps and runtimes use: libshadertool (bundle-surgery's shader
    // compiler), libfmodbridge (a macOS depot's FMOD on Android) and
    // libunsteamstub (copied into a game as its Steam API). See
    // src/main/cpp/CMakeLists.txt, and src/main/cpp/monohost.c for why the
    // runtime is Microsoft's android-arm64 build rather than a Linux one.
    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
            version = "3.22.1"
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    kotlinOptions {
        jvmTarget = "17"
    }

    // Don't ship a separate R class in the AAR (Unity's manifest merger
    // re-namespaces resources via androidx anyway).
    buildFeatures {
        buildConfig = false
        compose = true
    }

    // The .NET runtime staged by fetchMonoRuntime. Its shared libraries join
    // monohost in lib/arm64-v8a/, and the class library rides in assets --
    // build.sh copies both out of the AAR into the APK it assembles.
    sourceSets {
        getByName("main") {
            jniLibs.srcDir(layout.buildDirectory.dir("mono/jniLibs"))
            assets.srcDir(layout.buildDirectory.dir("mono/assets"))
        }
    }
}

dependencies {
    testImplementation("junit:junit:4.13.2")
    // The real org.json for the JVM tests: android.jar's copy is stubs that
    // throw, and GOG's cloud listing is parsed with it (GogCloudStoreTest).
    testImplementation("org.json:json:20240303")

    // Apache Commons Compress: TarArchiveInputStream we wrap around
    // the decompressed LZ4 stream during bundle extraction.
    implementation("org.apache.commons:commons-compress:1.27.1")


    // Coroutines for background extraction with progress flow + the
    // Steam auth/cloud-sync async pipelines.
    implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.10.1")

    // ─── Phase 1: JavaSteam (Java port of SteamKit2) ─────────────────────────
    //
    // QR auth, cloud-save list/download/upload, and the depot download — all
    // over Steam's unified-message protocol on a WebSocket connection.
    // JavaSteam is implemented in Kotlin internally; pulls in Kotlin runtime
    // 2.1, kotlinx-coroutines, ktor (its WebSocket transport), protobuf-java,
    // gson, slf4j-api, etc. — ~30 transitive JARs, ~40 MB on disk.
    //
    implementation("in.dragonbra:javasteam:1.8.0")

    // The depot downloader is its own artifact as of 1.8.0, and is the reason
    // for being on that version. Steam now serves depot chunks compressed with
    // zstd; the older in-tree ContentDownloader knew only LZMA and pkzip and
    // handed zstd data to the zip decoder, which failed with "Did not find any
    // zip entries in the given stream" a few megabytes into a download.
    implementation("in.dragonbra:javasteam-depotdownloader:1.8.0")
    // BouncyCastle: required by JavaSteam's AES handshake. The
    // bcprov-jdk18on variant works on Android API 26+.
    implementation("org.bouncycastle:bcprov-jdk18on:1.78.1")
    // ZSTD + XZ: needed by JavaSteam's depot content decompression
    // (transitive — declare explicitly so collectRuntimeDeps grabs them).
    implementation("com.github.luben:zstd-jni:1.5.7-3@aar")
    implementation("org.tukaani:xz:1.9")

    // ZXing: pure-Java QR code encoder. Used by LoginActivity to render
    // the challenge URL JavaSteam gives us into a Bitmap.
    implementation("com.google.zxing:core:3.5.3")

    // The launcher's screens (Home, the game page, Settings): Jetpack Compose
    // with Material 3. The BOM pins one consistent set -- Compose 1.7, the
    // last line built for Kotlin 2.1 -- and nothing beyond ui, foundation and
    // material3 is pulled in (no icons-extended: it alone is ~10 MB of dex).
    // Their AAR resources are linked by build.sh; see collectRuntimeDeps.
    implementation(platform("androidx.compose:compose-bom:2024.12.01"))
    implementation("androidx.compose.ui:ui")
    implementation("androidx.compose.foundation:foundation")
    implementation("androidx.compose.material3:material3")
    implementation("androidx.activity:activity-compose:1.9.3")
    // Cover art from Steam's CDN, cached on disk. The OkHttp fetcher rides on
    // the OkHttp JavaSteam already ships, so it adds no HTTP stack of its own.
    implementation("io.coil-kt.coil3:coil-compose:3.0.4")
    implementation("io.coil-kt.coil3:coil-network-okhttp:3.0.4")

    // protobuf-java + okhttp are transitive deps of JavaSteam (its
    // public API exposes ProtocolMessageEnum/GeneratedMessage builder
    // types, and its WebSocket transport uses ktor which bundles
    // okhttp on the JVM). We need both on the COMPILE classpath of
    // any module that references them directly:
    //   - protobuf-java: building cloud-service request protos.
    //   - okhttp: HTTP fetch of cloud file download URLs.
    // compileOnly avoids double-shipping the jar — the runtime copy
    // already comes via JavaSteam → collectRuntimeDeps.
    compileOnly("com.google.protobuf:protobuf-java:4.29.2")
    compileOnly("com.squareup.okhttp3:okhttp:5.0.0-alpha.14")
}

// ── collectRuntimeDeps task ─────────────────────────────────────────────
//
// Neither Unity's APK build nor tools/depot-to-apk consumes an AAR's POM
// -- depot-to-apk assembles the APK by hand with no Gradle at all -- so
// the dependencies declared above are invisible unless they are
// materialised somewhere the packaging step can find them. build.sh runs
// this task and dexes every JAR it produces.
//
// AARs have to be unpacked rather than copied. zstd-jni ships as one, and
// it is not optional: JavaSteam decompresses zstd depot chunks through it
// and declares it compileOnly, leaving the application to say where the
// native code comes from. An earlier version of this task kept only files
// ending in .jar, which dropped it silently -- the build succeeded and the
// download then failed on the first zstd chunk.
tasks.register("collectRuntimeDeps") {
    description = "Materialises the release runtime classpath into build/outputs/runtime-deps/"
    group = "build"
    dependsOn("assembleRelease")

    val outDir = layout.buildDirectory.dir("outputs/runtime-deps")

    doLast {
        val out = outDir.get().asFile
        delete(out)
        val jni = File(out, "jni")
        val aarRes = File(out, "aar-res")
        out.mkdirs()
        // Packages whose R class some library's code refers to.
        val rPackages = sortedSetOf<String>()
        for (f in configurations.getByName("releaseRuntimeClasspath").filter { it.isFile }) {
            when {
                f.name.endsWith(".jar") -> f.copyTo(File(out, f.name), overwrite = true)
                f.name.endsWith(".aar") -> {
                    val base = f.name.removeSuffix(".aar")
                    copy {
                        from(zipTree(f)) {
                            include("classes.jar")
                            rename { "$base.jar" }
                        }
                        into(out)
                    }
                    // The native side, in the layout the APK wants.
                    copy {
                        from(zipTree(f)) { include("jni/**") }
                        into(jni)
                        eachFile { path = path.removePrefix("jni/") }
                        includeEmptyDirs = false
                    }
                    // The resources, which an AAR's code expects to find in
                    // the app's resource table under its own package's R
                    // class. AGP would merge them and generate those R
                    // classes; build.sh does it by hand (aapt2 compile, then
                    // link with --extra-packages). Compose and Material 3 look
                    // up their own strings and ids this way, and crash with
                    // Resources$NotFoundException or NoClassDefFoundError: R
                    // without them.
                    //
                    // Only packages with a non-empty R.txt get an R class:
                    // aapt2 emits every resource into each one, and most
                    // AARs (annotations, collection, ...) have no resources
                    // and never refer to an R at all.
                    val tree = zipTree(f)
                    val manifest = tree.matching { include("AndroidManifest.xml") }.singleOrNull()
                    val pkg = manifest?.readText()?.let { Regex("""package\s*=\s*"([^"]+)"""").find(it)?.groupValues?.get(1) }
                    val rTxt = tree.matching { include("R.txt") }.singleOrNull()
                    if (pkg != null && rTxt != null && rTxt.readText().isNotBlank()) rPackages += pkg
                    val dest = File(aarRes, base)
                    copy {
                        from(tree) { include("res/**") }
                        into(dest)
                        includeEmptyDirs = false
                    }
                }
            }
        }
        aarRes.mkdirs()
        File(aarRes, "packages.txt").writeText(rPackages.joinToString("\n") + "\n")
        val abis = jni.listFiles()?.joinToString { it.name } ?: "none"
        val resDirs = aarRes.listFiles()?.count { File(it, "res").isDirectory } ?: 0
        logger.lifecycle("runtime deps: ${out.listFiles()?.count { it.extension == "jar" }} jar(s), jni: $abis, " +
            "$resDirs AAR(s) with resources, ${rPackages.size} R package(s)")

        // The .NET runtime's own Java classes, staged by fetchMonoRuntime.
        // Copied in here rather than there because this task empties the
        // directory before filling it, and it runs second.
        copy {
            from(layout.buildDirectory.dir("mono/libs")) { include("*.jar") }
            into(out)
        }
    }
}

// The on-device native build is driven by tools/unity/ondevice-il2cpp/build-il2cpp.sh,
// which is also runnable by hand from a terminal on the device. It is copied
// into assets at build time rather than kept in two places: the flags in it
// were recovered from Unity's own build graph and are not the kind of thing
// that should be allowed to drift between a shell copy and an app copy.
val stageBuildScript by tasks.registering(Copy::class) {
    from(rootProject.file("../../tools/unity/ondevice-il2cpp/build-il2cpp.sh"))
    into(layout.projectDirectory.dir("src/main/assets/ondevice"))
}
tasks.named("preBuild") { dependsOn(stageBuildScript) }

// ── the .NET runtime ────────────────────────────────────────────────────
//
// Microsoft's Mono build of .NET for android-arm64: the runtime MAUI ships,
// linked against bionic. It replaces a bundle that used to be assembled at
// run time from Microsoft's linux-arm64 tarball and Debian's own glibc --
// which cannot work on a current Android at all. Every app runs under a
// seccomp filter generated from the syscalls bionic itself makes, and it
// answers anything else with SIGSYS rather than ENOSYS, so glibc 2.35+ dies
// registering rseq before reaching main() with nothing printed. See
// src/main/cpp/monohost.c.
//
// Fetched here rather than committed: 25 MB of binaries do not belong in a
// git history. Pinned by version and checked against its hash, so what a
// build produces does not depend on what nuget.org served that day.
//
// MIT licensed; LICENSE.TXT and THIRD-PARTY-NOTICES.TXT ship beside it.
//
// The CDN host is deliberate. api.nuget.org is the metadata service and is
// not always reachable; globalcdn.nuget.org is where the packages themselves
// live and is what the client downloads from either way.
val monoVersion = "9.0.16"
val monoSha256 = "60fb0433157a54c580ca598743110c61a81feea19a29b76f611ed1448acc1100"
val monoStage = layout.buildDirectory.dir("mono")

val fetchMonoRuntime by tasks.registering {
    description = "Downloads the android-arm64 .NET runtime and stages it for packaging"
    group = "build"

    val pkg = "microsoft.netcore.app.runtime.mono.android-arm64"
    val nupkg = layout.buildDirectory.file("mono/$pkg.$monoVersion.nupkg")
    val stage = monoStage

    inputs.property("version", monoVersion)
    inputs.property("sha256", monoSha256)
    outputs.dir(stage)

    doLast {
        val file = nupkg.get().asFile
        file.parentFile.mkdirs()

        // Re-download only when the file that is there is not the file that
        // was asked for. A truncated download is the interesting case: it
        // unpacks far enough to look fine and fails much later.
        val have = file.isFile && sha256Of(file) == monoSha256
        if (!have) {
            val url = "https://globalcdn.nuget.org/packages/$pkg.$monoVersion.nupkg"
            logger.lifecycle("mono runtime: downloading $monoVersion")
            uri(url).toURL().openStream().use { input ->
                file.outputStream().use { input.copyTo(it) }
            }
            val got = sha256Of(file)
            if (got != monoSha256) {
                file.delete()
                throw GradleException("mono runtime $monoVersion hash mismatch: expected $monoSha256, got $got")
            }
        }

        val out = stage.get().asFile
        delete(File(out, "jniLibs"))
        delete(File(out, "assets"))

        val native = "runtimes/android-arm64/native"

        // The runtime's shared libraries, which have to be somewhere the
        // installer will extract to an executable directory -- lib/<abi>/ is
        // the only such place. monohost is built into the same directory by
        // CMake and lands beside them.
        copy {
            from(zipTree(file)) { include("$native/*.so") }
            into(File(out, "jniLibs/arm64-v8a"))
            eachFile { path = name }
            includeEmptyDirs = false
        }

        // The class library is data: it is read and JIT'd, never executed as
        // a file, so it goes in assets and is staged to filesDir on first
        // run. System.Private.CoreLib sits with the native files upstream
        // but belongs with the rest of the assemblies here.
        copy {
            from(zipTree(file)) {
                include("runtimes/android-arm64/lib/net9.0/*.dll")
                include("$native/System.Private.CoreLib.dll")
                include("LICENSE.TXT")
                include("THIRD-PARTY-NOTICES.TXT")
            }
            into(File(out, "assets/mono-bcl"))
            eachFile { path = name }
            includeEmptyDirs = false
        }

        // The Java half of the cryptography shim.
        //
        // .NET does not implement cryptography on Android; it calls Java's,
        // and libSystem.Security.Cryptography.Native.Android.so is the JNI
        // side of that. Its JNI_OnLoad resolves three classes in
        // net.dot.android.crypto and calls abort() if they are not on the
        // class path -- "GetClassGRef: class net/dot/android/crypto/
        // DotnetProxyTrustManager was not found", which takes the process
        // with it. The classes ship in the runtime pack beside the library
        // and have to be dexed into the APK. build.sh dexes every jar in
        // runtime-deps, so collectRuntimeDeps puts it there.
        copy {
            from(zipTree(file)) { include("$native/*.jar") }
            into(File(out, "libs"))
            eachFile { path = name }
            includeEmptyDirs = false
        }

        val libs = File(out, "jniLibs/arm64-v8a").listFiles()?.size ?: 0
        val bcl = File(out, "assets/mono-bcl").listFiles()?.count { it.extension == "dll" } ?: 0
        val jars = File(out, "libs").listFiles()?.count { it.extension == "jar" } ?: 0
        logger.lifecycle("mono runtime $monoVersion: $libs native libs, $bcl assemblies, $jars jar(s)")
    }
}
tasks.named("preBuild") { dependsOn(fetchMonoRuntime) }
// The crypto jar it stages is dexed by way of runtime-deps, so that task
// cannot run before this one has produced it.
tasks.named("collectRuntimeDeps") { dependsOn(fetchMonoRuntime) }

fun sha256Of(f: File): String =
    MessageDigest.getInstance("SHA-256").digest(f.readBytes())
        .joinToString("") { "%02x".format(it) }

// bundle-surgery, the tool that retargets Unity serialized files and bundles.
// It is a small framework-dependent .NET app -- around 550 KB with its type
// database -- and the device already has a .NET to run it on, so the same
// build output that a PC uses is carried in the APK and run there. Nothing in
// it is Unity's or the game's; it reads their formats, it does not contain
// them.
val stageBundleSurgery by tasks.registering(Copy::class) {
    val built = rootProject.file("../../tools/unity/bundle-surgery/bin/Release/net8.0")
    val dest = layout.projectDirectory.dir("src/main/assets/ondevice/bundle-surgery")
    from(built) {
        include(
            "BundleSurgery.dll", "BundleSurgery.runtimeconfig.json", "BundleSurgery.deps.json",
            "AssetsTools.NET.dll", "classdata.tpk",
            // Mono.Cecil rewrites the game's File.Replace call sites to SafeIo
            // before il2cpp converts them -- see RedirectFileReplace.cs -- and
            // applies the games' IL patches (patch-game), which also need
            // Mono.Cecil.Rocks. Named here like the rest: this list is
            // explicit so that a transitive package cannot quietly add a
            // megabyte to the APK.
            "Mono.Cecil.dll", "Mono.Cecil.Rocks.dll",
        )
    }
    into(dest)
    doFirst {
        require(File(built, "BundleSurgery.dll").isFile) {
            "bundle-surgery is not built. Run: dotnet build -c Release tools/unity/bundle-surgery"
        }
        // Emptied first, because a Copy only ever adds. Dropping a dependency
        // from the list above would otherwise leave the old assembly sitting
        // in the staging directory and it would go on being packaged --
        // which is exactly what AssetRipper.Primitives.dll did.
        delete(dest)
    }
}
tasks.named("preBuild") { dependsOn(stageBundleSurgery) }



// The FMOD export stub, compiled on the device by the fmod-bridge step into
// libfmodstudio.so (see src/main/cpp/fmodstudio/export_table.c). Only these two
// generic sources ship; the export list they include, fmod_exports.inc, is
// generated there from the user's own assemblies by `bundle-surgery
// native-exports`.
val stageFmodExports by tasks.registering(Sync::class) {
    from(layout.projectDirectory.dir("src/main/cpp/fmodstudio")) {
        include("export_table.c", "exports.S")
    }
    into(layout.projectDirectory.dir("src/main/assets/ondevice/fmod"))
}
tasks.named("preBuild") { dependsOn(stageFmodExports) }

// The patches: our own game code, shipped as SOURCE and compiled on the
// device against the user's own depot.
//
// Not as a prebuilt DLL, which was the other option. Building it here would
// mean it could only reference stock Unity -- the repo has no copy of the
// game and must not -- so every touch of a game type would have to go through
// reflection. On the device the depot is right there, so the same code can
// reference UIManager or NestedFadeGroup as ordinary typed C#, and a wrong
// signature is a compile error rather than a null at runtime.
//
// It also means nothing game-derived is ever built into an artifact we
// publish: what ships is .cs text that names types, never a binary linked
// against them.
//
// The staging directory is emptied first. A Copy task only ever adds, so a
// source that is renamed or deleted upstream would linger here and still be
// compiled on the device -- and because the device compiles the whole
// directory, a leftover copy of a renamed file is a duplicate type and a
// build failure with a confusing message ("already contains a definition
// for ..." naming a file that looks perfectly fine in the repo).
//
// Per game: games/<name>/ in the repo becomes assets/games/<id>/ -- its
// game.json, its icon and its patches -- and assets/games/catalog.json lists
// the ids. The shared patch modules, recipes and engine lines under
// core/unity/ become assets/core/: the APK's own layout, of which a game's
// build signature is a digest, so it stays put wherever the repo keeps them.
// tests/ directories are never staged: the device compiles every .cs it is
// given.
val gamesRoot: File = rootProject.file("../../games")
val coreRoot: File = rootProject.file("../../core")
/** What only Unity games are built with. */
val unityRoot: File = File(coreRoot, "unity")

// Must match the steps Recipe.kt knows. Checked here so that a typo in a
// game.json fails the build on the PC, not a port on somebody's phone.
val knownSteps = setOf(
    "acquire", "engine", "engine-patch:gamepad-keys", "unity-package:inputsystem", "safe-io", "patches", "mods",
    "il-patches", "il2cpp", "native", "fmod-bridge", "steam-stub", "native-libs", "player-image", "content-retarget",
    "toolchain", "recomp-lift", "recomp-build",
)

fun readGame(dir: File): Map<*, *> {
    val file = File(dir, "game.json")
    val json = groovy.json.JsonSlurper().parse(file) as Map<*, *>
    fun fail(msg: String): Nothing = throw GradleException("${file.path}: $msg")
    if (json["schema"] != 1) fail("schema must be 1")
    val id = json["id"] as? String ?: fail("no id")
    if (!Regex("[a-z0-9][a-z0-9-]*").matches(id)) fail("id \"$id\" must be lower-case letters, digits and dashes")
    for (key in listOf("name", "dataDir")) if (json[key] !is String) fail("no $key")
    (json["icon"] as? String)?.let { if (!File(dir, it).isFile) fail("icon $it does not exist") }
    when (val recipe = json["recipe"]) {
        "standard", null -> Unit
        is List<*> -> recipe.forEach { if (it !in knownSteps) fail("unknown recipe step \"$it\"") }
        else -> fail("recipe must be \"standard\" or a list of steps")
    }
    val core = ((json["patches"] as? Map<*, *>)?.get("core") as? List<*>).orEmpty()
    core.forEach { if (!File(unityRoot, "patches/$it").isDirectory) fail("no core patch module \"$it\"") }
    // A game that runs natively (Recomp.kt): its program, and its own recomp/ folder if it has one.
    when (val recomp = json["recomp"]) {
        null -> if (File(dir, "recomp").isDirectory) fail("has recomp/ but no \"recomp\" section")
        is Map<*, *> -> if (recomp["exe"] !is String) fail("recomp needs \"exe\": the program, relative to the depot root")
        else -> fail("recomp is {\"exe\": <program>, \"cwd\": <directory>}")
    }
    nativeLibrariesOf(dir).forEach {
        if (nativeLibraryDir(dir, it) == null) fail("nativeLibraries: no native/$it/ here or in core/unity/native/")
    }
    // IL patches: shared modules by name, and the game's own il-patches/
    // exactly when "game" says so (they are built into an assembly of their
    // own; see tools/unity/bundle-surgery/GamePatches).
    val ownIlPatches = File(dir, "il-patches").isDirectory
    when (val il = json["ilPatches"]) {
        null -> if (ownIlPatches) fail("has il-patches/ but no \"ilPatches\": {\"game\": true}")
        is Map<*, *> -> {
            (il["core"] as? List<*>).orEmpty().forEach {
                if (!File(unityRoot, "il-patches/$it").isDirectory) fail("no core IL patch module \"$it\" (core/unity/il-patches/)")
            }
            if ((il["game"] == true) != ownIlPatches) fail("ilPatches.game must be true exactly when il-patches/ exists")
        }
        else -> fail("ilPatches is {\"core\": [modules], \"game\": true|false}")
    }
    return json
}

/** Where a native library target's sources are: the game's own native/, else the shared core/unity/native/. */
fun nativeLibraryDir(gameDir: File, name: String): File? =
    listOf(File(gameDir, "native/$name"), File(unityRoot, "native/$name")).firstOrNull { File(it, "CMakeLists.txt").isFile }

/**
 * The CMake targets a game's game.json declares in "nativeLibraries", each
 * built from games/<name>/native/<target>/ (which src/main/cpp/CMakeLists.txt
 * adds wholesale) and carried in the APK as lib<target>.so.
 */
fun nativeLibrariesOf(dir: File): List<String> {
    val json = groovy.json.JsonSlurper().parse(File(dir, "game.json")) as Map<*, *>
    val libs = json["nativeLibraries"] as? List<*> ?: return emptyList()
    return libs.map { lib ->
        val name = (lib as? Map<*, *>)?.get("name") as? String
        if (name == null || !Regex("[A-Za-z0-9_]+").matches(name) || (lib["installAs"] as? String)?.endsWith(".so") != true) {
            throw GradleException("${dir.path}/game.json: nativeLibraries entries are {\"name\": <target>, \"installAs\": \"lib<name>.so\"}")
        }
        name
    }
}

/** Every game's native library targets. A function, so the android block above can ask before the vals below exist. */
fun gameNativeLibraries(): List<String> =
    rootProject.file("../../games").listFiles { f -> File(f, "game.json").isFile }.orEmpty()
        .sortedBy { it.name }.flatMap { nativeLibrariesOf(it) }.distinct()

val gameDirs: List<File> = gamesRoot.listFiles { f -> File(f, "game.json").isFile }.orEmpty().sortedBy { it.name }

val stageGames by tasks.registering(Sync::class) {
    val catalog = layout.projectDirectory.file("src/main/assets/games/catalog.json").asFile
    val ids = gameDirs.map { dir ->
        val json = readGame(dir)
        val id = json["id"] as String
        from(dir) {
            include("game.json")
            (json["icon"] as? String)?.let { include(it) }
            into(id)
        }
        from(File(dir, "patches")) {
            exclude("**/tests/**", "**/*.md")
            into("$id/patches")
        }
        // A native game's own code and manifests (Recomp.kt), compiled on the device.
        from(File(dir, "recomp")) {
            exclude("**/*.md")
            into("$id/recomp")
        }
        // The game's own IL patches, built by `make surgery` into an assembly
        // of their own; patch-game loads it as a plugin.
        if (File(dir, "il-patches").isDirectory) {
            val built = rootProject.file("../../tools/unity/bundle-surgery/bin/games/$id/IlPatches.dll")
            if (!built.isFile) throw GradleException("$id's IL patches are not built. Run: make surgery")
            from(built) { into("$id/il-patches") }
        }
        id
    }
    if (ids.toSet().size != ids.size) throw GradleException("two games share an id: $ids")
    inputs.property("ids", ids)
    into(catalog.parentFile)
    preserve { include("catalog.json") }
    doLast {
        catalog.writeText(groovy.json.JsonOutput.toJson(ids) + "\n")
    }
}
tasks.named("preBuild") { dependsOn(stageGames) }

val stageCore by tasks.registering(Sync::class) {
    from(File(unityRoot, "patches")) {
        exclude("**/tests/**", "**/*.md")
        into("patches")
    }
    from(File(unityRoot, "recipes")) { into("recipes") }
    // The Unity engine lines (EngineProfile) and anything a line names, such
    // as its own libil2cpp build script.
    from(File(unityRoot, "engines")) {
        exclude("**/*.md")
        into("engines")
    }
    into(layout.projectDirectory.dir("src/main/assets/core"))
    doFirst {
        // An engine line's IL patch modules must exist, like a game's.
        File(unityRoot, "engines").listFiles { f -> f.name.endsWith(".json") }.orEmpty().forEach { f ->
            val json = groovy.json.JsonSlurper().parse(f) as Map<*, *>
            (json["ilPatches"] as? List<*>).orEmpty().forEach {
                if (!File(unityRoot, "il-patches/$it").isDirectory) throw GradleException("${f.path}: no core IL patch module \"$it\"")
            }
        }
    }
}
tasks.named("preBuild") { dependsOn(stageCore) }

// A native game's build (Recomp.kt): x86-recomp, which lifts the user's own
// copy of the program to C++ on the device -- a small framework-dependent
// .NET app like bundle-surgery -- and, as source, what that C++ is compiled
// with there: the runtime (core/x86-recomp, without its PC test host), the second
// screen (core/dualscreen) and the build script. Nothing in it is a game's.
val stageRecomp by tasks.registering(Sync::class) {
    val built = rootProject.file("../../tools/x86-recomp/lifter/bin/Release/net8.0")
    from(built) {
        include("X86Recomp.dll", "X86Recomp.runtimeconfig.json", "X86Recomp.deps.json", "Iced.dll")
        into("x86-recomp")
    }
    from(File(coreRoot, "x86-recomp")) {
        include("include/**", "src/**", "linux/**", "android/**")
        into("runtime")
    }
    from(File(coreRoot, "dualscreen")) {
        include("*.h", "*.cpp")
        into("dualscreen")
    }
    // A game's Steam achievements, the same core the APK's Steam stub links (core/steam).
    from(File(coreRoot, "steam")) {
        include("*.h", "*.cpp", "*.inc")
        into("steam")
    }
    from(rootProject.file("../../tools/x86-recomp/ondevice/build-recomp.sh"))
    into(layout.projectDirectory.dir("src/main/assets/ondevice/recomp"))
    doFirst {
        require(File(built, "X86Recomp.dll").isFile) {
            "x86-recomp is not built. Run: make recomp"
        }
    }
}
tasks.named("preBuild") { dependsOn(stageRecomp) }

// SafeIo, staged the same way and for the same reasons, but kept apart from
// the patches above because it is compiled apart from them. The patches are
// built AGAINST the depot's Assembly-CSharp so that they can name the game's
// types; this one must not be, because Assembly-CSharp is rewritten to call
// INTO it, and two assemblies that reference each other is a cycle no
// compiler will accept. Separate directory, separate compile, one direction.
val stageIo by tasks.registering(Sync::class) {
    from(File(unityRoot, "safe-io/src")) { into("src") }
    into(layout.projectDirectory.dir("src/main/assets/ondevice/safe-io"))
}
tasks.named("preBuild") { dependsOn(stageIo) }

// mod-weaver: the build-time chainloader. Same arrangement as bundle-surgery
// -- a small framework-dependent .NET app built on a PC, carried in the APK,
// run on the device by the .NET that is already there.
val stageModWeaver by tasks.registering(Copy::class) {
    val built = rootProject.file("../../tools/unity/mod-weaver/bin/Release/net8.0")
    from(built) {
        include(
            "ModWeaver.dll", "ModWeaver.runtimeconfig.json", "ModWeaver.deps.json",
            "Mono.Cecil.dll", "Mono.Cecil.Rocks.dll", "Mono.Cecil.Mdb.dll", "Mono.Cecil.Pdb.dll",
        )
    }
    into(layout.projectDirectory.dir("src/main/assets/ondevice/mod-weaver"))
    doFirst {
        require(File(built, "ModWeaver.dll").isFile) {
            "mod-weaver is not built. Run: dotnet build -c Release tools/unity/mod-weaver"
        }
    }
}
tasks.named("preBuild") { dependsOn(stageModWeaver) }

// The BepInEx shims, shipped as source and compiled on the device for the same
// reason the patches are: a plugin and the game have to agree about what
// UnityEngine.MonoBehaviour is, and only the depot can settle that.
val stageBepInExShim by tasks.registering(Sync::class) {
    from(rootProject.file("../../tools/unity/bepinex-shim/src"))
    into(layout.projectDirectory.dir("src/main/assets/ondevice/bepinex"))
}
tasks.named("preBuild") { dependsOn(stageBepInExShim) }
