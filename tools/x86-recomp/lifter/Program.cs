// x86-recomp: lifts an x86 program to C++ for the recomp runtime: an x86-64
// Linux executable (ELF), or a Windows program (PE, 32 or 64 bits) together
// with the DLLs it ships (--module), which are lifted with it.
//
//   x86-recomp lift <program> [--module <dll>]... --out <dir> [--chunk <instructions per file>]
//              [--replace <manifest>]... [--fields <manifest>]... [--trace <manifest>] [--tso | --no-tso]
//   x86-recomp info <program> [--module <dll>]...
//   x86-recomp layout <elf> <Class>...
//
// The output is derived from the binary it is given, so it is made where the
// binary is -- on the device, from the user's own copy -- and never kept in
// the repository.

using System.Diagnostics;
using System.Text;

namespace X86Recomp;

static class Program
{
    static int Main(string[] args)
    {
        if (args.Length < 2)
        {
            Console.Error.WriteLine("usage: x86-recomp lift <program> [--module <dll>]... --out <dir> [--chunk N] [--replace F]... [--fields F]... [--trace F] [--tso | --no-tso]" +
                                    " | info <program> [--module <dll>]... | layout <elf> <Class>...");
            return 2;
        }
        try
        {
            return args[0] switch
            {
                "lift" => Lift(args[1], args.Skip(2).ToArray()),
                "info" => Info(args[1], args.Skip(2).ToArray()),
                "layout" => Layout(args[1], args.Skip(2).ToArray()),
                _ => throw new ArgumentException($"unknown command {args[0]}"),
            };
        }
        catch (Exception e)
        {
            Console.Error.WriteLine($"x86-recomp: {e.Message}");
            return 1;
        }
    }

    static string? Opt(string[] args, string name)
    {
        int i = Array.IndexOf(args, name);
        return i >= 0 && i + 1 < args.Length ? args[i + 1] : null;
    }

    /// <summary>Every value of an option that can be given more than once.</summary>
    static List<string> Opts(string[] args, string name)
    {
        var all = new List<string>();
        for (int a = 0; a < args.Length - 1; a++)
            if (args[a] == name) all.Add(args[a + 1]);
        return all;
    }

    /// <summary>The program, analysed: an ELF on its own, or a PE with the DLLs lifted with it.</summary>
    static LiftUnit Load(string path, string[] args)
    {
        if (PeFile.IsPe(path)) return new PeProgram(LoadModules(path, Opts(args, "--module")));
        if (Opts(args, "--module").Count > 0) throw new ArgumentException("--module is for a Windows program's DLLs");
        return new Program_(new ElfFile(path));
    }

    /// <summary>
    /// A Windows program and the DLLs lifted with it, each at an address of its
    /// own. The addresses are compiled into the lifted code, so they are decided
    /// here and the runtime maps each module where it was lifted for: the
    /// program at its preferred base, a DLL at its own when that is free, else
    /// after the modules placed so far. DLLs go in name order, so the same files
    /// always land in the same places.
    /// </summary>
    static List<PeFile> LoadModules(string program, List<string> dlls)
    {
        var mods = new List<PeFile> { new PeFile(program) };
        ulong limit = mods[0].Is64 ? 0x7ff00000000UL : 0x80000000UL;
        foreach (var path in dlls.OrderBy(p => Path.GetFileName(p), StringComparer.OrdinalIgnoreCase))
        {
            var m = new PeFile(path);
            if (mods.Any(o => string.Equals(o.FileName, m.FileName, StringComparison.OrdinalIgnoreCase)))
                throw new ArgumentException($"two modules are named {m.FileName}");
            bool Free(ulong b) => b + m.SizeOfImage <= limit &&
                                  mods.All(o => b + m.SizeOfImage <= o.Base || o.Base + o.SizeOfImage <= b);
            if (!Free(m.PreferredBase))
            {
                ulong b = (mods.Max(o => o.Base + o.SizeOfImage) + 0xffff) & ~0xffffUL;
                if (!Free(b)) throw new ArgumentException($"no room for {m.FileName} below 0x{limit:x}");
                m = new PeFile(path, b);
            }
            mods.Add(m);
        }
        return mods;
    }

