// What the lifter knows about a Windows program (a PE and the DLLs it ships)
// before it writes a line of C++.
//
// A PE has no symbol table and, in 32 bits, no unwind tables: nothing says
// where its functions are. They are found by following the code from what is
// known to be code -- the entry points, the TLS callbacks, direct call
// targets -- and from every pointer into code the image holds. The base
// relocations name each of those: a relocated value in data that points into
// code is a vtable entry, a callback or a handler; a relocated immediate in an
// instruction is a function whose address the code takes. Or it is data: some
// modules (Microsoft's own DLLs among them) keep strings, vtables and tables in
// their code section, so a pointer is believed only once the code at its
// target checks out -- nothing in it a compiler never emits, and no relocated
// address inside an instruction other than as its operand.
//
// Phase 1 decodes everything reachable and finds the switches' jump tables;
// phase 2 makes each function the code reachable from its start, a branch to
// another function's start being a tail call. Calls to functions that never
// return end what is reachable after them; which those are is known for a few
// imports and found for the rest, and the phases run again until it settles.

using Iced.Intel;

namespace X86Recomp;

sealed class PeProgram : LiftUnit
{
    /// <summary>The program first, then the DLLs lifted with it.</summary>
    public readonly List<PeFile> Modules;
    /// <summary>IAT slots of imports from another lifted module: the slot, and the function it is bound to.</summary>
    public readonly Dictionary<ulong, ulong> BoundSlots = new();
    /// <summary>Every IAT slot of an import the runtime answers, with the import.</summary>
    public readonly List<(ulong Slot, Import Import)> Slots = new();
    /// <summary>Imports of a lifted module's data (not code): bound by the runtime when it loads them.</summary>
    public readonly List<(ulong Slot, ulong Target)> DataSlots = new();
    public readonly SortedSet<ulong> Seeds = new();
    public readonly HashSet<ulong> NoReturn = new();
    /// <summary>Relocated slots in code sections that no instruction or jump table accounts for.</summary>
    public readonly List<ulong> UnreachedCodeRelocs = new();
    /// <summary>Relocated slots inside a decoded instruction but not at its operand: data decoded as code.</summary>
    public readonly List<ulong> MisdecodedCodeRelocs = new();
    /// <summary>
    /// Where the imports the runtime answers are, as far as the program can
    /// tell: each has an address here (its Plt), which the runtime writes into
    /// the import slots and answers calls to, so a pointer to an import works
    /// like one to a function.
    /// </summary>
    public ulong ThunkLo, ThunkHi;
    public const int ThunkSize = 16;

    readonly HashSet<ulong> relocs = new();
    readonly SortedSet<ulong> knownSeeds = new();
    /// <summary>Pointers into code sections that may be data: functions once their code checks out.</summary>
    readonly SortedSet<ulong> maybeSeeds = new();
    readonly SortedSet<ulong> knownMaybeSeeds = new();
    readonly HashSet<ulong> rejected = new();
    /// <summary>Addresses in code sections that code reads or writes as data.</summary>
    readonly HashSet<ulong> dataRefs = new();
    readonly Dictionary<PeFile, (System.Collections.BitArray Start, System.Collections.BitArray Byte)> decoded = new();
    readonly HashSet<ulong> operandRelocs = new();
    readonly Dictionary<ulong, Instruction> code = new();
    readonly Dictionary<ulong, JumpTable> tables = new();
    readonly HashSet<string> noReturnImports = new(StringComparer.OrdinalIgnoreCase);
    readonly Dictionary<string, string> names = new();

    /// <summary>Imports that never return to their caller, by "dll!name" (any msvcr* runtime).</summary>
    static readonly string[] NoReturnNames =
    {
        "kernel32.dll!ExitProcess", "kernel32.dll!ExitThread", "kernel32.dll!FreeLibraryAndExitThread",
        "kernel32.dll!FatalExit", "kernel32.dll!FatalAppExitA", "kernel32.dll!FatalAppExitW",
        "msvcr!exit", "msvcr!_exit", "msvcr!abort", "msvcr!_amsg_exit", "msvcr!_CxxThrowException",
        "msvcr!longjmp", "msvcr!terminate", "msvcr!?terminate@@YAXXZ", "msvcr!_invoke_watson",
    };

    public PeProgram(List<PeFile> modules)
    {
        Modules = modules;
        Bits = modules[0].Is64 ? 64 : 32;
        foreach (var m in modules)
        {
            if (m.Is64 != modules[0].Is64) throw new InvalidDataException($"{m.FileName}: a different bitness from {modules[0].FileName}");
            foreach (var r in m.Relocs) relocs.Add(r);
        }
        for (int a = 0; a < modules.Count; a++)
            for (int b = a + 1; b < modules.Count; b++)
                if (modules[a].Base < modules[b].Base + modules[b].SizeOfImage && modules[b].Base < modules[a].Base + modules[a].SizeOfImage)
                    throw new InvalidDataException($"{modules[a].FileName} and {modules[b].FileName} overlap: give them different bases");
        BindImports();
        NoReturnExports();
        NameImports();
        ThunkLo = (Modules.Max(m => m.Base + m.SizeOfImage) + 0xffff) & ~0xffffUL;
        for (int k = 0; k < Imports.Count; k++) Imports[k].Plt = ThunkLo + (ulong)(k * ThunkSize);
        ThunkHi = ThunkLo + (ulong)(Imports.Count * ThunkSize);
        foreach (var m in modules) NameExports(m);
        foreach (var m in modules) decoded[m] = (new((int)m.SizeOfImage), new((int)m.SizeOfImage));
        FindSeeds();
        knownSeeds.UnionWith(Seeds);
        knownMaybeSeeds.UnionWith(maybeSeeds);

        // Discover, build, find what never returns; again while that changes.
        // Each round starts from what is known to be code: what an earlier
        // round decoded past a call that never returns may not be code at all.
        for (int round = 0; round < 4; round++)
        {
            Discover();
            FindExceptionTargets();
            Build();
            if (!FindNoReturn()) break;
            Functions.Clear();
            code.Clear();
            tables.Clear();
            operandRelocs.Clear();
            fallInto.Clear();
            branchesInto.Clear();
            dataRefs.Clear();
            rejected.Clear();
            tableSlots.Clear();
            boundOf.Clear();
            foreach (var (s, b) in decoded.Values) { s.SetAll(false); b.SetAll(false); }
            Seeds.Clear();
            Seeds.UnionWith(knownSeeds);
            maybeSeeds.Clear();
            maybeSeeds.UnionWith(knownMaybeSeeds);
            Problems.RemoveAll(p => p.StartsWith("decode:") || p.StartsWith("table:") || p.StartsWith("data:"));
        }
        CountUnexplainedRelocs();
    }

    public override void Decode(Function f) { } // built whole by the constructor

    PeFile? ModuleAt(ulong va)
    {
        foreach (var m in Modules) if (m.Contains(va)) return m;
        return null;
    }

