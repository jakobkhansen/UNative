// What the lifter knows about the program before it writes a line of C:
// its functions, its imports, the jump tables in its switches.
//
// Function boundaries come from the symbol table when there is one, which
// is exact, and from the exception frame descriptors (.eh_frame), which
// cover every function the compiler emitted unwind information for -- every
// function of a C++ program built with exceptions, symbol table or not.

using Iced.Intel;

namespace X86Recomp;

sealed class JumpTable
{
    public ulong JumpIp;
    public ulong Table;
    /// <summary>The register the table is indexed with (full 64-bit register).</summary>
    public Register Index;
    public List<ulong> Targets = new();
    /// <summary>
    /// Each target's index (a case of the switch), when they are not 0, 1, 2...:
    /// a table can count down from its address, or have entries no index reaches.
    /// </summary>
    public List<long> Indexes = new();

    public long IndexOf(int k) => Indexes.Count > 0 ? Indexes[k] : k;
    public ulong Slot(int k, int w) => (ulong)((long)Table + IndexOf(k) * w);
    public bool Plain => Indexes.Count == 0;
}

sealed class Function
{
    public ulong Start, End;
    public string Name = "";
    public List<string> Aliases = new();
    public List<Instruction> Insns = new();
    public HashSet<ulong> Labels = new();
    public Dictionary<ulong, JumpTable> Tables = new();
    /// <summary>
    /// The addresses of its instructions, when it was found by following its
    /// code rather than given as a range (a PE has no symbol table to give
    /// one): what is inside it is what it reaches, not what lies between its
    /// first and last byte.
    /// </summary>
    public HashSet<ulong>? Body;
    /// <summary>Landing pads (from the LSDA), which are also labels.</summary>
    public SortedSet<ulong> LandingPads = new();
    public ulong Lsda;
    public bool FromFde;
    /// <summary>
    /// Where a non-local jump resumes it: the return address of a call to
    /// setjmp (a longjmp), or where exception handling goes on in it (a C++
    /// catch's continuation, an __except block). A function with any gets a
    /// resume dispatcher.
    /// </summary>
    public SortedSet<ulong> Resumes = new();
    /// <summary>
    /// Set when a replacement manifest names this function: callers reach
    /// rp_[Replacement] (host code), which may call the lifted original.
    /// </summary>
    public string? Replacement;
    /// <summary>Log entry (arguments) and every return (results): a diagnostic, from --trace.</summary>
    public bool Traced;

    /// <summary>Whether a branch to [va] stays inside this function.</summary>
    public bool Contains(ulong va) => Body != null ? Body.Contains(va) : va >= Start && va < End;
}

sealed class Import
{
    public required string Name;
    public ulong Plt;   // the PLT stub's address: what the program calls and takes the address of
    public ulong Got;
    /// <summary>A PE's IAT slot: what the program calls through.</summary>
    public ulong Slot;
    /// <summary>The import's C identifier (plt_[Sym]), unique in the program.</summary>
    public string Sym = "";
}

/// <summary>
/// What the emitter and the output need from an analysed program, whatever
/// its format: its functions, its imports and how it calls them, its word size.
/// </summary>
abstract class LiftUnit
{
    public readonly SortedDictionary<ulong, Function> Functions = new();
    public readonly Dictionary<ulong, Import> ImportsByPlt = new();
    /// <summary>Imports called through a memory slot (a PE's IAT): `call [slot]`.</summary>
    public readonly Dictionary<ulong, Import> ImportsBySlot = new();
    public readonly List<Import> Imports = new();
    public readonly List<string> Problems = new();
    /// <summary>32 or 64: the width of the stack slots, return addresses and pointers.</summary>
    public int Bits = 64;

    public abstract void Decode(Function f);

    /// <summary>Gives every import a C identifier of its own: names that differ only in punctuation stay apart.</summary>
    protected void NameImports()
    {
        var used = new HashSet<string>();
        foreach (var imp in Imports)
        {
            string s = Emitter.Sym(imp.Name), u = s;
            for (int n = 2; !used.Add(u); n++) u = $"{s}_{n}";
            imp.Sym = u;
        }
    }