    /// <summary>A module's file, relative to the program's folder, as the runtime finds it.</summary>
    static string ModulePath(PeProgram pe, PeFile m) =>
        Path.GetRelativePath(Path.GetDirectoryName(Path.GetFullPath(pe.Modules[0].Path))!, Path.GetFullPath(m.Path)).Replace('\\', '/');

    /// <summary>A class's members and bases with their offsets, from the binary's DWARF.</summary>
    static int Layout(string path, string[] classes)
    {
        var dwarf = new DwarfTypes(new ElfFile(path));
        foreach (var cls in classes) Console.Write(dwarf.Describe(cls));
        return 0;
    }

    static int Info(string path, string[] args)
    {
        var unit = Load(path, args);
        if (unit is PeProgram pe)
        {
            Console.Write(DescribePe(pe));
            Console.WriteLine("imports the runtime must answer, by DLL:");
            foreach (var g in pe.Imports.GroupBy(i => i.Name[..i.Name.IndexOf('!')]).OrderBy(g => g.Key))
                Console.WriteLine($"  {g.Key}: {g.Count()}");
            foreach (var p in pe.Problems) Console.WriteLine($"problem: {p}");
            return 0;
        }
        var prog = (Program_)unit;
        Console.WriteLine($"functions: {prog.Functions.Count} (from FDEs only: {prog.Functions.Values.Count(f => f.FromFde)})");
        Console.WriteLine($"imports: {prog.Imports.Count}");
        Console.WriteLine($"needed: {string.Join(", ", prog.Elf.Needed)}");
        foreach (var p in prog.Problems) Console.WriteLine($"problem: {p}");
        return 0;
    }

    /// <summary>A Windows program's modules and what was found in them.</summary>
    static string DescribePe(PeProgram pe)
    {
        var s = new StringBuilder();
        s.Append($"bits: {pe.Bits}\nmodules:\n");
        foreach (var m in pe.Modules)
        {
            int funcs = pe.Functions.Keys.Count(m.Contains);
            s.Append($"  {ModulePath(pe, m)}: base 0x{m.Base:x} (prefers 0x{m.PreferredBase:x}), size 0x{m.SizeOfImage:x}, " +
                     $"entry 0x{m.Entry:x}, {funcs} functions, {m.Imports.Count} imports, {m.Exports.Count} exports, " +
                     $"{m.Relocs.Count} relocations, build {m.BuildId}\n");
        }
        s.Append($"functions: {pe.Functions.Count}\ninstructions: {pe.Functions.Values.Sum(f => f.Insns.Count)}\n");
        s.Append($"jump tables: {pe.Functions.Values.Sum(f => f.Tables.Count)}\n");
        s.Append($"never return: {pe.NoReturn.Count}\n");
        s.Append($"imports answered by the runtime: {pe.Imports.Count} ({pe.Slots.Count} slots), at 0x{pe.ThunkLo:x}-0x{pe.ThunkHi:x}\n");
        s.Append($"imports bound between lifted modules: {pe.BoundSlots.Count} code, {pe.DataSlots.Count} data\n");
        s.Append($"exceptions: {pe.FuncInfos} C++ FuncInfo records, {pe.CatchFunclets} catch blocks, {pe.Continuations} continuations; " +
                 $"{pe.ScopeTables} SEH frames with {pe.ExceptBlocks} __except blocks; " +
                 $"{pe.Functions.Values.Count(f => f.Resumes.Count > 0)} functions resume after one\n");
        s.Append($"relocations in code that nothing reached: {pe.UnreachedCodeRelocs.Count}" +
                 $"{(pe.UnreachedCodeRelocs.Count > 0 ? " (" + string.Join(", ", pe.UnreachedCodeRelocs.Take(12).Select(a => $"0x{a:x}")) + ")" : "")}\n");
        s.Append($"relocations inside instructions, not at an operand: {pe.MisdecodedCodeRelocs.Count}" +
                 $"{(pe.MisdecodedCodeRelocs.Count > 0 ? " (" + string.Join(", ", pe.MisdecodedCodeRelocs.Take(12).Select(a => $"0x{a:x}")) + ")" : "")}\n");
        return s.ToString();
    }