    bool IsExec(ulong va) => ModuleAt(va)?.IsExec(va) == true;

    // ── imports and exports ────────────────────────────────────────────────

    void BindImports()
    {
        foreach (var n in NoReturnNames) noReturnImports.Add(n);
        var byName = Modules.ToDictionary(m => m.FileName.ToLowerInvariant());
        var unique = new Dictionary<string, Import>();
        foreach (var m in Modules)
        {
            foreach (var imp in m.Imports)
            {
                if (byName.TryGetValue(imp.Dll, out var target))
                {
                    var exp = Resolve(target, imp, byName, 0);
                    if (exp == null)
                    {
                        Problems.Add($"import: {m.FileName} imports {imp.Key}, which {target.FileName} does not export");
                        continue;
                    }
                    if (target.IsExec(exp.Value) && !IsDataSymbol(imp.Name)) BoundSlots[imp.Slot] = exp.Value;
                    else DataSlots.Add((imp.Slot, exp.Value));
                    if (IsNoReturnImport(imp)) NoReturn.Add(exp.Value);
                    continue;
                }
                if (!unique.TryGetValue(imp.Key, out var i))
                {
                    i = new Import { Name = imp.Key, Slot = imp.Slot };
                    unique[imp.Key] = i;
                    Imports.Add(i);
                }
                ImportsBySlot[imp.Slot] = i;
                Slots.Add((imp.Slot, i));
                if (IsNoReturnImport(imp)) NoReturn.Add(imp.Slot);
            }
        }
    }

    /// <summary>The exports of a lifted module that never return, by the same names as its imports.</summary>
    void NoReturnExports()
    {
        foreach (var m in Modules)
            foreach (var e in m.Exports)
                if (e.Addr != 0 && e.Name != null && IsNoReturnImport(new PeImport { Dll = m.FileName.ToLowerInvariant(), Name = e.Name }))
                    NoReturn.Add(e.Addr);
    }

    bool IsNoReturnImport(PeImport imp)
    {
        if (imp.Name == null) return false;
        if (noReturnImports.Contains(imp.Key)) return true;
        return imp.Dll.StartsWith("msvcr") && noReturnImports.Contains($"msvcr!{imp.Name}");
    }

    /// <summary>Where an import from a lifted module lands, through forwarders.</summary>
    static ulong? Resolve(PeFile m, PeImport imp, Dictionary<string, PeFile> byName, int depth)
    {
        var e = imp.Name != null ? m.Exports.FirstOrDefault(x => x.Name == imp.Name) : m.Exports.FirstOrDefault(x => x.Ordinal == imp.Ordinal);
        if (e == null) return null;
        if (e.Forwarder == null) return e.Addr;
        if (depth > 4) return null;
        int dot = e.Forwarder.LastIndexOf('.');
        var dll = e.Forwarder[..dot].ToLowerInvariant() + ".dll";
        if (!byName.TryGetValue(dll, out var next)) return null;
        string name = e.Forwarder[(dot + 1)..];
        var fwd = new PeImport { Dll = dll, Name = name.StartsWith('#') ? null : name, Ordinal = name.StartsWith('#') ? int.Parse(name[1..]) : 0 };
        return Resolve(next, fwd, byName, depth + 1);
    }

    void NameExports(PeFile m)
    {
        foreach (var e in m.Exports)
            if (e.Addr != 0 && e.Name != null && !names.ContainsKey($"{e.Addr:x}"))
                names[$"{e.Addr:x}"] = $"{m.FileName}!{e.Name}";
    }

    // ── what is known to be code ───────────────────────────────────────────

    void FindSeeds()
    {
        foreach (var m in Modules)
        {
            if (m.Entry != 0 && m.IsExec(m.Entry)) { Seeds.Add(m.Entry); names.TryAdd($"{m.Entry:x}", $"{m.FileName}!entry"); }
            foreach (var cb in m.TlsCallbacks) if (IsExec(cb)) { Seeds.Add(cb); names.TryAdd($"{cb:x}", $"{m.FileName}!tls_{cb:x}"); }
            // Exports, and pointers into code held in data (vtables, callbacks,
            // exception handlers): functions, if what they point at is code.
            foreach (var e in m.Exports) if (e.Addr != 0 && m.IsExec(e.Addr) && !IsDataSymbol(e.Name)) maybeSeeds.Add(e.Addr);
            foreach (var r in m.Relocs)
            {
                if (m.IsExec(r)) continue;
                if (m.TryReadPtr(r, out var v) && IsExec(v)) maybeSeeds.Add(v);
            }
        }
    }

    /// <summary>An MSVC-decorated name that is plainly data: a vftable, a vbtable, RTTI, a string literal.</summary>
    static bool IsDataSymbol(string? name) =>
        name != null && (name.StartsWith("??_7") || name.StartsWith("??_8") || name.StartsWith("??_R") || name.StartsWith("??_C"));

    /// <summary>Whether [a] is inside an instruction decoded so far, other than at its start.</summary>
    bool InsideDecoded(ulong a)
    {
        var m = ModuleAt(a);
        if (m == null) return false;
        var (start, bytes) = decoded[m];
        int o = (int)(a - m.Base);
        return bytes[o] && !start[o];
    }

    bool DecodedAt(ulong a)
    {
        var m = ModuleAt(a);
        return m != null && decoded[m].Start[(int)(a - m.Base)];
    }

