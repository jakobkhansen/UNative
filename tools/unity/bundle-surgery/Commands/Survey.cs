using System.Text;
using System.Text.Json;
using AssetsTools.NET;
using AssetsTools.NET.Extra;
using Mono.Cecil;
using Mono.Cecil.Cil;
using static BundleSurgery.Surgery;

namespace BundleSurgery;

// survey <depot-dir> [--appid <steam app id>] [--bundles <n>] [--out <file>]
//
// The first step of a port (see .github/skills/port): what a game's depot is,
// measured, so that the port's shape -- engine line, depot, recipe, IL patch
// modules, native stand-ins -- is decided from facts. Reads only; writes a
// Markdown report. Nothing in it is about a particular game: it reports what
// it finds and points each finding at the mechanism in this repository that
// handles it, where there is one.
internal static class Survey
{
    // Unity's ShaderCompilerPlatform, as shader "platforms" lists it.
    static readonly Dictionary<uint, string> ShaderPlatforms = new()
    {
        [4] = "D3D11", [5] = "GLES2", [9] = "GLES3", [14] = "Metal", [15] = "GLCore", [18] = "Vulkan",
    };

    // DllImport targets this repository already has an answer for.
    static readonly (string Library, string Meaning)[] KnownLibraries =
    {
        ("user32", "Windows UI: IL patch module `windows-imports`"),
        ("gdi32", "Windows UI: IL patch module `windows-imports`"),
        ("shell32", "Windows UI: IL patch module `windows-imports`"),
        ("steam_api", "Steamworks: the `steam-stub` step, or nothing if the game picks Steam only when it finds it"),
        ("CSteamworks", "Steamworks.NET (old): check whether the game needs Steam at all"),
        ("fmod", "FMOD: the `fmod-bridge` step (needs an arm64 FMOD in some depot)"),
        ("fmodstudio", "FMOD Studio: the `fmod-bridge` step (needs an arm64 FMOD in some depot)"),
        ("AkSoundEngine", "Wwise: a stand-in in core/unity/native (wwise2017 implements the 2017.2 integration)"),
        ("Galaxy", "GOG Galaxy: check whether the game needs it"),
        ("GalaxyCSharpGlue", "GOG Galaxy: check whether the game needs it"),
        ("XInputInterface", "XInput: usually Windows-only code paths"),
        ("InControlNative", "InControl native backend: usually Windows/macOS-only"),
    };

    // Call targets worth counting in the game's own assemblies.
    static readonly (string Method, string Meaning)[] Calls =
    {
        ("UnityEngine.Screen::get_resolutions", "empty on Android: IL patch module `screen-resolutions`"),
        ("UnityEngine.Application::get_streamingAssetsPath", "a jar: URL on Android: IL patch module `streaming-assets` if read with System.IO"),
        ("UnityEngine.Application::get_persistentDataPath", "where saves usually go (the game's folder on Android)"),
        ("System.IO.File::Replace", "needs hard links: the `safe-io` step"),
        ("System.Linq.Expressions.Expression::Compile", "IL2CPP hazard: runtime code generation"),
        ("System.Xml.Serialization.XmlSerializer::.ctor", "IL2CPP hazard: generates code at runtime"),
        ("System.Runtime.InteropServices.Marshal::GetFunctionPointerForDelegate", "IL2CPP hazard: needs [MonoPInvokeCallback] static methods"),
    };

    // Types that say which middleware the game uses.
    static readonly (string Type, string Meaning)[] Middleware =
    {
        ("InControl.InputManager", "InControl: if the game reads pads through it, IL patch module `incontrol-android`"),
        ("Rewired.ReInput", "Rewired: platform detection usually needs an IL patch (see games/ using it)"),
        ("UnityEngine.InputSystem.InputSystem", "Unity Input System: the `unity-package:inputsystem` step, `inputsystem` C# module"),
        ("FMODUnity.RuntimeManager", "FMOD for Unity"),
        ("AkSoundEngine", "Wwise for Unity"),
        ("Steamworks.SteamAPI", "Steamworks.NET"),
        ("Galaxy.Api.GalaxyInstance", "GOG Galaxy SDK"),
        ("HutongGames.PlayMaker.Fsm", "PlayMaker (reflection-heavy: no stripping)"),
        ("UnityEngine.AddressableAssets.Addressables", "Addressables: `content-retarget` with its catalog"),
        ("BepInEx.BaseUnityPlugin", "BepInEx (modded copy?)"),
    };