    static int Lift(string path, string[] args)
    {
        string outDir = Opt(args, "--out") ?? throw new ArgumentException("--out is required");
        int chunk = int.Parse(Opt(args, "--chunk") ?? "40000");
        bool trace = args.Contains("--trace");
        var sw = Stopwatch.StartNew();
        var prog = Load(path, args);
        var elf = (prog as Program_)?.Elf;
        var pe = prog as PeProgram;
        // Replacement manifests: the runtime's own (generic) and the game's.
        for (int a = 0; a < args.Length - 1; a++)
            if (args[a] == "--replace") prog.ApplyReplacements(File.ReadAllLines(args[a + 1]));
        for (int a = 0; a < args.Length - 1; a++)
            if (args[a] == "--trace") Console.WriteLine($"tracing {prog.ApplyTrace(File.ReadAllLines(args[a + 1]))} functions");
        // Fields, sizes and functions a port's own native code names, resolved
        // against this binary into fields.h.
        var fieldManifests = new List<string>();
        for (int a = 0; a < args.Length - 1; a++)
            if (args[a] == "--fields") fieldManifests.Add(args[a + 1]);
        foreach (var f in prog.Functions.Values) prog.Decode(f);
        Console.WriteLine($"decoded {prog.Functions.Count} functions, {prog.Functions.Values.Sum(f => f.Insns.Count)} instructions in {sw.ElapsedMilliseconds} ms");

        Directory.CreateDirectory(outDir);
        // x86 keeps loads and stores in order and arm64 does not (recomp.h).
        // Windows programs count on it -- MSVC makes volatile acquire/release
        // on x86 with plain moves -- so theirs is kept unless --no-tso; an ELF
        // program keeps it with --tso.
        bool tso = pe != null ? !args.Contains("--no-tso") : args.Contains("--tso");
        var em = new Emitter(prog) { Trace = trace, Tso = tso };
        if (tso) Console.WriteLine("keeping x86's memory order (TSO) for memory other threads can see");

        // What the runtime and the lifted code must agree on about the program.
        WriteIfChanged(Path.Combine(outDir, "program.h"),
            "// Generated by x86-recomp. Do not commit.\n#pragma once\n" +
            $"#define RECOMP_GUEST32 {(prog.Bits == 32 ? 1 : 0)}   /* a 32-bit program: its memory is a 4 GB window */\n");

        // Declarations every unit sees.
        var decl = new StringBuilder();
        decl.Append("// Generated by x86-recomp from the user's own binary. Do not commit.\n#pragma once\n#include \"recomp.h\"\n\n");
        foreach (var f in prog.Functions.Values) decl.Append($"void f_{f.Start:x}(Ctx* __restrict c);\n");
        foreach (var imp in prog.Imports) decl.Append($"void plt_{imp.Sym}(Ctx* c);\n");
        // Replaced functions: the replacement is bound by name when the program
        // starts (a host module registers it); f_<va>_orig is the lifted original.
        var replaced = prog.Functions.Values.Where(f => f.Replacement != null).ToList();
        decl.Append($"\nextern RecompFn g_recomp_rp[{Math.Max(1, replaced.Count)}];\n");
        for (int k = 0; k < replaced.Count; k++)
        {
            var f = replaced[k];
            decl.Append($"void f_{f.Start:x}_orig(Ctx* __restrict c);\n#define RP_SLOT_{f.Start:x} {k}\n");
        }
        WriteIfChanged(Path.Combine(outDir, "funcs.h"), decl.ToString());

        var fields = new StringBuilder();
        fields.Append("// Generated by x86-recomp from the user's own binary. Do not commit.\n#pragma once\n#include <stdint.h>\n\n");
        if (fieldManifests.Count > 0)
        {
            DwarfTypes? types = null;
            DwarfTypes Dwarf() => types ??= elf != null ? new DwarfTypes(elf)
                : throw new InvalidDataException("fields and sizes come from debug information, which this program does not have");
            foreach (var manifest in fieldManifests)
            {
                foreach (var raw in File.ReadAllLines(manifest))
                {
                    var line = raw.Split('#')[0].Trim();
                    if (line.Length == 0) continue;
                    if (line.StartsWith("fn "))
                    {
                        // fn [<name>] <symbol>: FN_<name> is the function's address.
                        var parts = line[3..].Split(' ', StringSplitOptions.RemoveEmptyEntries);
                        string sym = parts[^1], cname = parts.Length > 1 ? parts[0] : Emitter.Sym(sym);
                        var f = prog.ByName(sym) ?? throw new InvalidDataException($"{manifest}: no function {sym}");
                        fields.Append($"constexpr uint64_t FN_{cname} = {Emitter.Hex(f.Start)};\n");
                    }
                    else if (line.StartsWith("sizeof "))
                    {
                        string cls = line[7..].Trim();
                        fields.Append($"constexpr int64_t SIZEOF_{Emitter.Sym(cls)} = {Dwarf().Size(cls)};\n");
                    }
                    else
                    {
                        fields.Append($"constexpr int64_t FIELD_{Emitter.Sym(line)} = {Dwarf().Offset(line)};\n");
                    }
                }
            }
        }
        WriteIfChanged(Path.Combine(outDir, "fields.h"), fields.ToString());

        // The code, in units of roughly [chunk] instructions so clang can work on them in parallel.
        int unit = 0, inUnit = 0;
        var code = NewUnit();
        foreach (var f in prog.Functions.Values)
        {
            em.EmitFunction(f, code);
            inUnit += f.Insns.Count;
            if (inUnit >= chunk)
            {
                WriteIfChanged(Path.Combine(outDir, $"code_{unit:D3}.cpp"), code.ToString());
                unit++; inUnit = 0; code = NewUnit();
            }
        }
        if (inUnit > 0) WriteIfChanged(Path.Combine(outDir, $"code_{unit++:D3}.cpp"), code.ToString());
        // Units an earlier lift wrote and this one did not: a unit left over
        // would define its functions twice.
        for (int stale = unit; File.Exists(Path.Combine(outDir, $"code_{stale:D3}.cpp")); stale++)
            File.Delete(Path.Combine(outDir, $"code_{stale:D3}.cpp"));

        // Imports: bound by name when the program starts to what the runtime
        // answers them with; one it does not answer fails loudly when called.
        var imps = new StringBuilder();
        imps.Append("// Generated by x86-recomp. Do not commit.\n#include \"funcs.h\"\n\n");
        imps.Append($"static RecompFn g_imp[{Math.Max(1, prog.Imports.Count)}];\n");
        // A stub pops the return address after the runtime's answer; a callee-
        // cleans (stdcall) answer pops its own arguments.
        for (int k = 0; k < prog.Imports.Count; k++)
        {
            var imp = prog.Imports[k];
            string s = imp.Sym;
            imps.Append($"static void miss_{s}(Ctx* c) {{ rt_missing_import(c, \"{Emitter.CStr(imp.Name)}\"); }}\n");
            imps.Append($"void plt_{s}(Ctx* c) {{ g_imp[{k}](c); c->rsp += {prog.Bits / 8}; }}\n");
        }
        imps.Append("\nstatic const RecompImport g_imports[] = {\n");
        for (int k = 0; k < prog.Imports.Count; k++)
        {
            var imp = prog.Imports[k];
            string s = imp.Sym;
            ulong got = pe != null ? imp.Slot : imp.Got;
            imps.Append($"  {{ {Emitter.Hex(imp.Plt)}, {Emitter.Hex(got)}, \"{Emitter.CStr(imp.Name)}\", plt_{s}, &g_imp[{k}], miss_{s} }},\n");
        }
        imps.Append("};\nconst RecompImport* recomp_imports(size_t* n) { *n = sizeof g_imports / sizeof g_imports[0]; return g_imports; }\n");
        WriteIfChanged(Path.Combine(outDir, "imports.cpp"), imps.ToString());

        // The program's description: every function's address (for calls through
        // pointers), names, relocations, replacements. It registers itself with
        // the runtime when the library holding it is loaded.
        var tab = new StringBuilder();
        tab.Append("// Generated by x86-recomp. Do not commit.\n#include \"funcs.h\"\n\n");
        tab.Append("static const RecompFunc g_funcs[] = {\n");
        foreach (var f in prog.Functions.Values) tab.Append($"  {{ {Emitter.Hex(f.Start)}, f_{f.Start:x} }},\n");
        tab.Append("};\nstatic const char* const g_names[] = {\n");
        foreach (var f in prog.Functions.Values) tab.Append($"  \"{Emitter.CStr(f.Name)}\",\n");
        tab.Append("};\nstatic const uint64_t g_landing_pads[] = {\n");
        foreach (var f in prog.Functions.Values) foreach (var lp in f.LandingPads) tab.Append($"  {Emitter.Hex(lp)},\n");
        tab.Append("  0 };\n");
        // Dynamic relocations other than the PLT's: what the dynamic linker
        // would have filled in (GOT entries, copied data objects). The runtime
        // answers them by name.
        tab.Append("static const RecompReloc g_relocs[] = {\n");
        foreach (var (addr, type, name) in elf?.DynRelocs ?? new())
        {
            var elfFile = elf!;
            var sym = elfFile.DynSymbols.FirstOrDefault(s => s.Name == name);
            // An undefined function with a value is one the program has a
            // canonical PLT entry for: its address, everywhere, is that stub.
            ulong value = sym != null && (sym.Shndx != 0 || sym.IsFunc) ? sym.Value : 0;
            ulong size = sym?.Size ?? 0;
            tab.Append($"  {{ {Emitter.Hex(addr)}, {type}, {Emitter.Hex(value)}, {size}, \"{name}\" }},\n");
        }
        tab.Append("  { 0, 0, 0, 0, \"\" } };\n");
        tab.Append($"RecompFn g_recomp_rp[{Math.Max(1, replaced.Count)}];\n");
        tab.Append("static const RecompReplacement g_replacements[] = {\n");
        for (int k = 0; k < replaced.Count; k++)
            tab.Append($"  {{ \"{Emitter.CStr(replaced[k].Replacement!)}\", {Emitter.Hex(replaced[k].Start)}, &g_recomp_rp[{k}], f_{replaced[k].Start:x}_orig }},\n");
        tab.Append("  { nullptr, 0, nullptr, nullptr } };\n");
        // A Windows program's modules: the runtime maps each from its file at
        // the base it was lifted for, as the Windows loader would have.
        if (pe != null)
        {
            tab.Append("static const RecompModule g_modules[] = {\n");
            foreach (var m in pe.Modules)
                tab.Append($"  {{ \"{Emitter.CStr(ModulePath(pe, m))}\", {Emitter.Hex(m.Base)}, {Emitter.Hex(m.PreferredBase)}, " +
                           $"{Emitter.Hex(m.SizeOfImage)}, {Emitter.Hex(m.Entry)}, \"{m.BuildId}\" }},\n");
            tab.Append("};\n");
        }
        tab.Append("const RecompImport* recomp_imports(size_t* n);\n");
        tab.Append("static RecompProgram g_program;\n");
        tab.Append("__attribute__((constructor)) static void recomp_register() {\n");
        tab.Append("  g_program.funcs = g_funcs; g_program.names = g_names; g_program.func_count = sizeof g_funcs / sizeof g_funcs[0];\n");
        tab.Append("  g_program.imports = recomp_imports(&g_program.import_count);\n");
        tab.Append("  g_program.relocs = g_relocs; g_program.reloc_count = sizeof g_relocs / sizeof g_relocs[0] - 1;\n");
        tab.Append("  g_program.landing_pads = g_landing_pads; g_program.replacements = g_replacements;\n");
        string buildId = pe != null ? pe.Modules[0].BuildId : BuildId(elf!);
        ulong entry = pe != null ? pe.Modules[0].Entry : elf!.Entry;
        tab.Append($"  g_program.entry = {Emitter.Hex(entry)}; g_program.build_id = \"{buildId}\";\n");
        tab.Append($"  g_program.code_lo = {Emitter.Hex(prog.Functions.Values.Min(f => f.Start))}; g_program.code_hi = {Emitter.Hex(prog.Functions.Values.Max(f => f.End))};\n");
        if (pe != null)
        {
            tab.Append($"  g_program.bits = {pe.Bits}; g_program.modules = g_modules; g_program.module_count = {pe.Modules.Count};\n");
            tab.Append($"  g_program.thunk_lo = {Emitter.Hex(pe.ThunkLo)}; g_program.thunk_hi = {Emitter.Hex(pe.ThunkHi)};\n");
        }
        tab.Append("  rt_register_program(&g_program);\n}\n");
        WriteIfChanged(Path.Combine(outDir, "table.cpp"), tab.ToString());

        // The report: what was lifted and what was not.
        var rep = new StringBuilder();
        rep.Append($"binary: {path}\nbuild-id: {buildId}\nfunctions: {prog.Functions.Count}\nunits: {unit}\nimports: {prog.Imports.Count}\n");
        rep.Append($"instructions: {prog.Functions.Values.Sum(f => f.Insns.Count)}\nlanding pads: {prog.Functions.Values.Sum(f => f.LandingPads.Count)}\n");
        rep.Append($"jump tables: {prog.Functions.Values.Sum(f => f.Tables.Count)}\n");
        if (pe != null) rep.Append('\n').Append(DescribePe(pe));
        rep.Append("\nunimplemented (count):\n");
        foreach (var (k, v) in em.Unimplemented.OrderByDescending(kv => kv.Value)) rep.Append($"  {v,6} {k}\n");
        rep.Append("\nproblems:\n");
        foreach (var p in prog.Problems) rep.Append($"  {p}\n");
        File.WriteAllText(Path.Combine(outDir, "report.txt"), rep.ToString());

        Console.WriteLine($"wrote {unit} units to {outDir} in {sw.ElapsedMilliseconds} ms; " +
                          $"{em.Unimplemented.Values.Sum()} unimplemented instructions ({em.Unimplemented.Count} kinds), {prog.Problems.Count} problems");
        return 0;
    }

    static StringBuilder NewUnit() => new StringBuilder("// Generated by x86-recomp from the user's own binary. Do not commit.\n#include \"funcs.h\"\n\n");

    static string BuildId(ElfFile elf)
    {
        var note = elf.Section(".note.gnu.build-id");
        if (note == null) return "";
        var b = elf.Data.AsSpan((int)note.Offset, (int)note.Size);
        uint namesz = BitConverter.ToUInt32(b), descsz = BitConverter.ToUInt32(b[4..]);
        int desc = 12 + (int)((namesz + 3) & ~3u);
        return Convert.ToHexString(b.Slice(desc, (int)descsz)).ToLowerInvariant();
    }

    /// <summary>Leaves a file's timestamp alone when its contents have not changed, so an incremental compile skips it.</summary>
    static void WriteIfChanged(string path, string text)
    {
        if (File.Exists(path) && File.ReadAllText(path) == text) return;
        File.WriteAllText(path, text);
    }
}
