using Microsoft.Win32.SafeHandles;
using System.Text;

namespace BundleSurgery;

// bundle-surgery: rewrites of Unity serialized files, bundles and assemblies
// that turn a desktop build's data into data an Android player loads. The
// launcher runs it on the device; a PC runs the same build.
//
// usage:
//   dotnet run -- <command> [args]
// Run with no command for the full usage text.
//
// Layout:
//   Commands/  one file per command or family of commands
//   Shaders/   Metal/D3D11 -> Vulkan conversion, through libshadertool
//   core/unity/il-patches/<name>/ (outside this directory) the shared IL patch
//              modules, compiled in by the csproj; see Commands/PatchGame.cs
//   GamePatches/  builds each game's own IL patches into an assembly of its own
//
// ─── Reference: Unity enum values you'll see while poking at bundles ────────
//
// GPUPlatform (in shader subprograms' platforms[]):
//   4=d3d11  9=gles3  14=metal  15=glcore  18=vulkan
//
// BuildTarget (in the inner SerializedFile header's m_TargetPlatform):
//   2=StandaloneOSX  13=Android  19=StandaloneWin64  24=StandaloneLinux64
//
// ShaderGpuProgramType (in a shader subprogram's ProgType field):
//   4=GLES3  6=GLCore32  15=DX11VertexSM40  17=DX11PixelSM40
//   23=MetalVS  24=MetalFS  25=SPIRV
//
// The compressed shader blob is a list of subprogram entries concatenated.
// Each entry starts with the magic `BA 75 0A 0C` (little-endian 202012090).
//
// On-device shader debugging (Adreno Vulkan):
//   adb shell setprop log.tag.Adreno-Vulkan VERBOSE
//   adb logcat | grep -iE '(vulkan|adreno|spirv|shader)'
// For frame captures, use RenderDoc on a Vulkan target.
internal static class Program
{
    static int Main(string[] args)
    {
        if (OperatingSystem.IsAndroid()) WriteConsoleToStderr();
        try
        {
            return Run(args);
        }
        catch (Exception e)
        {
            Console.Error.WriteLine($"  ✗ {e}");
            return 1;
        }
    }

    static void WriteConsoleToStderr()
    {
        var stderr = new FileStream(new SafeFileHandle(2, ownsHandle: false), FileAccess.Write, bufferSize: 0);
        var writer = TextWriter.Synchronized(new StreamWriter(stderr, new UTF8Encoding(false)) { AutoFlush = true });
        Console.SetOut(writer);
        Console.SetError(writer);
    }