    public static int Run(string[] args)
    {
        var depot = Path.GetFullPath(args[1]);
        int? appId = null;
        int maxBundles = 40;
        string? outFile = null;
        for (int i = 2; i < args.Length; i++)
        {
            switch (args[i])
            {
                case "--appid" when i + 1 < args.Length: appId = int.Parse(args[++i]); break;
                case "--bundles" when i + 1 < args.Length: maxBundles = int.Parse(args[++i]); break;
                case "--out" when i + 1 < args.Length: outFile = args[++i]; break;
                default: Console.Error.WriteLine($"  ✗ survey: unexpected argument {args[i]}"); return 2;
            }
        }
        if (!Directory.Exists(depot)) { Console.Error.WriteLine($"  ✗ no such folder {depot}"); return 1; }

        var md = new StringBuilder();
        void Line(string s = "") => md.AppendLine(s);
        Line($"# Survey of {depot}");
        Line();

        // ── Layout ───────────────────────────────────────────────────────
        var data = FindDataDirs(depot);
        Line("## Layout");
        Line();
        if (data.Count == 0)
        {
            Line("No Unity data folder (a folder with `globalgamemanagers`) found within four levels.");
            Emit(md, outFile);
            return 1;
        }
        foreach (var d in data) Line($"- data folder: `{Path.GetRelativePath(depot, d)}`");
        var dataDir = data[0];
        var players = Directory.EnumerateFiles(depot, "UnityPlayer.*", SearchOption.AllDirectories)
            .Select(Path.GetFileName).Distinct().ToList();
        Line($"- player library: {(players.Count == 0 ? "none found (macOS bundles keep it in Contents/Frameworks)" : string.Join(", ", players))}");
        var manifests = Directory.Exists(Path.Combine(depot, ".DepotDownloader"))
            ? Directory.EnumerateFiles(Path.Combine(depot, ".DepotDownloader"), "*.manifest").Select(Path.GetFileNameWithoutExtension).ToList()
            : new List<string?>();
        if (manifests.Count > 0) Line($"- DepotDownloader manifests (depot_manifest): {string.Join(", ", manifests)}");
        Line();

        // ── Unity ────────────────────────────────────────────────────────
        Line("## Unity");
        Line();
        var (format, version, target) = SerializedHeader(Path.Combine(dataDir, "globalgamemanagers"));
        Line($"- version: **{version}** (serialized format {format}, build target {target})");
        var line = string.Join(".", (version ?? "").Split('.').Take(2));
        var repo = FindRepo();
        if (repo != null)
        {
            var known = Directory.EnumerateFiles(Path.Combine(repo, "core", "unity", "engines"), "*.json").Select(Path.GetFileNameWithoutExtension).ToList();
            Line(known.Contains(line)
                ? $"- engine line `{line}`: **known** (`core/unity/engines/{line}.json`)"
                : $"- engine line `{line}`: **not known** -- adding `core/unity/engines/{line}.json` is part of this port (known: {string.Join(", ", known)})");
        }
        var managed = Path.Combine(dataDir, "Managed");
        bool mono = Directory.Exists(managed) && File.Exists(Path.Combine(managed, "Assembly-CSharp.dll"));
        bool il2cpp = Directory.Exists(Path.Combine(dataDir, "il2cpp_data")) ||
                      Directory.EnumerateFiles(depot, "GameAssembly.*", SearchOption.AllDirectories).Any();
        Line($"- scripting backend: {(mono ? "**Mono** (Managed/Assembly-CSharp.dll): portable" : il2cpp ? "**IL2CPP already** (GameAssembly): this pipeline needs the managed assemblies -- stop and report" : "unknown")}");
        if (mono)
        {
            var corlib = Path.Combine(managed, "mscorlib.dll");
            if (File.Exists(corlib))
            {
                using var m = ModuleDefinition.ReadModule(corlib);
                Line($"- class library: mscorlib {m.Assembly.Name.Version} (runtime {m.RuntimeVersion})");
            }
        }
        var monoDirs = new[] { "Mono", "MonoBleedingEdge" }.Where(n => Directory.Exists(Path.Combine(dataDir, n)) || Directory.Exists(Path.Combine(depot, n))).ToList();
        if (monoDirs.Count > 0) Line($"- Mono runtime folder: {string.Join(", ", monoDirs)}");
        Line();

        // ── Content and shaders ──────────────────────────────────────────
        Line("## Content and shaders");
        Line();
        var streaming = Path.Combine(dataDir, "StreamingAssets");
        var aa = Path.Combine(streaming, "aa");
        Line($"- Addressables: {(Directory.Exists(aa) ? $"yes (`StreamingAssets/aa`, {Directory.EnumerateFiles(aa, "*.bundle", SearchOption.AllDirectories).Count()} bundles)" : "no")}");
        var bundles = Directory.Exists(streaming)
            ? Directory.EnumerateFiles(streaming, "*", SearchOption.AllDirectories).Where(IsBundle).ToList()
            : new List<string>();
        Line($"- AssetBundles in StreamingAssets: {bundles.Count}" + (bundles.Count > 0 && !Directory.Exists(aa) ? " (a plain bundle tree: game.json `player.bundles`)" : ""));
        var resS = Directory.EnumerateFiles(dataDir, "*.resS", SearchOption.TopDirectoryOnly).Count();
        Line($"- streamed resources (.resS) beside the data: {resS}");
        var serialized = Directory.EnumerateFiles(dataDir).Where(f =>
            Path.GetFileName(f) is "globalgamemanagers" or "globalgamemanagers.assets" or "resources.assets" ||
            Path.GetFileName(f).StartsWith("level", StringComparison.Ordinal) && !f.EndsWith(".resS") ||
            Path.GetFileName(f).StartsWith("sharedassets", StringComparison.Ordinal) && f.EndsWith(".assets")).ToList();
        var builtinExtra = Path.Combine(dataDir, "Resources", "unity_builtin_extra");
        if (File.Exists(builtinExtra)) serialized.Add(builtinExtra);
        var sample = bundles
            .OrderByDescending(b => Path.GetFileName(b).Contains("shader", StringComparison.OrdinalIgnoreCase))
            .ThenByDescending(b => new FileInfo(b).Length)
            .Take(maxBundles).ToList();
        var mixes = new Dictionary<string, int>();
        int shaders = 0;
        foreach (var file in serialized.Concat(sample))
        {
            try { shaders += CountShaders(file, mixes); }
            catch (Exception e) { Line($"  - could not read `{Path.GetFileName(file)}`: {e.GetType().Name}"); }
        }
        Line($"- shaders read: {shaders} (from {serialized.Count} serialized file(s) and {sample.Count} of {bundles.Count} bundle(s); `--bundles` reads more)");
        foreach (var (mix, n) in mixes.OrderByDescending(kv => kv.Value)) Line($"  - {n} × {mix}");
        Line(mixes.Keys.Any(k => k.Contains("Vulkan"))
            ? "- Vulkan programs are present: the Vulkan slice route (no shader conversion)"
            : "- no Vulkan programs read: shaders need converting (Metal or D3D11 to Vulkan) or another platform's depot");
        Line();

        if (!mono) { Emit(md, outFile); return 0; }

        // ── Code ────────────────────────────────────────────────────────
        var modules = new List<(string Name, ModuleDefinition Module)>();
        foreach (var dll in Directory.EnumerateFiles(managed, "*.dll").OrderBy(f => f, StringComparer.Ordinal))
        {
            try { modules.Add((Path.GetFileName(dll), ModuleDefinition.ReadModule(dll))); }
            catch { /* not a managed assembly */ }
        }
        bool IsGameAssembly(string n) => !(n is "mscorlib.dll" or "netstandard.dll" || n.StartsWith("System", StringComparison.Ordinal) ||
            n.StartsWith("Mono.", StringComparison.Ordinal) || n.StartsWith("UnityEngine", StringComparison.Ordinal) || n.StartsWith("Unity.", StringComparison.Ordinal));
        var game = modules.Where(m => IsGameAssembly(m.Name)).ToList();

        Line("## Middleware");
        Line();
        foreach (var (type, meaning) in Middleware)
        {
            var hit = modules.FirstOrDefault(m => m.Module.GetType(type) != null);
            if (hit.Module != null) Line($"- {meaning} (`{type}` in {hit.Name})");
        }
        Line();

        Line("## Native code the managed assemblies import");
        Line();
        var imports = new SortedDictionary<string, SortedSet<string>>(StringComparer.OrdinalIgnoreCase);
        var importAssemblies = new Dictionary<string, SortedSet<string>>(StringComparer.OrdinalIgnoreCase);
        foreach (var (name, module) in game)
            foreach (var method in module.GetTypes().SelectMany(t => t.Methods).Where(m => m.IsPInvokeImpl && m.PInvokeInfo != null))
            {
                var lib = method.PInvokeInfo.Module.Name;
                if (lib.EndsWith(".dll", StringComparison.OrdinalIgnoreCase)) lib = lib[..^4];
                (imports.TryGetValue(lib, out var set) ? set : imports[lib] = new()).Add(method.PInvokeInfo.EntryPoint ?? method.Name);
                (importAssemblies.TryGetValue(lib, out var a) ? a : importAssemblies[lib] = new()).Add(name);
            }
        if (imports.Count == 0) Line("None in the game's own assemblies.");
        foreach (var (lib, entries) in imports)
        {
            var meaning = KnownLibraries.FirstOrDefault(k => lib.StartsWith(k.Library, StringComparison.OrdinalIgnoreCase)).Meaning;
            Line($"- `{lib}`: {entries.Count} entry point(s), from {string.Join(", ", importAssemblies[lib])}{(meaning != null ? $" -- {meaning}" : "")}");
        }
        var plugins = Path.Combine(dataDir, "Plugins");
        if (Directory.Exists(plugins))
        {
            var files = Directory.EnumerateFiles(plugins, "*", SearchOption.AllDirectories).Select(f => Path.GetRelativePath(plugins, f)).ToList();
            Line($"- `Plugins/`: {string.Join(", ", files.Take(30))}{(files.Count > 30 ? ", ..." : "")}");
        }
        Line("Which of these the game reaches on a non-Windows platform decides what needs a stand-in: follow the call sites and the checks that guard them.");
        Line();

        Line("## Calls worth knowing about (game assemblies)");
        Line();
        var counts = new Dictionary<string, int>();
        int stringBuilderLength = 0, argb32 = 0, callbacks = 0, emit = 0;
        foreach (var (_, module) in game)
        {
            emit += module.GetTypeReferences().Count(t => t.Namespace == "System.Reflection.Emit");
            foreach (var method in module.GetTypes().SelectMany(t => t.Methods))
            {
                if (method.CustomAttributes.Any(a => a.AttributeType.Name == "MonoPInvokeCallbackAttribute")) callbacks++;
                if (!method.HasBody) continue;
                foreach (var i in method.Body.Instructions)
                {
                    if (i.Operand is not MethodReference m) continue;
                    var key = $"{m.DeclaringType.FullName}::{m.Name}";
                    if (Calls.Any(c => c.Method == key)) counts[key] = counts.GetValueOrDefault(key) + 1;
                    if (key == "System.String::get_Length" && Il.LocalLoaded(method, i.Previous)?.VariableType.FullName == "System.Text.StringBuilder") stringBuilderLength++;
                    if (i.OpCode == OpCodes.Newobj && m.DeclaringType.FullName == "UnityEngine.Texture2D" && m.Parameters.Count == 4 &&
                        Il.Constant(i.Previous?.Previous) == 5) argb32++;
                    if (m.DeclaringType.FullName == "UnityEngine.PlayerPrefs") counts["UnityEngine.PlayerPrefs"] = counts.GetValueOrDefault("UnityEngine.PlayerPrefs") + 1;
                }
            }
        }
        foreach (var (method, meaning) in Calls)
            if (counts.TryGetValue(method, out var n)) Line($"- `{method}` × {n}: {meaning}");
        if (counts.TryGetValue("UnityEngine.PlayerPrefs", out var prefs)) Line($"- `UnityEngine.PlayerPrefs` × {prefs}: settings (SharedPreferences on Android)");
        if (stringBuilderLength > 0) Line($"- `String::get_Length` on a StringBuilder × {stringBuilderLength}: IL patch module `stringbuilder-length`");
        if (argb32 > 0) Line($"- `new Texture2D(..., ARGB32, ...)` × {argb32}: see the engine line's `argb32-textures` if it has one");
        if (emit > 0) Line($"- System.Reflection.Emit referenced ({emit} type reference(s)): IL2CPP hazard");
        if (callbacks > 0) Line($"- `[MonoPInvokeCallback]` methods: {callbacks} (native-to-managed callbacks)");
        Line();

        foreach (var (_, module) in modules) module.Dispose();

        // ── Steam ───────────────────────────────────────────────────────
        if (appId != null) SteamSection(md, appId.Value);

        Emit(md, outFile);
        return 0;
    }