    public Function? Containing(ulong va)
    {
        // Few enough functions that a linear fallback is fine; callers use it rarely.
        foreach (var f in Functions.Values)
            if (va >= f.Start && va < f.End) return f;
        return null;
    }

    /// <summary>A function by any of its symbol names.</summary>
    public Function? ByName(string name) =>
        Functions.Values.FirstOrDefault(f => f.Name == name || f.Aliases.Contains(name));

    /// <summary>
    /// Applies a replacement manifest: one symbol name per line (# comments).
    /// Every name must resolve, so a manifest written for another version of
    /// the binary fails here rather than silently replacing nothing.
    /// </summary>
    public void ApplyReplacements(IEnumerable<string> lines)
    {
        foreach (var raw in lines)
        {
            var line = raw.Split('#')[0].Trim();
            if (line.Length == 0) continue;
            var f = ByName(line) ?? throw new InvalidDataException($"replacement manifest: no function named {line}");
            f.Replacement = line;
        }
    }

    /// <summary>
    /// Marks functions for tracing: one name per line, or a prefix ending in
    /// '*'. A diagnostic for bringing a port up, never for a shipped build.
    /// </summary>
    public int ApplyTrace(IEnumerable<string> lines)
    {
        int n = 0;
        foreach (var raw in lines)
        {
            var line = raw.Split('#')[0].Trim();
            if (line.Length == 0) continue;
            bool prefix = line.EndsWith('*');
            string key = prefix ? line[..^1] : line;
            foreach (var f in Functions.Values)
            {
                bool hit = prefix ? f.Name.StartsWith(key) || f.Aliases.Any(a => a.StartsWith(key))
                                  : f.Name == key || f.Aliases.Contains(key);
                if (hit && !f.Traced) { f.Traced = true; n++; }
            }
        }
        return n;
    }
}

sealed class Program_ : LiftUnit
{
    public readonly ElfFile Elf;
    public readonly List<(ulong Start, ulong End, ulong Lsda)> Fdes = new();

    /// <summary>Imports that return twice: a longjmp comes back through them.</summary>
    static readonly HashSet<string> SetjmpNames = new() { "_setjmp", "setjmp", "__sigsetjmp", "sigsetjmp" };

    public Program_(ElfFile elf)
    {
        Elf = elf;
        if (elf.Machine != ElfFile.EM_X86_64) throw new InvalidDataException("not an x86-64 binary");
        if (elf.Type != ElfFile.ET_EXEC)
            throw new InvalidDataException("only position-dependent executables (ET_EXEC) are supported so far");
        FindImports();
        NameImports();
        Eh.ReadFdes(elf, Fdes);
        FindFunctions();
    }

    void FindImports()
    {
        var plt = Elf.Section(".plt");
        if (plt == null) return;
        var gotToName = Elf.PltRelocs.ToDictionary(r => r.Got, r => r.Name);
        var bytes = Elf.Bytes(plt.Addr, (int)plt.Size).ToArray();
        var dec = Iced.Intel.Decoder.Create(64, new ByteArrayCodeReader(bytes), plt.Addr);
        // Every stub is 16 bytes and starts with `jmp [rip+GOT slot]`.
        for (ulong a = plt.Addr + 16; a + 16 <= plt.Addr + plt.Size; a += 16)
        {
            dec.IP = a;
            var reader = new ByteArrayCodeReader(bytes, (int)(a - plt.Addr), 16);
            var d = Iced.Intel.Decoder.Create(64, reader, a);
            var ins = d.Decode();
            if (ins.Mnemonic != Mnemonic.Jmp || !ins.IsIPRelativeMemoryOperand) continue;
            ulong got = ins.IPRelativeMemoryAddress;
            if (!gotToName.TryGetValue(got, out var name)) continue;
            var imp = new Import { Name = name, Plt = a, Got = got };
            Imports.Add(imp);
            ImportsByPlt[a] = imp;
        }
        if (Imports.Count != Elf.PltRelocs.Count)
            Problems.Add($"PLT: {Imports.Count} stubs recognised for {Elf.PltRelocs.Count} PLT relocations");
    }