    /// <summary>
    /// Instructions a compiler does not emit for a user-mode program: port I/O,
    /// segment registers and far transfers, BCD arithmetic, system instructions,
    /// AMD's abandoned XOP and 3DNow!, and a run of zero bytes. Text, tables and
    /// padding decoded as code produce them within a few instructions.
    /// </summary>
    /// <param name="strict">
    /// For a pointer that may be data. Code known to be code (a call's
    /// target) may hold the rarer things too: a deliberate `int N`, a
    /// segment register read into a crash report, `enter`, a guarded probe
    /// for 3DNow!.
    /// </param>
    static bool Implausible(in Instruction i, bool strict)
    {
        switch (i.Mnemonic)
        {
            case Mnemonic.In: case Mnemonic.Out: case Mnemonic.Insb: case Mnemonic.Insw: case Mnemonic.Insd:
            case Mnemonic.Outsb: case Mnemonic.Outsw: case Mnemonic.Outsd:
            case Mnemonic.Aaa: case Mnemonic.Aas: case Mnemonic.Aam: case Mnemonic.Aad: case Mnemonic.Daa: case Mnemonic.Das:
            case Mnemonic.Arpl: case Mnemonic.Bound: case Mnemonic.Les: case Mnemonic.Lds: case Mnemonic.Lss: case Mnemonic.Lfs:
            case Mnemonic.Lgs: case Mnemonic.Into: case Mnemonic.Int1: case Mnemonic.Salc: case Mnemonic.Hlt: case Mnemonic.Cli:
            case Mnemonic.Sti: case Mnemonic.Iret: case Mnemonic.Iretd: case Mnemonic.Iretq: case Mnemonic.Retf:
            case Mnemonic.Sldt: case Mnemonic.Str: case Mnemonic.Lldt: case Mnemonic.Ltr: case Mnemonic.Verr:
            case Mnemonic.Verw: case Mnemonic.Sgdt: case Mnemonic.Sidt: case Mnemonic.Lgdt: case Mnemonic.Lidt: case Mnemonic.Smsw:
            case Mnemonic.Lmsw: case Mnemonic.Lar: case Mnemonic.Lsl: case Mnemonic.Clts: case Mnemonic.Invd: case Mnemonic.Wbinvd:
            case Mnemonic.Rdmsr: case Mnemonic.Wrmsr: case Mnemonic.Pusha: case Mnemonic.Popa:
                return true;
            case Mnemonic.Enter: case Mnemonic.Xlatb:
                return strict;
            case Mnemonic.Int:
                return strict && i.Immediate8 is not (0x29 or 0x2c or 0x2d or 0x2e); // fast fail, assertion, debug services
        }
        if (i.Op0Kind is OpKind.FarBranch16 or OpKind.FarBranch32) return true;
        if (i.Encoding == EncodingKind.XOP || strict && i.Encoding == EncodingKind.D3NOW) return true;
        for (int op = 0; op < i.OpCount; op++)
        {
            var k = i.GetOpKind(op);
            if (k == OpKind.Register && i.GetOpRegister(op).IsSegmentRegister() && (strict || op == 0)) return true;
            if (k == OpKind.Memory && (i.SegmentPrefix is Register.ES or Register.CS or Register.SS or Register.GS ||
                                       i.MemorySize is MemorySize.SegPtr16 or MemorySize.SegPtr32 or MemorySize.SegPtr64))
                return true;
        }
        // 00 00: add [eax], al -- zeroes.
        return i.Code == Code.Add_rm8_r8 && i.Op0Kind == OpKind.Memory && i.MemoryBase == Register.EAX &&
               i.MemoryIndex == Register.None && i.MemoryDisplacement64 == 0 && i.Op1Register == Register.AL;
    }

    /// <summary>Whether a relocated address lies inside [ins] other than as its immediate or displacement: data, not code.</summary>
    bool RelocMisplaced(Iced.Intel.Decoder dec, in Instruction ins)
    {
        var co = dec.GetConstantOffsets(ins);
        ulong w = (ulong)(Bits / 8);
        for (ulong a = ins.IP >= w - 1 ? ins.IP - (w - 1) : 0; a < ins.NextIP; a++)
        {
            if (!relocs.Contains(a)) continue;
            if (a + w <= ins.IP) continue;
            bool imm = co.HasImmediate && a == ins.IP + co.ImmediateOffset;
            bool disp = co.HasDisplacement && a == ins.IP + co.DisplacementOffset;
            if (!imm && !disp) return true;
        }
        return false;
    }

    /// <summary>
    /// Whether the code at [s] can be believed to be a function: decoding it,
    /// its branches too, meets nothing implausible, no relocated address out
    /// of place, nothing code uses as data, and no known code out of step.
    /// </summary>
    bool LooksLikeCode(ulong s)
    {
        var m = ModuleAt(s);
        if (m == null || !m.IsExec(s) || m.InDataDirectory(s) || dataRefs.Contains(s) || InsideDecoded(s)) return false;
        var seen = new HashSet<ulong>();
        var todo = new Stack<ulong>();
        todo.Push(s);
        while (todo.Count > 0 && seen.Count < 4096)
        {
            ulong a = todo.Pop();
            if (!m.Contains(a) || !m.IsExec(a)) return false;
            int off = (int)(a - m.Base);
            var dec = Iced.Intel.Decoder.Create(Bits, new ByteArrayCodeReader(m.Image, off, m.Image.Length - off), a);
            while (true)
            {
                ulong ip = dec.IP;
                if (DecodedAt(ip)) break;           // joins known code
                if (InsideDecoded(ip)) return false; // out of step with known code
                if (!seen.Add(ip)) break;
                if (!m.IsExec(ip) || m.InDataDirectory(ip) || ip != s && dataRefs.Contains(ip)) return false;
                dec.Decode(out var ins);
                if (ins.IsInvalid || Implausible(ins, strict: true) || RelocMisplaced(dec, ins)) return false;
                for (ulong b = ip + 1; b < ins.NextIP; b++) if (DecodedAt(b)) return false;
                if (IsDirect(ins) && !IsExec(ins.NearBranchTarget)) return false;
                bool stop = false;
                switch (ins.FlowControl)
                {
                    case FlowControl.Return: case FlowControl.Interrupt: case FlowControl.Exception:
                    case FlowControl.IndirectBranch: case FlowControl.XbeginXabortXend:
                        stop = true;
                        break;
                    case FlowControl.UnconditionalBranch:
                        if (IsDirect(ins) && ModuleAt(ins.NearBranchTarget) == m) todo.Push(ins.NearBranchTarget);
                        stop = true;
                        break;
                    case FlowControl.ConditionalBranch:
                        if (ModuleAt(ins.NearBranchTarget) == m) todo.Push(ins.NearBranchTarget);
                        break;
                    case FlowControl.Call:
                    case FlowControl.IndirectCall:
                        stop = CallNeverReturns(ins);
                        break;
                }
                if (stop) break;
            }
        }
        return true;
    }

    // ── phase 1: everything reachable ──────────────────────────────────────

    /// <summary>
    /// Decodes everything reachable from the seeds. A switch's table is read
    /// once the code around its jump has been decoded, so the check that
    /// bounds it is found whichever way the jump was reached first; its cases
    /// are then followed in turn.
    /// </summary>
    void Discover()
    {
        var work = new Stack<ulong>(Seeds);
        Drain(work);
        // Then what may be data, in address order, each against all the code
        // known by then; and the pointers held in code sections that no code
        // accounts for (vtables there), once nothing else is left.
        while (true)
        {
            while (maybeSeeds.Count > 0)
            {
                ulong s = maybeSeeds.Min;
                maybeSeeds.Remove(s);
                if (Seeds.Contains(s) || rejected.Contains(s)) continue;
                if (!DecodedAt(s) && !LooksLikeCode(s)) { rejected.Add(s); continue; }
                Seeds.Add(s);
                work.Push(s);
                Drain(work);
            }
            foreach (var m in Modules)
                foreach (var r in m.Relocs)
                    if (m.IsExec(r) && !InsideDecoded(r) && !DecodedAt(r) && !InTable(r) &&
                        m.TryReadPtr(r, out var v) && IsExec(v) && !Seeds.Contains(v) && !rejected.Contains(v))
                        maybeSeeds.Add(v);
            if (maybeSeeds.Count == 0) break;
        }
    }

    readonly HashSet<ulong> tableSlots = new();
    bool InTable(ulong a) => tableSlots.Contains(a);