    static void Emit(StringBuilder md, string? outFile)
    {
        if (outFile != null) { File.WriteAllText(outFile, md.ToString()); Console.Error.WriteLine($"  survey written to {outFile}"); }
        else Console.Write(md.ToString());
    }

    static List<string> FindDataDirs(string depot)
    {
        var found = new List<string>();
        void Walk(string dir, int depth)
        {
            if (File.Exists(Path.Combine(dir, "globalgamemanagers"))) { found.Add(dir); return; }
            if (depth == 0) return;
            foreach (var sub in Directory.EnumerateDirectories(dir).OrderBy(d => d, StringComparer.Ordinal))
            {
                var name = Path.GetFileName(sub);
                if (name is "StreamingAssets" or "Managed" or ".DepotDownloader") continue;
                Walk(sub, depth - 1);
            }
        }
        Walk(depot, 4);
        return found;
    }

    /// <summary>A SerializedFile header: format version, Unity version, build target.</summary>
    static (int Format, string? Version, int Target) SerializedHeader(string path)
    {
        var bytes = new byte[256];
        using (var f = File.OpenRead(path)) _ = f.Read(bytes, 0, bytes.Length);
        int format = (bytes[8] << 24) | (bytes[9] << 16) | (bytes[10] << 8) | bytes[11];
        int start = format >= 22 ? 48 : 20;
        int end = Array.IndexOf(bytes, (byte)0, start);
        var version = end > start ? Encoding.ASCII.GetString(bytes, start, end - start) : null;
        int target = end > 0 && end + 5 <= bytes.Length ? BitConverter.ToInt32(bytes, end + 1) : -1;
        return (format, version, target);
    }