    bool InExec(ulong va)
    {
        var s = Elf.SectionAt(va);
        return s != null && s.IsExec && s.Name != ".plt";
    }

    void FindFunctions()
    {
        foreach (var s in Elf.Symbols.Where(s => s.IsFunc && s.Value != 0 && s.Size > 0 && InExec(s.Value)))
        {
            if (Functions.TryGetValue(s.Value, out var f))
            {
                if (!f.Aliases.Contains(s.Name) && f.Name != s.Name) f.Aliases.Add(s.Name);
                if (s.Value + s.Size > f.End) f.End = s.Value + s.Size;
                continue;
            }
            Functions[s.Value] = new Function { Start = s.Value, End = s.Value + s.Size, Name = s.Name };
        }
        // Functions the symbol table does not name (or a stripped binary): from the FDEs.
        foreach (var (start, end, lsda) in Fdes)
        {
            if (Functions.TryGetValue(start, out var f))
            {
                f.Lsda = lsda;
                if (end > f.End) f.End = end;
                continue;
            }
            if (!InExec(start)) continue;
            if (Containing(start) != null) continue;
            Functions[start] = new Function { Start = start, End = end, Name = $"fde_{start:x}", FromFde = true, Lsda = lsda };
        }
        // The entry point, if nothing named it.
        if (!Functions.ContainsKey(Elf.Entry) && InExec(Elf.Entry))
            Problems.Add($"entry point 0x{Elf.Entry:x} is not a known function start");
        // Symbols with no size (crti's _init and _fini, crtbegin's helpers,
        // hand-written assembly): each runs to the next function start known
        // from any source, or the end of its section.
        var sizeless = Elf.Symbols.Where(s => s.IsFunc && s.Value != 0 && s.Size == 0 && InExec(s.Value))
            .Select(s => s).GroupBy(s => s.Value).Select(g => g.First()).OrderBy(s => s.Value).ToList();
        var starts = new SortedSet<ulong>(Functions.Keys);
        foreach (var s in sizeless) starts.Add(s.Value);
        foreach (var s in sizeless)
        {
            if (Functions.ContainsKey(s.Value)) continue;
            if (Containing(s.Value) != null) continue;
            var sec = Elf.SectionAt(s.Value)!;
            ulong end = sec.Addr + sec.Size;
            var next = starts.GetViewBetween(s.Value + 1, ulong.MaxValue);
            if (next.Count > 0) end = Math.Min(end, next.Min);
            Functions[s.Value] = new Function { Start = s.Value, End = end, Name = s.Name };
        }
        // Names for functions found only by their FDE, where a sizeless symbol names them.
        foreach (var s in Elf.Symbols.Where(s => s.IsFunc && s.Value != 0 && s.Size == 0))
            if (Functions.TryGetValue(s.Value, out var f) && f.FromFde && f.Name.StartsWith("fde_")) f.Name = s.Name;
    }

    public override void Decode(Function f)
    {
        var bytes = Elf.Bytes(f.Start, (int)(f.End - f.Start)).ToArray();
        var dec = Iced.Intel.Decoder.Create(64, new ByteArrayCodeReader(bytes), f.Start);
        ulong end = f.Start + (ulong)bytes.Length;
        while (dec.IP < end)
        {
            dec.Decode(out var ins);
            if (ins.IsInvalid)
            {
                Problems.Add($"{f.Name}: undecodable bytes at 0x{ins.IP:x}");
                break;
            }
            f.Insns.Add(ins);
        }
        FindLabels(f);
        if (f.Lsda != 0)
        {
            foreach (var lp in Eh.LandingPads(Elf, f.Lsda, f.Start))
            {
                f.LandingPads.Add(lp);
                f.Labels.Add(lp);
            }
        }
    }