    void Drain(Stack<ulong> work)
    {
        var jumps = new List<ulong>();
        while (true)
        {
            while (work.Count > 0) DecodeFrom(work.Pop(), work, jumps);
            if (jumps.Count == 0) break;
            // Jumps whose check is found first, so the others through the same table can share it.
            jumps.Sort((a, b) => FindBoundFor(a).CompareTo(FindBoundFor(b)));
            foreach (var ip in jumps)
            {
                var jt = FindJumpTable(code[ip]);
                if (jt == null) continue;
                tables[ip] = jt;
                for (int k = 0; k < jt.Targets.Count; k++) tableSlots.Add(jt.Slot(k, Bits / 8));
                foreach (var t in jt.Targets) work.Push(t);
            }
            jumps.Clear();
        }
    }

    void DecodeFrom(ulong a, Stack<ulong> work, List<ulong> jumps)
    {
        {
            if (code.ContainsKey(a)) return;
            var m = ModuleAt(a);
            if (m == null || !m.IsExec(a)) { Problems.Add($"decode: 0x{a:x} is reached as code but is not in a code section"); return; }
            int off = (int)(a - m.Base);
            var dec = Iced.Intel.Decoder.Create(Bits, new ByteArrayCodeReader(m.Image, off, m.Image.Length - off), a);
            while (true)
            {
                ulong ip = dec.IP;
                if (code.ContainsKey(ip)) break;
                if (!m.IsExec(ip)) { Problems.Add($"decode: code runs off its section at 0x{ip:x}"); break; }
                if (InsideDecoded(ip)) { Problems.Add($"decode: code at 0x{ip:x} is out of step with code decoded before"); break; }
                dec.Decode(out var ins);
                if (ins.IsInvalid) { Problems.Add($"decode: undecodable bytes at 0x{ip:x}"); break; }
                if (Implausible(ins, strict: false) || RelocMisplaced(dec, ins)) { Problems.Add($"data: 0x{ip:x} decodes as {ins.Mnemonic}, not code"); break; }
                code[ip] = ins;
                var (startBits, byteBits) = decoded[m];
                startBits[(int)(ip - m.Base)] = true;
                for (ulong b = ip; b < ins.NextIP && b < m.Base + m.SizeOfImage; b++) byteBits[(int)(b - m.Base)] = true;
                if (ins.FlowControl is FlowControl.Next or FlowControl.ConditionalBranch or FlowControl.Call or FlowControl.IndirectCall)
                    fallInto.TryAdd(ins.NextIP, ins);
                if (ins.FlowControl is FlowControl.ConditionalBranch or FlowControl.UnconditionalBranch && IsDirect(ins))
                {
                    if (!branchesInto.TryGetValue(ins.NearBranchTarget, out var into)) branchesInto[ins.NearBranchTarget] = into = new();
                    into.Add(ins);
                }
                CodePointers(dec, ins, work);
                bool stop = false;
                switch (ins.FlowControl)
                {
                    case FlowControl.Next:
                        break;
                    case FlowControl.Return:
                    case FlowControl.Interrupt:
                    case FlowControl.Exception:
                    case FlowControl.XbeginXabortXend:
                        stop = true;
                        break;
                    case FlowControl.UnconditionalBranch:
                        if (IsDirect(ins)) work.Push(ins.NearBranchTarget);
                        stop = true;
                        break;
                    case FlowControl.ConditionalBranch:
                        work.Push(ins.NearBranchTarget);
                        break;
                    case FlowControl.IndirectBranch:
                        if (SlotOf(ins) is ulong jslot && BoundSlots.TryGetValue(jslot, out var jbound)) { if (Seeds.Add(jbound)) work.Push(jbound); }
                        else jumps.Add(ip);
                        stop = true;
                        break;
                    case FlowControl.Call:
                        if (IsDirect(ins) && Seeds.Add(ins.NearBranchTarget)) work.Push(ins.NearBranchTarget);
                        stop = CallNeverReturns(ins);
                        break;
                    case FlowControl.IndirectCall:
                        // Through another lifted module's import slot: a call to that function.
                        if (SlotOf(ins) is ulong slot && BoundSlots.TryGetValue(slot, out var bound) && Seeds.Add(bound)) work.Push(bound);
                        stop = CallNeverReturns(ins);
                        break;
                }
                if (stop) break;
            }
        }
    }

    static bool IsDirect(in Instruction ins) => ins.Op0Kind is OpKind.NearBranch16 or OpKind.NearBranch32 or OpKind.NearBranch64;

    /// <summary>A call that never comes back: to a function that never returns, directly or through an import slot.</summary>
    bool CallNeverReturns(in Instruction ins)
    {
        if (ins.FlowControl == FlowControl.Call) return IsDirect(ins) && NoReturn.Contains(ins.NearBranchTarget);
        if (ins.FlowControl == FlowControl.IndirectCall && SlotOf(ins) is ulong slot)
            return NoReturn.Contains(slot) || BoundSlots.TryGetValue(slot, out var t) && NoReturn.Contains(t);
        return false;
    }

    /// <summary>The memory slot a `call/jmp [slot]` goes through, when it is a fixed address.</summary>
    public static ulong? SlotOf(in Instruction ins) =>
        ins.Op0Kind == OpKind.Memory && ins.MemoryBase == Register.None && ins.MemoryIndex == Register.None
            ? ins.MemoryDisplacement64 : null;

    /// <summary>A relocated immediate pointing into code is a function whose address the code takes.</summary>
    void CodePointers(Iced.Intel.Decoder dec, in Instruction ins, Stack<ulong> work)
    {
        var co = dec.GetConstantOffsets(ins);
        if (co.HasImmediate && relocs.Contains(ins.IP + co.ImmediateOffset)) operandRelocs.Add(ins.IP + co.ImmediateOffset);
        if (co.HasDisplacement && relocs.Contains(ins.IP + co.DisplacementOffset)) operandRelocs.Add(ins.IP + co.DisplacementOffset);
        if (co.HasImmediate && co.ImmediateSize == Bits / 8 && relocs.Contains(ins.IP + co.ImmediateOffset))
        {
            ulong v = ins.Immediate32;
            if (Bits == 64) v = ins.GetImmediate(ins.OpCount - 1);
            if (IsExec(v) && !Seeds.Contains(v)) maybeSeeds.Add(v);
        }
        // `lea r, [func]` takes an address too; other memory operands read data (or a jump table).
        if (co.HasDisplacement && co.DisplacementSize == 4 && relocs.Contains(ins.IP + co.DisplacementOffset) &&
            IsExec(ins.MemoryDisplacement64))
        {
            if (ins.Mnemonic == Mnemonic.Lea) { if (!Seeds.Contains(ins.MemoryDisplacement64)) maybeSeeds.Add(ins.MemoryDisplacement64); }
            else if (ins.MemoryBase == Register.None) dataRefs.Add(ins.MemoryDisplacement64);
        }
    }