    static int CountShaders(string path, Dictionary<string, int> mixes)
    {
        var manager = NewManager();
        var files = new List<AssetsFileInstance>();
        try
        {
            if (IsBundle(path))
            {
                var bundle = manager.LoadBundleFile(path, true);
                manager.LoadClassDatabaseFromPackage(bundle.file.Header.EngineVersion);
                foreach (var dirInfo in bundle.file.BlockAndDirInfo.DirectoryInfos)
                    if ((dirInfo.Flags & 4) != 0) files.Add(manager.LoadAssetsFileFromBundle(bundle, dirInfo.Name));
            }
            else
            {
                var afile = manager.LoadAssetsFile(path);
                manager.LoadClassDatabaseFromPackage(afile.file.Metadata.UnityVersion);
                files.Add(afile);
            }
            int n = 0;
            foreach (var afile in files)
                foreach (var info in afile.file.GetAssetsOfType(AssetClassID.Shader))
                {
                    var bf = manager.GetBaseField(afile, info);
                    if (bf == null) continue;
                    n++;
                    var mix = string.Join(" + ", bf["platforms"]["Array"].Children.Select(c => c.AsUInt)
                        .Select(p => ShaderPlatforms.GetValueOrDefault(p, $"#{p}")).Distinct().OrderBy(s => s, StringComparer.Ordinal));
                    mixes[mix] = mixes.GetValueOrDefault(mix) + 1;
                }
            return n;
        }
        finally { manager.UnloadAll(); }
    }