    static int Run(string[] args)
    {
        if (args.Length < 1)
        {
            Console.Error.WriteLine("usage: BundleSurgery <command> [args]");
            Console.Error.WriteLine("commands:");
            Console.Error.WriteLine("  extract-vulkan-android <in.bundle> <out.bundle>  — extract Vulkan SPIR-V slice + retarget to Android");
            Console.Error.WriteLine("  retarget-tree <src-dir> <dst-dir>               — extract-vulkan-android over a whole bundle tree, in parallel, resumable");
            Console.Error.WriteLine("  retarget-tree <src-dir> <dst-dir> --all-files   — the same over every file, for bundles without a .bundle extension");
            Console.Error.WriteLine("  retarget-tree ... --inline-textures              — also move streamed texture pixels (.resS) into their objects (pre-2018.3 Android players)");
            Console.Error.WriteLine("  retarget-tree <src-dir> <dst-dir> --convert-shaders [--originals <dir>]");
            Console.Error.WriteLine("                                                  — vulkan-shaders + Android stamp over a whole bundle tree; the original of");
            Console.Error.WriteLine("                                                    each converted bundle is kept in (and later read from) <dir>");
            Console.Error.WriteLine("  vulkan-shaders <in> <out>                       — recompile a serialized file's (or bundle's) Metal/D3D11 shaders to Vulkan");
            Console.Error.WriteLine("  set-unity-version <file> <version>              — rewrite the Unity version stamped in a SerializedFile (e.g. strip an internal branch suffix)");
            Console.Error.WriteLine("  set-graphics-apis <globalgamemanagers> <ids>    — set BuildSettings.m_GraphicsAPIs (21=Vulkan, 11=GLES3, 17=OpenGLCore)");
            Console.Error.WriteLine("  set-build-version <globalgamemanagers> <version>— set BuildSettings.m_Version (must match the SerializedFile version)");
            Console.Error.WriteLine("  set-hdr-mode <globalgamemanagers> <mode>        — set every GraphicsSettings tier's camera HDR format (1=FP16, 2=R11G11B10)");
            Console.Error.WriteLine("  patch-catalog-path <in.bin> <out.bin> <abs-path>— repoint an Addressables catalog's content root at an absolute path");
            Console.Error.WriteLine("  redirect-file-replace <Assembly-CSharp.dll> <SafeIo.dll>");
            Console.Error.WriteLine("                                                  — point the game's File.Replace calls at SafeIo (fixes saving where ReplaceFile is unsupported)");
            Console.Error.WriteLine("  add-facades <assembly-dir> <facades-dir>        — copy in the facades the assemblies reference, transitively");
            Console.Error.WriteLine("  survey <depot-dir> [--appid <id>] [--bundles <n>] [--out <file>]  — the first step of a port: what a depot is, measured (Markdown)");
            Console.Error.WriteLine($"  patch-game <assembly-dir> [--module <name>]... [--plugin <dll>]...  — apply shared IL patch modules (core/unity/il-patches; have: {string.Join(", ", PatchGame.Modules.Keys.Order(StringComparer.Ordinal))}) and games' patch assemblies to staged assemblies");
            Console.Error.WriteLine("  native-exports <assembly-dir> <library> <out>   — list the P/Invoke entry points of <library> as X(name, index) lines for a forwarding stub");
            Console.Error.WriteLine("  stub-missing <assembly-dir> <reference-dir>     — define every type and member the assemblies use and their engine lacks, as a throwing stub (UnityLinker's job)");
            Console.Error.WriteLine("  inline-textures <file>...                       — move streamed texture pixels (.resS beside the file) into their objects, in place");
            Console.Error.WriteLine();
            Console.Error.WriteLine("inspection (diagnostic):");
            Console.Error.WriteLine("  shader-report <file> [--programs]               — bundle: shader blob chunks and platforms; serialized file or --programs:");
            Console.Error.WriteLine("                                                    per-shader platforms and program counts");
            Console.Error.WriteLine("  sampler-probe <file>                            — inspect Vulkan inline-sampler bindings");
            Console.Error.WriteLine("  metal-probe <file-or-data-dir> <output-dir>     — extract Metal source for local diagnostics; never commit the output");
            Console.Error.WriteLine();
            Console.Error.WriteLine("Shader recompilation loads libshadertool from the path in $SHADERTOOL.");
            return 2;
        }

        return args[0] switch
        {
            "extract-vulkan-android" when args.Length >= 3 => VulkanSlice.ExtractVulkanAndroid(args[1], args[2]),
            "retarget-tree" when args.Length >= 3 => RetargetTree(args),
            "vulkan-shaders" when args.Length >= 3 => ShaderRetarget.VulkanShaders(args[1], args[2]),
            "set-unity-version" when args.Length >= 3 => GameManagers.SetUnityVersion(args[1], args[2]),
            "set-graphics-apis" when args.Length >= 3 => GameManagers.SetGraphicsApis(args[1], args[2]),
            "set-build-version" when args.Length >= 3 => GameManagers.SetBuildVersion(args[1], args[2]),
            "set-hdr-mode" when args.Length >= 3 => GameManagers.SetHdrMode(args[1], args[2]),
            "patch-catalog-path" when args.Length >= 4 => CatalogPath.Patch(args[1], args[2], args[3]),
            "redirect-file-replace" when args.Length >= 3 => RedirectFileReplace.Run(args[1], args[2]),
            "add-facades" when args.Length >= 3 => Facades.Add(args[1], args[2]),
            "patch-game" when args.Length >= 2 => PatchGame.Run(args),
            "survey" when args.Length >= 2 => Survey.Run(args),
            "stub-missing" when args.Length >= 3 => StubMissing.Run(args[1], args[2]),
            "inline-textures" when args.Length >= 2 => InlineTextures.RunFiles(args.Skip(1)),
            "native-exports" when args.Length >= 4 => NativeExports.Run(args[1], args[2], args[3]),
            "shader-report" when args.Length >= 2 => ShaderReport.Run(args[1], args.Skip(2).Contains("--programs")),
            "sampler-probe" when args.Length >= 2 => SamplerProbe.Run(args[1]),
            "metal-probe" when args.Length >= 3 => MetalProbe.Run(args[1], args[2]),
            _ => Usage(),
        };
    }

    // Without --convert-shaders this is the Vulkan-slice retarget, exactly as
    // it has always been: a depot that already ships Vulkan needs nothing
    // else. The flag selects the converting retarget for Metal/D3D11 content.
    static int RetargetTree(string[] args)
    {
        var options = args.Skip(3).ToList();
        bool convert = options.Remove("--convert-shaders");
        bool allFiles = options.Remove("--all-files");
        bool inlineTextures = options.Remove("--inline-textures");
        string? originals = null;
        int at = options.IndexOf("--originals");
        if (at >= 0)
        {
            if (at + 1 >= options.Count) return Usage();
            originals = options[at + 1];
            options.RemoveRange(at, 2);
        }
        if (options.Count > 0 || (originals != null && !convert) || (allFiles && convert) || (inlineTextures && convert))
        {
            Console.Error.WriteLine("usage: retarget-tree <src-dir> <dst-dir> [--all-files] [--inline-textures] | --convert-shaders [--originals <dir>]]");
            return 2;
        }
        return convert
            ? ShaderRetarget.RetargetTree(args[1], args[2], originals)
            : VulkanSlice.RetargetTree(args[1], args[2], allFiles, inlineTextures);
    }

    static int Usage()
    {
        Console.Error.WriteLine("unknown command. Run with no arguments for usage.");
        return 2;
    }
}