    /// <summary>
    /// MSVC's switch: `cmp idx, N; ja default; jmp [idx*4 + table]`, or with a
    /// byte table between (`movzx idx, byte [idx + bytes]`) mapping the value
    /// to a case. The table's entries are relocated pointers into the code.
    /// </summary>
    JumpTable? FindJumpTable(in Instruction jmp)
    {
        int w = Bits / 8;
        if (jmp.Op0Kind != OpKind.Memory || jmp.MemoryBase != Register.None || jmp.MemoryIndex == Register.None ||
            jmp.MemoryIndexScale != w)
            return null;
        ulong table = jmp.MemoryDisplacement64;
        var m = ModuleAt(table);
        if (m == null) return null;
        var (bound, byteTable) = FindBound(jmp, out bool negative);
        int entries;
        if (byteTable is ulong bt && bound >= 0)
        {
            int max = -1;
            for (int k = 0; k < bound; k++)
            {
                var bm = ModuleAt(bt + (ulong)k);
                if (bm == null) break;
                max = Math.Max(max, bm.Image[(int)(bt + (ulong)k - bm.Base)]);
            }
            entries = max + 1;
        }
        else entries = bound;
        if (entries > 0) boundOf[table] = entries;
        else if (boundOf.TryGetValue(table, out var known)) entries = known;
        if (negative && entries <= 0) { Problems.Add($"table: 0x{table:x} at 0x{jmp.IP:x} counts down without a bound"); return null; }
        var jt = new JumpTable { JumpIp = jmp.IP, Table = table, Index = jmp.MemoryIndex.GetFullRegister() };
        bool Entry(long index, out ulong t)
        {
            t = 0;
            ulong slot = (ulong)((long)table + index * w);
            return relocs.Contains(slot) && m.TryReadPtr(slot, out t) && IsExec(t);
        }
        var cases = new List<(long Index, ulong Target)>();
        int step = negative ? -1 : 1;
        if (entries > 0)
        {
            // Bounded: every index the check lets through; one that is no entry is
            // a hole (hand-written code skips indexes its arithmetic never makes).
            for (int k = 0; k < entries; k++)
                if (Entry(step * k, out var t)) cases.Add((step * k, t));
        }
        else
        {
            for (int k = 0; k < 4096 && Entry(k, out var t); k++) cases.Add((k, t));
            // Nothing at the address and above: indexes below zero reach the table
            // (`sub idx, N; jb` then `jmp [idx*4 + table+4N]`).
            if (cases.Count == 0)
                for (int k = 1; k <= 64 && Entry(-k, out var t); k++) cases.Add((-k, t));
            if (cases.Count > 0) Problems.Add($"table: 0x{table:x} at 0x{jmp.IP:x} without a bound check; took {cases.Count} entries");
        }
        if (cases.Count == 0) return null;
        bool plain = true;
        for (int k = 0; k < cases.Count; k++) plain = plain && cases[k].Index == k;
        foreach (var (index, target) in cases)
        {
            jt.Targets.Add(target);
            if (!plain) jt.Indexes.Add(index);
        }
        return jt;
    }

    int FindBoundFor(ulong ip)
    {
        var j = code[ip];
        if (j.Op0Kind != OpKind.Memory || j.MemoryIndex == Register.None) return 1;
        return FindBound(j, out _).Bound > 0 ? 0 : 1;
    }

    /// <summary>A table's number of cases, from a jump through it whose check was found: other jumps through it share it.</summary>
    readonly Dictionary<ulong, int> boundOf = new();
    readonly Dictionary<ulong, Instruction> fallInto = new();
    readonly Dictionary<ulong, List<Instruction>> branchesInto = new();
    static readonly InstructionInfoFactory infoFactory = new();

    /// <summary>
    /// How many cases the switch ending in [jmp] has, from the check that
    /// guards it -- `cmp idx, N` (or a register holding N) and then `ja` to
    /// the default, or `jbe` to the jump -- and its byte table, if the index
    /// goes through one. -1 when no check is found.
    /// </summary>
    (int Bound, ulong? ByteTable) FindBound(in Instruction jmp, out bool negative)
    {
        negative = false;
        var idx = jmp.MemoryIndex.GetFullRegister();
        Instruction? load = null;
        ulong? byteTable = null;
        if (branchesInto.TryGetValue(jmp.IP, out var direct))
            foreach (var b in direct)
                if (b.Mnemonic is Mnemonic.Jbe or Mnemonic.Jb && Compared(b, idx, load) is ulong n)
                    return (Cases(n, b.Mnemonic == Mnemonic.Jbe), null);
        ulong at = jmp.IP;
        for (int step = 0; step < 32 && Prev(at, out var p, out bool taken); step++)
        {
            at = p.IP;
            if (!taken && p.Mnemonic is Mnemonic.Ja or Mnemonic.Jae && Compared(p, idx, load) is ulong a)
                return (Cases(a, p.Mnemonic == Mnemonic.Ja), byteTable);
            if (taken && p.Mnemonic is Mnemonic.Jbe or Mnemonic.Jb && Compared(p, idx, load) is ulong b2)
                return (Cases(b2, p.Mnemonic == Mnemonic.Jbe), byteTable);
            if (load != null || !Writes(p, idx)) continue;
            // and idx, mask: at most mask + 1 cases (a mask in a register, or idx a constant, bounds it too).
            if (p.Mnemonic == Mnemonic.And && p.Op0Kind == OpKind.Register && byteTable == null)
            {
                ulong? mask = p.Op1Kind is not (OpKind.Register or OpKind.Memory) ? p.GetImmediate(1)
                    : p.Op1Kind == OpKind.Register ? Min(ConstantBefore(p.IP, p.Op1Register.GetFullRegister()), ConstantBefore(p.IP, idx))
                    : ConstantBefore(p.IP, idx);
                if (mask is ulong mk) return (Cases(mk & 0xffff, true), null);
                break;
            }
            // neg idx: the cases count down from the table's address; the check is on the value before.
            if (p.Mnemonic == Mnemonic.Neg && p.Op0Kind == OpKind.Register && !negative && byteTable == null)
            {
                negative = true;
                continue;
            }
            // mov idx, [slot]: unoptimised code checks the slot the index is loaded from.
            if (p.Mnemonic == Mnemonic.Mov && p.Op1Kind == OpKind.Memory && p.MemorySegment != Register.FS)
            {
                load = p;
                continue;
            }
            // movzx idx, byte [r + bytes]: the byte table maps r to a case, and the check is on r.
            if (byteTable == null && p.Mnemonic == Mnemonic.Movzx && p.Op1Kind == OpKind.Memory && p.MemorySize == MemorySize.UInt8 &&
                (p.MemoryBase == Register.None) != (p.MemoryIndex == Register.None) && p.MemoryIndexScale == 1)
            {
                byteTable = p.MemoryDisplacement64;
                idx = (p.MemoryBase != Register.None ? p.MemoryBase : p.MemoryIndex).GetFullRegister();
                continue;
            }
            break;
        }
        return (-1, byteTable);
    }