    static string? FindRepo()
    {
        for (var d = new DirectoryInfo(AppContext.BaseDirectory); d != null; d = d.Parent)
            if (Directory.Exists(Path.Combine(d.FullName, "core", "unity", "engines")) && Directory.Exists(Path.Combine(d.FullName, "games")))
                return d.FullName;
        return null;
    }

    // Steam's public app info, through api.steamcmd.net: the depots (which
    // platform each is) and the Auto-Cloud rules the launcher reads itself.
    static void SteamSection(StringBuilder md, int appId)
    {
        md.AppendLine($"## Steam app {appId}");
        md.AppendLine();
        try
        {
            using var http = new HttpClient { Timeout = TimeSpan.FromSeconds(30) };
            var json = http.GetStringAsync($"https://api.steamcmd.net/v1/info/{appId}").GetAwaiter().GetResult();
            using var doc = JsonDocument.Parse(json);
            var app = doc.RootElement.GetProperty("data").GetProperty(appId.ToString());
            if (app.TryGetProperty("depots", out var depots))
                foreach (var d in depots.EnumerateObject().Where(d => int.TryParse(d.Name, out _)))
                {
                    var os = d.Value.TryGetProperty("config", out var c) && c.TryGetProperty("oslist", out var o) ? o.GetString() : "any";
                    var name = d.Value.TryGetProperty("name", out var n) ? n.GetString() : "";
                    md.AppendLine($"- depot {d.Name}: {os} {name}");
                }
            if (app.TryGetProperty("ufs", out var ufs))
            {
                md.AppendLine();
                md.AppendLine("Auto-Cloud (`ufs`), which the launcher resolves itself when the game has no explicit `cloud` layout:");
                md.AppendLine();
                md.AppendLine("```json");
                md.AppendLine(JsonSerializer.Serialize(ufs, new JsonSerializerOptions { WriteIndented = true }));
                md.AppendLine("```");
            }
            else md.AppendLine("- no Auto-Cloud rules (`ufs`): no Steam Cloud saves without a game.json `cloud` section");
        }
        catch (Exception e)
        {
            md.AppendLine($"- could not fetch the app info: {e.Message}");
        }
        md.AppendLine();
    }
}