    void FindLabels(Function f)
    {
        for (int i = 0; i < f.Insns.Count; i++)
        {
            var ins = f.Insns[i];
            if (ins.Mnemonic == Mnemonic.Call && ins.Op0Kind == OpKind.NearBranch64 &&
                ImportsByPlt.TryGetValue(ins.NearBranchTarget, out var imp) && SetjmpNames.Contains(imp.Name))
            {
                f.Resumes.Add(ins.NextIP);
                f.Labels.Add(ins.NextIP);
            }
            switch (ins.FlowControl)
            {
                case FlowControl.ConditionalBranch:
                case FlowControl.UnconditionalBranch:
                    if (ins.Op0Kind is OpKind.NearBranch64 or OpKind.NearBranch32 or OpKind.NearBranch16)
                    {
                        ulong t = ins.NearBranchTarget;
                        if (t >= f.Start && t < f.End) f.Labels.Add(t);
                    }
                    break;
                case FlowControl.IndirectBranch:
                    var jt = FindJumpTable(f, i);
                    if (jt != null)
                    {
                        f.Tables[ins.IP] = jt;
                        foreach (var t in jt.Targets) f.Labels.Add(t);
                    }
                    break;
            }
        }
    }

    /// <summary>
    /// GCC's switch: `cmp idx, N; ja default; ... jmp [8*idx + table]`, or
    /// the table entry loaded into a register first and jumped through.
    /// </summary>
    JumpTable? FindJumpTable(Function f, int at)
    {
        var jmp = f.Insns[at];
        Register index;
        ulong table;
        if (jmp.Op0Kind == OpKind.Memory && jmp.MemoryBase == Register.None && jmp.MemoryIndexScale == 8 &&
            jmp.MemoryIndex != Register.None)
        {
            index = jmp.MemoryIndex;
            table = jmp.MemoryDisplacement64;
        }
        else if (jmp.Op0Kind == OpKind.Register && at > 0)
        {
            var load = f.Insns[at - 1];
            if (load.Mnemonic != Mnemonic.Mov || load.Op0Kind != OpKind.Register || load.Op0Register != jmp.Op0Register ||
                load.Op1Kind != OpKind.Memory || load.MemoryBase != Register.None || load.MemoryIndexScale != 8 ||
                load.MemoryIndex == Register.None)
                return null;
            index = load.MemoryIndex;
            table = load.MemoryDisplacement64;
        }
        else return null;

        // The bound is the `cmp x, N; ja default` that guards the jump. x is not
        // always the index register: GCC may compare a copy (`cmp r10b, N` then
        // `movzx esi, r10b`) or the memory it then loads the index from.
        int count = -1;
        for (int k = at - 1; k >= 1 && k >= at - 16; k--)
        {
            var br = f.Insns[k];
            if (br.Mnemonic is not (Mnemonic.Ja or Mnemonic.Jae)) continue;
            var p = f.Insns[k - 1];
            if (p.Mnemonic == Mnemonic.Cmp && p.OpCount == 2 &&
                p.Op1Kind is OpKind.Immediate8 or OpKind.Immediate8to32 or OpKind.Immediate8to64 or OpKind.Immediate32 or OpKind.Immediate32to64 or OpKind.Immediate16 or OpKind.Immediate8to16)
            {
                ulong imm = p.GetImmediate(1);
                int size = p.Op0Kind == OpKind.Register ? p.Op0Register.GetSize() : p.MemorySize.GetSize();
                if (size < 8) imm &= (1UL << (size * 8)) - 1;
                count = (int)Math.Min(imm + (br.Mnemonic == Mnemonic.Ja ? 1UL : 0UL), 65536);
            }
            break;
        }
        var full = index.GetFullRegister();
        var jt = new JumpTable { JumpIp = jmp.IP, Table = table, Index = full };
        int limit = count > 0 ? count : 4096;
        for (int k = 0; k < limit; k++)
        {
            if (!Elf.TryReadU64(table + (ulong)(8 * k), out var t)) break;
            if (t < f.Start || t >= f.End)
            {
                if (count > 0) Problems.Add($"{f.Name}: jump table 0x{table:x} entry {k} -> 0x{t:x} leaves the function");
                break;
            }
            jt.Targets.Add(t);
        }
        if (jt.Targets.Count == 0) return null;
        if (count < 0) Problems.Add($"{f.Name}: jump table at 0x{table:x} without a bound check; took {jt.Targets.Count} entries");
        return jt;
    }
}