    static ulong? Min(ulong? a, ulong? b) => a is ulong x ? (b is ulong y ? Math.Min(x, y) : x) : b;

    static int Cases(ulong limit, bool inclusive) => (int)Math.Min(limit + (inclusive ? 1UL : 0UL), 65536);

    /// <summary>
    /// The instruction before [at] on a path to it: the one that falls into
    /// it, else one that branches to it ([taken]).
    /// </summary>
    bool Prev(ulong at, out Instruction p, out bool taken)
    {
        taken = false;
        if (fallInto.TryGetValue(at, out p)) return true;
        taken = true;
        if (!branchesInto.TryGetValue(at, out var into) || into.Count == 0) return false;
        p = into[0];
        return true;
    }

    /// <summary>
    /// What [jcc] compares [reg] (or the slot [load] read it from) with: the
    /// `cmp reg, N` that sets its flags, or `cmp reg, r` with `mov r, N` before.
    /// </summary>
    ulong? Compared(in Instruction jcc, Register reg, Instruction? load)
    {
        ulong at = jcc.IP;
        for (int step = 0; step < 16 && Prev(at, out var p, out _); step++, at = p.IP)
        {
            if (p.RflagsModified == RflagsBits.None)
            {
                if (load == null && Writes(p, reg)) return null;
                continue;
            }
            if (p.Mnemonic != Mnemonic.Cmp) return null;
            int size;
            if (load is Instruction l)
            {
                if (p.Op0Kind != OpKind.Memory || p.MemoryBase != l.MemoryBase || p.MemoryIndex != l.MemoryIndex ||
                    p.MemoryIndexScale != l.MemoryIndexScale || p.MemoryDisplacement64 != l.MemoryDisplacement64 ||
                    p.MemorySegment != l.MemorySegment)
                    return null;
                size = p.MemorySize.GetSize();
            }
            else
            {
                if (p.Op0Kind != OpKind.Register || p.Op0Register.GetFullRegister() != reg) return null;
                size = p.Op0Register.GetSize();
            }
            ulong mask = size >= 8 ? ulong.MaxValue : (1UL << (size * 8)) - 1;
            if (p.Op1Kind != OpKind.Register && p.Op1Kind != OpKind.Memory) return p.GetImmediate(1) & mask;
            if (p.Op1Kind != OpKind.Register) return null;
            return ConstantBefore(p.IP, p.Op1Register.GetFullRegister()) & mask;
        }
        return null;
    }

    /// <summary>The constant [r] holds before [ip]: `mov r, N`, or `push N` ... `pop r`.</summary>
    ulong? ConstantBefore(ulong ip, Register r)
    {
        for (int k = 0; k < 32 && Prev(ip, out var q, out _); k++, ip = q.IP)
        {
            if (!Writes(q, r)) continue;
            if (q.Mnemonic == Mnemonic.Mov && q.Op0Kind == OpKind.Register && q.Op1Kind is not (OpKind.Register or OpKind.Memory))
                return q.GetImmediate(1);
            if (q.Mnemonic == Mnemonic.Pop && q.Op0Kind == OpKind.Register)
            {
                // The last push before the pop, if nothing else touched the stack between.
                ulong at = q.IP;
                for (int s = 0; s < 8 && Prev(at, out var u, out _); s++, at = u.IP)
                {
                    if (u.Mnemonic == Mnemonic.Push) return IsImmediate(u.Op0Kind) ? u.GetImmediate(0) & 0xffffffff : null;
                    if (u.Mnemonic is Mnemonic.Pop or Mnemonic.Call || Writes(u, Register.ESP) || Writes(u, Register.RSP)) return null;
                }
            }
            return null;
        }
        return null;
    }

    static bool IsImmediate(OpKind k) => k is OpKind.Immediate8 or OpKind.Immediate16 or OpKind.Immediate32 or OpKind.Immediate64 or
        OpKind.Immediate8to16 or OpKind.Immediate8to32 or OpKind.Immediate8to64 or OpKind.Immediate32to64;

    static bool Writes(in Instruction ins, Register full)
    {
        foreach (var u in infoFactory.GetInfo(ins).GetUsedRegisters())
            if (u.Register.GetFullRegister() == full && u.Access is OpAccess.Write or OpAccess.ReadWrite or OpAccess.CondWrite or OpAccess.ReadCondWrite)
                return true;
        return false;
    }

    // ── exceptions: where a handler goes on ────────────────────────────────

    /// <summary>
    /// Addresses inside functions that exception handling jumps to rather than
    /// calls: a C++ catch's continuation (the address its catch block's
    /// funclet returns, which the C runtime jumps to once it has run it) and an
    /// __except block (which _except_handler3/4 jump to). Each is a resume
    /// point of the function it is in, never a function of its own.
    /// </summary>
    readonly HashSet<ulong> ehTargets = new();
    /// <summary>
    /// Where exception handling resumes a function, by the instruction that
    /// registers its frame: the C++ handler it pushes (or loads, for
    /// __EH_prolog3), whose FuncInfo's catch blocks return the continuations,
    /// or the scope table it pushes (__except blocks). A function is followed
    /// from these too: code after a catch, like an __except block, may be
    /// reached by nothing else.
    /// </summary>
    readonly Dictionary<ulong, List<ulong>> frameTargets = new();
    public int FuncInfos, CatchFunclets, Continuations, ScopeTables, ExceptBlocks;

    void FindExceptionTargets()
    {
        ehTargets.Clear();
        frameTargets.Clear();
        var catches = new Dictionary<ulong, List<ulong>>();   // a FuncInfo's catch blocks
        foreach (var m in Modules) FindFuncInfos(m, catches);
        FuncInfos = catches.Count;
        CatchFunclets = catches.Values.SelectMany(l => l).Distinct().Count();
        var continuations = catches.ToDictionary(kv => kv.Key, kv => kv.Value.SelectMany(FuncletContinuations).Distinct().ToList());
        foreach (var l in continuations.Values) ehTargets.UnionWith(l);
        Continuations = ehTargets.Count;
        ScopeTables = ExceptBlocks = 0;
        foreach (var (ip, ins) in code)
        {
            if (!RelocatedIn(ins)) continue;
            if (ins.Mnemonic == Mnemonic.Push && ins.Op0Kind == OpKind.Immediate32 && ScopeTableAt(ip, ins) is List<ulong> blocks)
            {
                ScopeTables++;
                ExceptBlocks += blocks.Count;
                AddFrameTargets(ip, blocks);
            }
            ulong? handler = ins.Mnemonic == Mnemonic.Push && ins.Op0Kind == OpKind.Immediate32 ? ins.Immediate32 :
                             ins.Mnemonic == Mnemonic.Mov && ins.Op0Register == Register.EAX && ins.Op1Kind == OpKind.Immediate32 ? ins.Immediate32 : null;
            if (handler is ulong h && FuncInfoOfHandler(h, continuations) is ulong fi && continuations[fi].Count > 0)
                AddFrameTargets(ip, continuations[fi]);
        }
        // Code only an exception reaches may not have been decoded yet.
        var work = new Stack<ulong>(ehTargets.Where(t => !code.ContainsKey(t)));
        Drain(work);
        Seeds.ExceptWith(ehTargets);
    }

    void AddFrameTargets(ulong ip, List<ulong> targets)
    {
        if (!frameTargets.TryGetValue(ip, out var l)) frameTargets[ip] = l = new();
        l.AddRange(targets);
        ehTargets.UnionWith(targets);
    }

    /// <summary>
    /// The FuncInfo a C++ frame handler passes on: MSVC's handler for a
    /// function is `[a /GS check;] mov eax, offset FuncInfo; jmp __CxxFrameHandler3`.
    /// </summary>
    ulong? FuncInfoOfHandler(ulong h, Dictionary<ulong, List<ulong>> infos)
    {
        ulong ip = h;
        for (int k = 0; k < 12 && code.TryGetValue(ip, out var ins); k++)
        {
            if (ins.Mnemonic == Mnemonic.Mov && ins.Op0Kind == OpKind.Register && ins.Op0Register == Register.EAX &&
                ins.Op1Kind == OpKind.Immediate32 && infos.ContainsKey(ins.Immediate32))
                return ins.Immediate32;
            if (ins.FlowControl is not (FlowControl.Next or FlowControl.Call)) return null;
            ip = ins.NextIP;
        }
        return null;
    }

    uint? U32(ulong va)
    {
        var m = ModuleAt(va);
        if (m == null || va + 4 > m.Base + (ulong)m.Image.Length) return null;
        return BitConverter.ToUInt32(m.Image, (int)(va - m.Base));
    }

    /// <summary>A relocated pointer at [va] into the module holding it.</summary>
    bool PtrIn(PeFile m, ulong va) => relocs.Contains(va) && U32(va) is uint v && m.Contains(v);

    /// <summary>
    /// MSVC's FuncInfo for a function with C++ try blocks (x86: magic
    /// 0x19930520..22, no IP-to-state map): its try blocks' catch handlers.
    /// </summary>
    void FindFuncInfos(PeFile m, Dictionary<ulong, List<ulong>> catches)
    {
        for (ulong va = m.Base; va + 36 <= m.Base + (ulong)m.Image.Length; va += 4)
        {
            if (U32(va) is not uint magic || magic < 0x19930520 || magic > 0x19930522) continue;
            uint maxState = U32(va + 4)!.Value, nTry = U32(va + 12)!.Value;
            if (U32(va + 20) != 0 || U32(va + 24) != 0 || maxState == 0 || maxState > 100000 || nTry == 0 || nTry > 10000) continue;
            if (!PtrIn(m, va + 8) || !PtrIn(m, va + 16)) continue;
            ulong map = U32(va + 16)!.Value;
            var found = new List<ulong>();
            bool ok = true;
            for (uint k = 0; k < nTry && ok; k++)
            {
                ulong e = map + 20 * k;   // tryLow, tryHigh, catchHigh, nCatches, pHandlerArray
                if (U32(e) is not uint low || U32(e + 4) is not uint high || U32(e + 8) is not uint catchHigh ||
                    U32(e + 12) is not uint nCatches || low > high || high >= catchHigh || catchHigh > maxState ||
                    nCatches == 0 || nCatches > 256 || !PtrIn(m, e + 16)) { ok = false; break; }
                ulong handlers = U32(e + 16)!.Value;
                for (uint j = 0; j < nCatches; j++)
                {
                    ulong h = handlers + 16 * j;   // adjectives, pType, dispCatchObj, addressOfHandler
                    if (U32(h + 4) is not uint type || type != 0 && !PtrIn(m, h + 4) || !PtrIn(m, h + 12) ||
                        U32(h + 12) is not uint funclet || !m.IsExec(funclet)) { ok = false; break; }
                    found.Add(funclet);
                }
            }
            if (!ok) continue;
            catches[va] = found;
        }
    }

    /// <summary>The addresses a catch block's funclet returns in eax: where its function goes on after it.</summary>
    List<ulong> FuncletContinuations(ulong start)
    {
        var found = new List<ulong>();
        if (!code.ContainsKey(start)) { Problems.Add($"exceptions: the catch block at 0x{start:x} was not decoded"); return found; }
        var seen = new HashSet<ulong>();
        var todo = new Stack<ulong>();
        todo.Push(start);
        while (todo.Count > 0 && seen.Count < 4096)
        {
            ulong ip = todo.Pop();
            while (code.TryGetValue(ip, out var ins) && seen.Add(ip))
            {
                if (ins.Mnemonic == Mnemonic.Mov && ins.Op0Kind == OpKind.Register && ins.Op0Register == Register.EAX &&
                    ins.Op1Kind == OpKind.Immediate32 && IsExec(ins.Immediate32) && RelocatedIn(ins))
                    found.Add(ins.Immediate32);
                bool next = true;
                switch (ins.FlowControl)
                {
                    case FlowControl.Return: case FlowControl.Interrupt: case FlowControl.Exception:
                    case FlowControl.IndirectBranch: case FlowControl.XbeginXabortXend:
                        next = false;
                        break;
                    case FlowControl.UnconditionalBranch:
                        if (IsDirect(ins)) todo.Push(ins.NearBranchTarget);
                        next = false;
                        break;
                    case FlowControl.ConditionalBranch:
                        todo.Push(ins.NearBranchTarget);
                        break;
                    case FlowControl.Call: case FlowControl.IndirectCall:
                        if (CallNeverReturns(ins)) next = false;
                        break;
                }
                if (!next) break;
                ip = ins.NextIP;
            }
        }
        return found;
    }

    bool RelocatedIn(in Instruction ins)
    {
        for (ulong a = ins.IP; a + 4 <= ins.NextIP; a++) if (relocs.Contains(a)) return true;
        return false;
    }

    /// <summary>
    /// An SEH frame's registration, `push -2 (or -1); push scopetable; push
    /// handler`, or `push scopetable; call __SEH_prolog4`: its __except blocks,
    /// from the scope table's records (EnclosingLevel, FilterFunc,
    /// HandlerFunc; _except_handler4's table starts with a 16-byte header).
    /// A record with a filter is an __except, jumped to; without, a __finally,
    /// called like a function.
    /// </summary>
    List<ulong>? ScopeTableAt(ulong ip, in Instruction ins)
    {
        ulong table = ins.Immediate32;
        int form = 0;
        if (code.TryGetValue(ip - 2, out var prev) && prev.Mnemonic == Mnemonic.Push && prev.NextIP == ip &&
            prev.Op0Kind == OpKind.Immediate8to32)
            form = prev.Immediate8to32 == -2 ? 4 : prev.Immediate8to32 == -1 ? 3 : 0;
        if (form == 0 && code.TryGetValue(ins.NextIP, out var next) && next.Mnemonic == Mnemonic.Call && IsDirect(next) &&
            IsSehProlog(next.NearBranchTarget))
            form = 4;
        if (form == 0) return null;
        ulong rec = form == 4 ? table + 16 : table;
        uint none = form == 4 ? 0xFFFFFFFE : 0xFFFFFFFF;
        var blocks = new List<ulong>();
        for (uint k = 0; k < 256; k++, rec += 12)
        {
            if (U32(rec) is not uint level || U32(rec + 4) is not uint filter || U32(rec + 8) is not uint handler) break;
            if (level != none && level >= k || !relocs.Contains(rec + 8) || !IsExec(handler) ||
                filter != 0 && (!relocs.Contains(rec + 4) || !IsExec(filter)))
                break;
            if (filter != 0) blocks.Add(handler);
        }
        return blocks.Count > 0 ? blocks : null;
    }

    /// <summary>__SEH_prolog4: `push _except_handler4; push dword ptr fs:[0]; ...`.</summary>
    bool IsSehProlog(ulong fn) =>
        code.TryGetValue(fn, out var a) && a.Mnemonic == Mnemonic.Push && a.Op0Kind == OpKind.Immediate32 && RelocatedIn(a) &&
        code.TryGetValue(a.NextIP, out var b) && b.Mnemonic == Mnemonic.Push && b.Op0Kind == OpKind.Memory &&
        b.MemorySegment == Register.FS && b.MemoryBase == Register.None && b.MemoryDisplacement64 == 0;

    // ── phase 2: functions ─────────────────────────────────────────────────

    void Build()
    {
        foreach (var s in Seeds)
        {
            if (!code.ContainsKey(s)) continue;
            var f = BuildFunction(s);
            foreach (var ip in f.Body!)
                if (ehTargets.Contains(ip)) { f.Resumes.Add(ip); f.Labels.Add(ip); }
            Functions[s] = f;
        }
    }

    Function BuildFunction(ulong start)
    {
        var f = new Function
        {
            Start = start, Body = new HashSet<ulong>(),
            Name = names.TryGetValue($"{start:x}", out var n) ? n : $"sub_{start:x}",
        };
        f.Labels.Add(start);
        var stack = new Stack<ulong>();
        stack.Push(start);
        bool Other(ulong t) => t != start && Seeds.Contains(t);
        // Code only exception handling reaches (an __except block, what
        // follows a catch) is followed from the frame that registers it.
        var registrations = new HashSet<ulong>();
        while (true)
        {
            Follow();
            foreach (var ip in f.Body.Where(frameTargets.ContainsKey).ToList())
                if (registrations.Add(ip))
                    foreach (var b in frameTargets[ip]) { f.Labels.Add(b); stack.Push(b); }
            if (stack.Count == 0) break;
        }
        foreach (var a in f.Body.OrderBy(a => a)) f.Insns.Add(code[a]);
        f.End = f.Insns.Max(i => i.NextIP);
        return f;

        void Follow()
        {
        while (stack.Count > 0)
        {
            ulong ip = stack.Pop();
            while (code.TryGetValue(ip, out var ins) && f.Body.Add(ip))
            {
                bool next = true;
                switch (ins.FlowControl)
                {
                    case FlowControl.Return:
                    case FlowControl.Interrupt:
                    case FlowControl.Exception:
                    case FlowControl.XbeginXabortXend:
                        next = false;
                        break;
                    case FlowControl.UnconditionalBranch:
                        if (IsDirect(ins) && !Other(ins.NearBranchTarget)) { f.Labels.Add(ins.NearBranchTarget); stack.Push(ins.NearBranchTarget); }
                        next = false;
                        break;
                    case FlowControl.ConditionalBranch:
                        if (!Other(ins.NearBranchTarget)) { f.Labels.Add(ins.NearBranchTarget); stack.Push(ins.NearBranchTarget); }
                        break;
                    case FlowControl.IndirectBranch:
                        if (tables.TryGetValue(ip, out var jt))
                        {
                            f.Tables[ip] = jt;
                            foreach (var t in jt.Targets) { f.Labels.Add(t); stack.Push(t); }
                        }
                        next = false;
                        break;
                    case FlowControl.Call:
                    case FlowControl.IndirectCall:
                        if (CallNeverReturns(ins)) next = false;
                        break;
                }
                if (!next) break;
                ip = ins.NextIP;
                if (Other(ip)) break; // falls into the next function: a tail call
            }
        }
        }
    }

    /// <summary>
    /// A function never returns when nothing in it returns and everything it
    /// tail-calls never returns either. Returns whether anything new was found.
    /// </summary>
    bool FindNoReturn()
    {
        bool any = false, changed = true;
        while (changed)
        {
            changed = false;
            foreach (var f in Functions.Values)
            {
                if (NoReturn.Contains(f.Start)) continue;
                if (MayReturn(f)) continue;
                NoReturn.Add(f.Start);
                changed = any = true;
            }
        }
        return any;
    }

    bool MayReturn(Function f)
    {
        foreach (var ins in f.Insns)
        {
            switch (ins.FlowControl)
            {
                case FlowControl.Return:
                    return true;
                case FlowControl.UnconditionalBranch:
                case FlowControl.ConditionalBranch:
                    if (IsDirect(ins) && !f.Contains(ins.NearBranchTarget) && !NoReturn.Contains(ins.NearBranchTarget)) return true;
                    break;
                case FlowControl.IndirectBranch:
                    if (f.Tables.ContainsKey(ins.IP)) break;
                    if (SlotOf(ins) is ulong js && (NoReturn.Contains(js) || BoundSlots.TryGetValue(js, out var jt) && NoReturn.Contains(jt))) break;
                    return true;
            }
            // Falling into the next function is a tail call to it.
            if (ins.FlowControl is FlowControl.Next or FlowControl.ConditionalBranch or FlowControl.IndirectCall or FlowControl.Call &&
                !f.Body!.Contains(ins.NextIP) && Seeds.Contains(ins.NextIP) && !NoReturn.Contains(ins.NextIP) && !CallNeverReturns(ins))
                return true;
        }
        return false;
    }

    void CountUnexplainedRelocs()
    {
        var covered = new HashSet<ulong>();
        foreach (var jt in tables.Values)
            for (int k = 0; k < jt.Targets.Count; k++) covered.Add(jt.Slot(k, Bits / 8));
        var starts = code.Keys.ToArray();
        Array.Sort(starts);
        bool InInstruction(ulong a)
        {
            int k = Array.BinarySearch(starts, a);
            if (k >= 0) return true;
            k = ~k - 1;
            return k >= 0 && a < code[starts[k]].NextIP;
        }
        foreach (var m in Modules)
            foreach (var r in m.Relocs)
            {
                if (!m.IsExec(r) || covered.Contains(r) || operandRelocs.Contains(r)) continue;
                if (InInstruction(r)) MisdecodedCodeRelocs.Add(r);
                else UnreachedCodeRelocs.Add(r);
            }
    }
}
