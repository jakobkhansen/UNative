// x86-64 -> C++, one guest function at a time.
//
// The generated code works on a Ctx (the guest's registers) and on guest
// memory, which is the host's own address space: the program's image is
// mapped at the addresses it was linked for, so every pointer the program
// holds is a host pointer and the runtime can hand them to the host's libc
// and GL unchanged.
//
// Conventions shared with the runtime (core/x86-recomp/include/recomp.h):
//   * void f_<va>(Ctx*) per guest function; it pops its own return address,
//     as `ret` does. Every call pushes the real return address first, so the
//     guest stack looks exactly as the program expects.
//   * imports are plt_<name>(Ctx*), which call the runtime's hle_<name> and
//     then pop the return address, so a call through a pointer to a PLT stub
//     behaves the same as a direct one.
//   * flags are function locals (cf, zf, sf, of, pf), written eagerly by every
//     instruction that sets them; clang deletes the ones nothing reads.
//   * an instruction the lifter has no semantics for becomes UNIMPL(va), which
//     stops the program and names the address, rather than silently doing
//     nothing.

using System.Text;
using Iced.Intel;

namespace X86Recomp;

sealed class Emitter
{
    readonly LiftUnit prog;
    readonly IntelFormatter fmt = new();
    readonly StringOutput fmtOut = new();
    public readonly SortedDictionary<string, int> Unimplemented = new();
    public readonly Dictionary<string, int> Used = new();
    public bool Trace;
    /// <summary>
    /// Keep x86's memory order (TSO) where other threads can see it: the
    /// program's integer loads and stores become load-acquire and
    /// store-release (LDO/STO in recomp.h), except those of the thread's own
    /// stack and TEB. Vector, x87 and string-instruction accesses stay plain.
    /// </summary>
    public bool Tso;

    StringBuilder sb = new();
    Function f = null!;
    /// <summary>The function sets the direction flag or saves EFLAGS: it keeps df and efl as locals.</summary>
    bool dfLocal;

    /// <summary>The word: a stack slot, a return address, a pointer (4 bytes in a 32-bit program).</summary>
    int W => prog.Bits / 8;

    public Emitter(LiftUnit prog)
    {
        this.prog = prog;
        fmt.Options.HexPrefix = "0x";
        fmt.Options.HexSuffix = "";
        fmt.Options.UppercaseHex = false;
        fmt.Options.FirstOperandCharIndex = 0;
    }

    public static string Hex(ulong v) => $"0x{v:x}ull";
    public static string Sym(string name)
    {
        var s = new StringBuilder();
        foreach (char ch in name) s.Append(char.IsLetterOrDigit(ch) || ch == '_' ? ch : '_');
        return s.ToString();
    }
    /// <summary>A C string literal's contents ('?' escaped: "??" can start a trigraph).</summary>
    public static string CStr(string s) => s.Replace("\\", "\\\\").Replace("\"", "\\\"").Replace("?", "\\?");

    public void EmitFunction(Function func, StringBuilder into)
    {
        f = func;
        sb = into;
        sb.Append("// ").Append(f.Name);
        if (f.Aliases.Count > 0) sb.Append(" (").Append(string.Join(", ", f.Aliases)).Append(')');
        sb.Append('\n');
        // A replaced function keeps its lifted body as f_<va>_orig; every caller
        // (direct, tail or through a pointer) reaches f_<va>, which hands over to
        // the replacement. The replacement may call the original by name.
        if (f.Replacement != null)
            sb.Append($"void f_{f.Start:x}(Ctx* __restrict c) {{ g_recomp_rp[RP_SLOT_{f.Start:x}](c); }}\n");
        sb.Append($"void f_{f.Start:x}{(f.Replacement != null ? "_orig" : "")}(Ctx* __restrict c) {{\n");
        sb.Append("  uint8_t cf = 0, zf = 0, sf = 0, of = 0, pf = 0; (void)cf; (void)zf; (void)sf; (void)of; (void)pf;\n");
        // The direction flag is clear on every call and return (both ABIs), so
        // only a function that sets it, or saves and restores EFLAGS, tracks it.
        dfLocal = f.Insns.Any(x => x.Mnemonic is Mnemonic.Std or Mnemonic.Pushfd or Mnemonic.Popfd or Mnemonic.Pushfq or Mnemonic.Popfq);
        if (dfLocal) sb.Append("  uint8_t df = 0; uint32_t efl = 0x202; (void)df; (void)efl;\n");
        sb.Append($"  ENTER({Hex(f.Start)});\n");
        if (f.Traced) sb.Append($"  rt_trace_in(c, \"{CStr(f.Name)}\");\n");
        // A function a longjmp can return into runs inside a try block; the
        // longjmp's GuestUnwind names where to resume and the stack pointer
        // of the frame it belongs to, which identifies this activation.
        bool resumable = f.SetjmpResumes.Count > 0;
        if (resumable)
        {
            sb.Append("  const uint64_t entry_rsp = c->rsp; uint64_t resume_at = 0;\n");
            sb.Append("  for (;;) { try {\n");
            sb.Append("  if (resume_at) switch (resume_at) { ");
            foreach (var r in f.SetjmpResumes) sb.Append($"case {Hex(r)}: goto L_{r:x}; ");
            sb.Append("default: rt_fatal_resume(c, resume_at); }\n");
        }
        // In a followed function, code that goes on to an instruction that is
        // not the next one written (a jump into the middle of another
        // instruction makes two overlap) goes there by label.
        if (f.Body != null)
            for (int k = 0; k < f.Insns.Count; k++)
            {
                var ins = f.Insns[k];
                if (FallsThrough(ins) && f.Body.Contains(ins.NextIP) && (k + 1 == f.Insns.Count || f.Insns[k + 1].IP != ins.NextIP))
                    f.Labels.Add(ins.NextIP);
            }
        // Its instructions are written in address order, and a compiler may put
        // some of them (a cold path) below its entry: start at the entry.
        if (f.Insns.Count > 0 && f.Insns[0].IP != f.Start) sb.Append($"  goto L_{f.Start:x};\n");
        foreach (var (ins, k) in f.Insns.Select((x, k) => (x, k)))
        {
            if (f.Labels.Contains(ins.IP)) sb.Append($" L_{ins.IP:x}:;\n");
            fmtOut.Reset();
            fmt.Format(ins, fmtOut);
            sb.Append($"  /* {ins.IP:x}: {fmtOut.ToStringAndReset().Replace("*/", "* /")} */ ");
            // An instruction that turns out to have no semantics leaves nothing
            // behind: an interpolated Append writes its pieces as it goes.
            int mark = sb.Length;
            try
            {
                EmitInsn(ins);
                if (Tso && HasMem(ins) && !ThreadOwn(ins)) Order(mark);
            }
            catch (NotSupportedException e)
            {
                sb.Length = mark;
                Unimpl(ins, e.Message);
            }
            // A function that was followed rather than given as a range can stop
            // where its code would go on: into the next function (a tail call),
            // or after a call it assumed never returns.
            if (f.Body != null && FallsThrough(ins) && (k + 1 == f.Insns.Count || f.Insns[k + 1].IP != ins.NextIP))
            {
                if (f.Body.Contains(ins.NextIP)) sb.Append($" goto L_{ins.NextIP:x};");
                else if (prog.Functions.ContainsKey(ins.NextIP)) sb.Append($" {{ f_{ins.NextIP:x}(c); return; }}");
                else sb.Append($" rt_fell_off(c, {Hex(ins.NextIP)});");
            }
            sb.Append('\n');
        }
        sb.Append($"  rt_fell_off(c, {Hex(f.End)});\n");
        if (resumable)
        {
            sb.Append("  } catch (const GuestUnwind& u) {\n");
            sb.Append("    if (u.rsp > entry_rsp) throw;\n    switch (u.target) { ");
            foreach (var r in f.SetjmpResumes) sb.Append($"case {Hex(r)}: ");
            sb.Append("resume_at = u.target; break; default: throw; }\n  } }\n");
        }
        sb.Append("}\n\n");
    }

    void Unimpl(in Instruction ins, string why)
    {
        string key = why.Length > 0 ? why : ins.Mnemonic.ToString();
        Unimplemented[key] = Unimplemented.GetValueOrDefault(key) + 1;
        sb.Append($"UNIMPL({Hex(ins.IP)});");
    }

    // ── registers and operands ─────────────────────────────────────────────

    static string Field(Register full) => full switch
    {
        Register.RAX => "c->rax", Register.RCX => "c->rcx", Register.RDX => "c->rdx", Register.RBX => "c->rbx",
        Register.RSP => "c->rsp", Register.RBP => "c->rbp", Register.RSI => "c->rsi", Register.RDI => "c->rdi",
        Register.R8 => "c->r8", Register.R9 => "c->r9", Register.R10 => "c->r10", Register.R11 => "c->r11",
        Register.R12 => "c->r12", Register.R13 => "c->r13", Register.R14 => "c->r14", Register.R15 => "c->r15",
        _ => throw new NotSupportedException($"register {full}"),
    };

    static bool IsHigh8(Register r) => r is Register.AH or Register.BH or Register.CH or Register.DH;

    static string U(int size) => size switch
    {
        1 => "uint8_t", 2 => "uint16_t", 4 => "uint32_t", 8 => "uint64_t",
        _ => throw new NotSupportedException($"operand size {size}"),
    };

    static string S(int size) => size switch
    {
        1 => "int8_t", 2 => "int16_t", 4 => "int32_t", 8 => "int64_t",
        _ => throw new NotSupportedException($"operand size {size}"),
    };

    static string RegRead(Register r)
    {
        if (IsHigh8(r)) return $"(uint8_t)({Field(r.GetFullRegister())} >> 8)";
        var f = Field(r.GetFullRegister());
        return r.GetSize() switch
        {
            8 => f, 4 => $"(uint32_t){f}", 2 => $"(uint16_t){f}", 1 => $"(uint8_t){f}",
            _ => throw new NotSupportedException($"register {r}"),
        };
    }

    static string RegWrite(Register r, string v)
    {
        var f = Field(r.GetFullRegister());
        if (IsHigh8(r)) return $"{f} = ({f} & ~0xFF00ull) | ((uint64_t)(uint8_t)({v}) << 8);";
        return r.GetSize() switch
        {
            8 => $"{f} = (uint64_t)({v});",
            4 => $"{f} = (uint32_t)({v});",
            2 => $"{f} = ({f} & ~0xFFFFull) | (uint16_t)({v});",
            1 => $"{f} = ({f} & ~0xFFull) | (uint8_t)({v});",
            _ => throw new NotSupportedException($"register {r}"),
        };
    }

    /// <summary>The effective address of the instruction's memory operand.</summary>
    static string Addr(in Instruction i)
    {
        if (i.IsIPRelativeMemoryOperand) return Hex(i.IPRelativeMemoryAddress);
        var parts = new List<string>();
        if (i.MemorySegment == Register.FS) parts.Add("c->fs_base");
        else if (i.MemorySegment is Register.GS) throw new NotSupportedException("gs segment");
        bool addr32 = i.CodeSize == CodeSize.Code32 ||
                      i.MemoryBase != Register.None && i.MemoryBase.GetSize() == 4 ||
                      i.MemoryIndex != Register.None && i.MemoryIndex.GetSize() == 4;
        var inner = new List<string>();
        if (i.MemoryBase != Register.None) inner.Add(Field(i.MemoryBase.GetFullRegister()));
        if (i.MemoryIndex != Register.None)
        {
            var idx = Field(i.MemoryIndex.GetFullRegister());
            inner.Add(i.MemoryIndexScale == 1 ? idx : $"{idx} * {i.MemoryIndexScale}");
        }
        ulong disp = i.MemoryDisplacement64;
        if (disp != 0 || inner.Count == 0) inner.Add(Hex(disp));
        string e = string.Join(" + ", inner);
        if (addr32) e = $"(uint64_t)(uint32_t)({e})";
        parts.Add(e);
        return parts.Count == 1 ? parts[0] : $"({string.Join(" + ", parts)})";
    }

    static bool IsMem(OpKind k) => k == OpKind.Memory;

    /// <summary>Memory only the running thread uses: its stack (through esp) and its TEB (fs:).</summary>
    static bool ThreadOwn(in Instruction i) =>
        i.MemoryBase is Register.ESP or Register.RSP || i.MemorySegment is Register.FS or Register.GS;

    static readonly (string Plain, string Ordered)[] IntegerAccesses = new[] { 8, 16, 32, 64 }
        .SelectMany(n => new[] { ($"LD{n}(ea", $"LDO{n}(ea"), ($"ST{n}(ea", $"STO{n}(ea") }).ToArray();

    /// <summary>Makes the integer accesses of the instruction written from [from] on keep x86's order.</summary>
    void Order(int from)
    {
        foreach (var (plain, ordered) in IntegerAccesses) sb.Replace(plain, ordered, from, sb.Length - from);
    }

    static bool IsImm(OpKind k) => k is OpKind.Immediate8 or OpKind.Immediate16 or OpKind.Immediate32 or OpKind.Immediate64 or
        OpKind.Immediate8to16 or OpKind.Immediate8to32 or OpKind.Immediate8to64 or OpKind.Immediate32to64 or OpKind.Immediate8_2nd;

    int OpSize(in Instruction i, int op)
    {
        var k = i.GetOpKind(op);
        if (k == OpKind.Register) return i.GetOpRegister(op).GetSize();
        if (IsMem(k)) return i.MemorySize.GetSize();
        // An immediate takes the size of the other operand.
        if (op > 0) return OpSize(i, 0);
        throw new NotSupportedException("immediate destination");
    }

    /// <summary>The value of operand [op], read at [size] bytes, as the matching uintN_t.</summary>
    string Read(in Instruction i, int op, int size)
    {
        var k = i.GetOpKind(op);
        if (k == OpKind.Register)
        {
            var r = i.GetOpRegister(op);
            if (!r.IsGPR()) throw new NotSupportedException($"read of {r}");
            return RegRead(r);
        }
        if (IsMem(k)) return $"LD{size * 8}(ea)";
        if (IsImm(k))
        {
            ulong v = i.GetImmediate(op);
            ulong masked = size == 8 ? v : v & ((1UL << (size * 8)) - 1);
            return $"(({U(size)}){Hex(masked)})";
        }
        throw new NotSupportedException($"operand kind {k}");
    }

    string Write(in Instruction i, int op, int size, string v)
    {
        var k = i.GetOpKind(op);
        if (k == OpKind.Register)
        {
            var r = i.GetOpRegister(op);
            if (!r.IsGPR()) throw new NotSupportedException($"write of {r}");
            return RegWrite(r, v);
        }
        if (IsMem(k)) return $"ST{size * 8}(ea, ({U(size)})({v}));";
        throw new NotSupportedException($"write to {k}");
    }

    bool HasMem(in Instruction i)
    {
        for (int op = 0; op < i.OpCount; op++) if (IsMem(i.GetOpKind(op))) return true;
        return false;
    }

    string Ea(in Instruction i) => HasMem(i) ? $"uint64_t ea = {Addr(i)}; (void)ea; " : "";

    static string Cond(ConditionCode cc) => cc switch
    {
        ConditionCode.o => "of", ConditionCode.no => "!of",
        ConditionCode.b => "cf", ConditionCode.ae => "!cf",
        ConditionCode.e => "zf", ConditionCode.ne => "!zf",
        ConditionCode.be => "(cf|zf)", ConditionCode.a => "!(cf|zf)",
        ConditionCode.s => "sf", ConditionCode.ns => "!sf",
        ConditionCode.p => "pf", ConditionCode.np => "!pf",
        ConditionCode.l => "(sf!=of)", ConditionCode.ge => "(sf==of)",
        ConditionCode.le => "(zf|(sf!=of))", ConditionCode.g => "(!zf&&(sf==of))",
        _ => throw new NotSupportedException($"condition {cc}"),
    };

    // ── control flow ───────────────────────────────────────────────────────

    static bool FallsThrough(in Instruction i) =>
        i.FlowControl is FlowControl.Next or FlowControl.ConditionalBranch or FlowControl.Call or FlowControl.IndirectCall;

    static bool IsDirect(in Instruction i) => i.Op0Kind is OpKind.NearBranch16 or OpKind.NearBranch32 or OpKind.NearBranch64;

    string CallTo(ulong t)
    {
        if (prog.ImportsByPlt.TryGetValue(t, out var imp)) return $"plt_{imp.Sym}(c);";
        if (prog.Functions.ContainsKey(t)) return $"f_{t:x}(c);";
        return $"rt_call(c, {Hex(t)});";
    }

    /// <summary>A call or jump through a fixed slot that holds an import (a PE's IAT), as a direct call.</summary>
    string? CallThroughSlot(in Instruction i)
    {
        if (PeProgram.SlotOf(i) is not ulong slot) return null;
        if (prog.ImportsBySlot.TryGetValue(slot, out var imp)) return $"plt_{imp.Sym}(c);";
        if (prog is PeProgram pe && pe.BoundSlots.TryGetValue(slot, out var t)) return CallTo(t);
        return null;
    }

    string Push(string v) => $"{{ uint64_t pv = {v}; c->rsp -= {W}; ST{W * 8}(c->rsp, {(W == 8 ? "" : $"({U(W)})")}pv); }}";

    void EmitCall(in Instruction i)
    {
        string ret = $"c->rsp -= {W}; ST{W * 8}(c->rsp, {Hex(i.NextIP)}); ";
        if (IsDirect(i))
        {
            sb.Append("{ ").Append(ret).Append(CallTo(i.NearBranchTarget)).Append(" }");
            return;
        }
        if (CallThroughSlot(i) is string direct)
        {
            sb.Append("{ ").Append(ret).Append(direct).Append(" }");
            return;
        }
        // Indirect: the target is computed before the push, as the CPU does
        // (`call [rsp+8]` reads the slot the push would otherwise overwrite).
        sb.Append($"{{ {Ea(i)}uint64_t t = {Read(i, 0, W)}; {ret}rt_call(c, t); }}");
    }

    void EmitJmp(in Instruction i)
    {
        if (IsDirect(i))
        {
            ulong t = i.NearBranchTarget;
            if (f.Contains(t)) { sb.Append($"goto L_{t:x};"); return; }
            sb.Append("{ ").Append(CallTo(t)).Append(" return; }");
            return;
        }
        if (f.Tables.TryGetValue(i.IP, out var jt))
        {
            sb.Append(jt.Plain ? $"switch ({Field(jt.Index)}) {{ " : $"switch ((int32_t){Field(jt.Index)}) {{ ");
            for (int k = 0; k < jt.Targets.Count; k++) sb.Append($"case {jt.IndexOf(k)}: goto L_{jt.Targets[k]:x}; ");
            sb.Append($"default: rt_bad_jump(c, {Hex(i.IP)}, {Field(jt.Index)}); return; }}");
            return;
        }
        if (CallThroughSlot(i) is string direct)
        {
            sb.Append("{ ").Append(direct).Append(" return; }");
            return;
        }
        // An indirect jump that is not a switch is a tail call through a pointer.
        sb.Append($"{{ {Ea(i)}uint64_t t = {Read(i, 0, W)}; rt_call(c, t); return; }}");
    }

    void EmitJcc(in Instruction i) => EmitBranchIf(i, Cond(i.ConditionCode));

    void EmitBranchIf(in Instruction i, string cond)
    {
        ulong t = i.NearBranchTarget;
        if (f.Contains(t)) sb.Append($"if ({cond}) goto L_{t:x};");
        else sb.Append($"if ({cond}) {{ {CallTo(t)} return; }}");
    }

    // ── the instructions ───────────────────────────────────────────────────

    void Count(in Instruction i) => Used[i.Mnemonic.ToString()] = Used.GetValueOrDefault(i.Mnemonic.ToString()) + 1;

    void EmitInsn(in Instruction i)
    {
        Count(i);
        if (i.HasLockPrefix && HasMem(i)) { EmitLocked(i); return; }
        switch (i.Mnemonic)
        {
            case Mnemonic.Nop: case Mnemonic.Pause: case Mnemonic.Prefetchnta:
            case Mnemonic.Prefetcht0: case Mnemonic.Prefetcht1: case Mnemonic.Prefetcht2: case Mnemonic.Endbr64:
            case Mnemonic.Lfence: case Mnemonic.Sfence: case Mnemonic.Wait: case Mnemonic.Emms:
                sb.Append(';');
                return;
            case Mnemonic.Cld: sb.Append(dfLocal ? "df = 0;" : ";"); return;
            case Mnemonic.Std: sb.Append("df = 1;"); return;
            case Mnemonic.Lahf:
                sb.Append("c->rax = (c->rax & ~0xFF00ull) | ((uint64_t)(uint8_t)((sf << 7) | (zf << 6) | (pf << 2) | 2 | cf) << 8);");
                return;
            case Mnemonic.Sahf:
                sb.Append("{ uint8_t ah = (uint8_t)(c->rax >> 8); sf = (ah >> 7) & 1; zf = (ah >> 6) & 1; pf = (ah >> 2) & 1; cf = ah & 1; }");
                return;
            case Mnemonic.Pushfd: case Mnemonic.Pushfq:
                sb.Append(Push("efl | cf | (pf << 2) | (zf << 6) | (sf << 7) | (df << 10) | ((uint32_t)of << 11)"));
                return;
            case Mnemonic.Popfd: case Mnemonic.Popfq:
                sb.Append($"{{ uint32_t v = LD32(c->rsp); c->rsp += {W}; cf = v & 1; pf = (v >> 2) & 1; zf = (v >> 6) & 1; sf = (v >> 7) & 1; " +
                          "df = (v >> 10) & 1; of = (v >> 11) & 1; efl = (v & ~0xCC5u) | 2; }");
                return;
            case Mnemonic.Cpuid: sb.Append("rt_cpuid(c);"); return;
            case Mnemonic.Rdtsc: sb.Append("rt_rdtsc(c);"); return;
            case Mnemonic.Int:
                sb.Append($"rt_trap(c, {Hex(i.IP)});");
                return;
            case Mnemonic.Xlatb:
                sb.Append(W == 8 ? "c->rax = (c->rax & ~0xFFull) | LD8(c->rbx + (uint8_t)c->rax);"
                                 : "c->rax = (c->rax & ~0xFFull) | LD8((uint64_t)(uint32_t)(c->rbx + (uint8_t)c->rax));");
                return;
            case Mnemonic.Jecxz: EmitBranchIf(i, "(uint32_t)c->rcx == 0"); return;
            case Mnemonic.Jrcxz: EmitBranchIf(i, "c->rcx == 0"); return;
            case Mnemonic.Mfence:
                sb.Append("__atomic_thread_fence(__ATOMIC_SEQ_CST);");
                return;
            case Mnemonic.Hlt: case Mnemonic.Ud2: case Mnemonic.Int3:
                sb.Append($"rt_trap(c, {Hex(i.IP)});");
                return;

            case Mnemonic.Call: EmitCall(i); return;
            case Mnemonic.Jmp: EmitJmp(i); return;
            case Mnemonic.Ret:
                {
                    ulong extra = i.OpCount > 0 ? i.GetImmediate(0) : 0;
                    if (f.Traced) sb.Append($"rt_trace_out(c, \"{CStr(f.Name)}\"); ");
                    sb.Append($"c->rsp += {(ulong)W + extra}; return;");
                    return;
                }
            case Mnemonic.Je: case Mnemonic.Jne: case Mnemonic.Jb: case Mnemonic.Jae: case Mnemonic.Jbe: case Mnemonic.Ja:
            case Mnemonic.Jl: case Mnemonic.Jge: case Mnemonic.Jle: case Mnemonic.Jg: case Mnemonic.Js: case Mnemonic.Jns:
            case Mnemonic.Jo: case Mnemonic.Jno: case Mnemonic.Jp: case Mnemonic.Jnp:
                EmitJcc(i);
                return;

            case Mnemonic.Push:
                {
                    // A word, unless an operand-size prefix makes it 16 bits.
                    int size = -i.StackPointerIncrement;
                    if (i.Op0Kind == OpKind.Register && !i.Op0Register.IsGPR()) throw new NotSupportedException("push of a segment register");
                    if (size != W && size != 2) throw new NotSupportedException($"push of {size} bytes");
                    string v = IsImm(i.Op0Kind) ? Hex(i.GetImmediate(0)) : Read(i, 0, size);
                    string cast = size == 8 ? "" : $"({U(size)})";
                    sb.Append($"{{ {Ea(i)}{{ uint64_t pv = {v}; c->rsp -= {size}; ST{size * 8}(c->rsp, {cast}pv); }} }}");
                    return;
                }
            case Mnemonic.Pop:
                {
                    int size = i.StackPointerIncrement;
                    if (i.Op0Kind == OpKind.Register && !i.Op0Register.IsGPR()) throw new NotSupportedException("pop of a segment register");
                    sb.Append($"{{ {U(size)} v = LD{size * 8}(c->rsp); c->rsp += {size}; {Ea(i)}{Write(i, 0, size, "v")} }}");
                    return;
                }
            case Mnemonic.Leave:
                sb.Append(W == 8 ? "c->rsp = c->rbp; c->rbp = LD64(c->rsp); c->rsp += 8;"
                                 : "c->rsp = (uint32_t)c->rbp; c->rbp = LD32(c->rsp); c->rsp += 4;");
                return;
            case Mnemonic.Pushad:
                sb.Append("{ uint32_t sp = (uint32_t)c->rsp; uint32_t v[8] = { (uint32_t)c->rax, (uint32_t)c->rcx, (uint32_t)c->rdx, (uint32_t)c->rbx, sp, (uint32_t)c->rbp, (uint32_t)c->rsi, (uint32_t)c->rdi }; " +
                          "for (int k = 0; k < 8; k++) { c->rsp -= 4; ST32(c->rsp, v[k]); } }");
                return;
            case Mnemonic.Popad:
                sb.Append("{ c->rdi = LD32(c->rsp); c->rsi = LD32(c->rsp + 4); c->rbp = LD32(c->rsp + 8); c->rbx = LD32(c->rsp + 16); " +
                          "c->rdx = LD32(c->rsp + 20); c->rcx = LD32(c->rsp + 24); c->rax = LD32(c->rsp + 28); c->rsp += 32; }");
                return;

            case Mnemonic.Mov:
                {
                    int size = OpSize(i, 0);
                    if (i.Op1Kind == OpKind.Register && i.Op1Register.IsSegmentRegister() && !(i.Op0Kind == OpKind.Register && !i.Op0Register.IsGPR()))
                    {
                        // The selectors Windows (WoW64) or Linux load: a program only saves them, into a crash report.
                        ulong sel = i.Op1Register switch
                        {
                            Register.CS => W == 4 ? 0x23UL : 0x33UL, Register.FS => W == 4 ? 0x53UL : 0, Register.GS => W == 4 ? 0x2bUL : 0, _ => 0x2bUL,
                        };
                        sb.Append($"{{ {Ea(i)}{Write(i, 0, size, Hex(sel))} }}");
                        return;
                    }
                    if (i.Op0Kind == OpKind.Register && !i.Op0Register.IsGPR() || i.Op1Kind == OpKind.Register && !i.Op1Register.IsGPR())
                        throw new NotSupportedException("mov with a segment or control register");
                    sb.Append($"{{ {Ea(i)}{Write(i, 0, size, Read(i, 1, size))} }}");
                    return;
                }
            case Mnemonic.Movzx:
                {
                    int ds = OpSize(i, 0), ss = OpSize(i, 1);
                    sb.Append($"{{ {Ea(i)}{Write(i, 0, ds, $"({U(ds)})({Read(i, 1, ss)})")} }}");
                    return;
                }
            case Mnemonic.Movsx: case Mnemonic.Movsxd:
                {
                    int ds = OpSize(i, 0), ss = OpSize(i, 1);
                    sb.Append($"{{ {Ea(i)}{Write(i, 0, ds, $"({U(ds)})({S(ds)})({S(ss)})({Read(i, 1, ss)})")} }}");
                    return;
                }
            case Mnemonic.Lea:
                {
                    int ds = OpSize(i, 0);
                    sb.Append(RegWrite(i.Op0Register, Addr(i)));
                    _ = ds;
                    return;
                }
            case Mnemonic.Xchg:
                {
                    int size = OpSize(i, 0);
                    if (IsMem(i.Op0Kind) || IsMem(i.Op1Kind))
                    {
                        int regOp = IsMem(i.Op0Kind) ? 1 : 0;
                        string ptr = W == 4 ? $"({U(size)}*)G2H(ea)" : $"({U(size)}*)ea";
                        sb.Append($"{{ {Ea(i)}{U(size)} v = {Read(i, regOp, size)}; {U(size)} old = __atomic_exchange_n({ptr}, v, __ATOMIC_SEQ_CST); {Write(i, regOp, size, "old")} }}");
                    }
                    else
                        sb.Append($"{{ {U(size)} a = {Read(i, 0, size)}, b = {Read(i, 1, size)}; {Write(i, 0, size, "b")} {Write(i, 1, size, "a")} }}");
                    return;
                }

            case Mnemonic.Add: case Mnemonic.Sub: case Mnemonic.Cmp: case Mnemonic.And: case Mnemonic.Or:
            case Mnemonic.Xor: case Mnemonic.Test: case Mnemonic.Adc: case Mnemonic.Sbb:
                EmitAlu(i);
                return;
            case Mnemonic.Inc: case Mnemonic.Dec: case Mnemonic.Neg: case Mnemonic.Not:
                EmitUnary(i);
                return;
            case Mnemonic.Shl: case Mnemonic.Sal: case Mnemonic.Shr: case Mnemonic.Sar: case Mnemonic.Rol: case Mnemonic.Ror:
                EmitShift(i);
                return;
            case Mnemonic.Imul: case Mnemonic.Mul: case Mnemonic.Idiv: case Mnemonic.Div:
                EmitMulDiv(i);
                return;

            case Mnemonic.Cdqe: sb.Append("c->rax = (uint64_t)(int64_t)(int32_t)c->rax;"); return;
            case Mnemonic.Cwde: sb.Append("c->rax = (uint32_t)(int32_t)(int16_t)c->rax;"); return;
            case Mnemonic.Cbw: sb.Append("c->rax = (c->rax & ~0xFFFFull) | (uint16_t)(int16_t)(int8_t)c->rax;"); return;
            case Mnemonic.Cdq: sb.Append("c->rdx = (uint32_t)((int32_t)c->rax >> 31);"); return;
            case Mnemonic.Cqo: sb.Append("c->rdx = (uint64_t)((int64_t)c->rax >> 63);"); return;
            case Mnemonic.Cwd: sb.Append("c->rdx = (c->rdx & ~0xFFFFull) | (uint16_t)((int16_t)c->rax >> 15);"); return;

            case Mnemonic.Sete: case Mnemonic.Setne: case Mnemonic.Setb: case Mnemonic.Setae: case Mnemonic.Setbe:
            case Mnemonic.Seta: case Mnemonic.Setl: case Mnemonic.Setge: case Mnemonic.Setle: case Mnemonic.Setg:
            case Mnemonic.Sets: case Mnemonic.Setns: case Mnemonic.Seto: case Mnemonic.Setno: case Mnemonic.Setp:
            case Mnemonic.Setnp:
                sb.Append($"{{ {Ea(i)}{Write(i, 0, 1, $"(uint8_t)({Cond(i.ConditionCode)} ? 1 : 0)")} }}");
                return;
            case Mnemonic.Cmove: case Mnemonic.Cmovne: case Mnemonic.Cmovb: case Mnemonic.Cmovae: case Mnemonic.Cmovbe:
            case Mnemonic.Cmova: case Mnemonic.Cmovl: case Mnemonic.Cmovge: case Mnemonic.Cmovle: case Mnemonic.Cmovg:
            case Mnemonic.Cmovs: case Mnemonic.Cmovns: case Mnemonic.Cmovo: case Mnemonic.Cmovno: case Mnemonic.Cmovp:
            case Mnemonic.Cmovnp:
                {
                    int size = OpSize(i, 0);
                    // A 32-bit cmov writes (and so zero-extends) its destination even when the condition is false.
                    sb.Append($"{{ {Ea(i)}{U(size)} s = {Read(i, 1, size)}; {Write(i, 0, size, $"{Cond(i.ConditionCode)} ? s : {Read(i, 0, size)}")} }}");
                    return;
                }

            case Mnemonic.Bswap:
                {
                    int size = OpSize(i, 0);
                    string fn = size == 8 ? "__builtin_bswap64" : "__builtin_bswap32";
                    sb.Append(Write(i, 0, size, $"{fn}({Read(i, 0, size)})"));
                    return;
                }
            case Mnemonic.Bsr: case Mnemonic.Bsf:
                {
                    int size = OpSize(i, 0);
                    string v = i.Mnemonic == Mnemonic.Bsr
                        ? (size == 8 ? "63 - __builtin_clzll(s)" : "31 - __builtin_clz((uint32_t)s)")
                        : (size == 8 ? "__builtin_ctzll(s)" : "__builtin_ctz((uint32_t)s)");
                    sb.Append($"{{ {Ea(i)}{U(size)} s = {Read(i, 1, size)}; zf = s == 0; if (s) {{ {Write(i, 0, size, v)} }} }}");
                    return;
                }
            case Mnemonic.Bt when !(IsMem(i.Op0Kind) && !IsImm(i.Op1Kind)):
                {
                    int size = OpSize(i, 0);
                    sb.Append($"{{ {Ea(i)}{U(size)} a = {Read(i, 0, size)}; cf = (a >> ({Read(i, 1, size)} & {size * 8 - 1})) & 1; }}");
                    return;
                }
            case Mnemonic.Bt: case Mnemonic.Bts: case Mnemonic.Btr: case Mnemonic.Btc:
                {
                    int size = OpSize(i, 0), bits = size * 8;
                    string T = U(size);
                    string? set = i.Mnemonic switch { Mnemonic.Bts => "a | m", Mnemonic.Btr => "a & ~m", Mnemonic.Btc => "a ^ m", _ => null };
                    if (IsMem(i.Op0Kind) && !IsImm(i.Op1Kind))
                    {
                        // A bit offset in a register reaches past the operand: the address moves by whole operands.
                        int shift = size == 8 ? 6 : size == 4 ? 5 : 4;
                        sb.Append($"{{ int64_t off = ({S(size)}){Read(i, 1, size)}; uint64_t ea = {Addr(i)} + (uint64_t)((off >> {shift}) * {size}); " +
                                  $"{T} m = ({T})(({T})1 << (off & {bits - 1})); {T} a = LD{bits}(ea); cf = (a & m) != 0; {(set != null ? $"ST{bits}(ea, ({T})({set}));" : "")} }}");
                    }
                    else
                        sb.Append($"{{ {Ea(i)}{T} a = {Read(i, 0, size)}; {T} m = ({T})(({T})1 << ({Read(i, 1, size)} & {bits - 1})); cf = (a & m) != 0; " +
                                  $"{(set != null ? Write(i, 0, size, set) : "")} }}");
                    return;
                }
            case Mnemonic.Shld: case Mnemonic.Shrd:
                {
                    int size = OpSize(i, 0), bits = size * 8, mask = size == 8 ? 63 : 31;
                    string T = U(size), ST = S(size);
                    string count = IsImm(i.Op2Kind) ? $"{(int)(i.GetImmediate(2) & (ulong)mask)}" : $"((unsigned)(uint8_t)c->rcx & {mask})";
                    string wide = size == 8 ? "unsigned __int128" : "uint64_t";
                    string body = i.Mnemonic == Mnemonic.Shld
                        ? $"r = ({T})((((({wide})a << {bits}) | b) << n) >> {bits}); cf = (a >> ({bits} - n)) & 1;"
                        : $"r = ({T})(((({wide})b << {bits}) | a) >> n); cf = (a >> (n - 1)) & 1;";
                    sb.Append($"{{ {Ea(i)}unsigned n = {count}; if (n) {{ {T} a = {Read(i, 0, size)}, b = {Read(i, 1, size)}, r; {body} " +
                              $"{Write(i, 0, size, "r")} zf = r == 0; sf = ({ST})r < 0; pf = PF8(r); of = ({ST})(r ^ a) < 0; }} }}");
                    return;
                }
            case Mnemonic.Rcr: case Mnemonic.Rcl:
                {
                    int size = OpSize(i, 0), bits = size * 8, mask = size == 8 ? 63 : 31;
                    string T = U(size), ST = S(size);
                    string count = i.OpCount == 1 ? "1" : IsImm(i.Op1Kind) ? $"{(int)(i.GetImmediate(1) & (ulong)mask)}" : $"((unsigned)(uint8_t)c->rcx & {mask})";
                    // Through the carry: bits + 1 positions, one at a time (the count is almost always 1).
                    string step = i.Mnemonic == Mnemonic.Rcr
                        ? $"uint8_t o = a & 1; a = ({T})((a >> 1) | (({T})cf << {bits - 1})); cf = o;"
                        : $"uint8_t o = (a >> {bits - 1}) & 1; a = ({T})((a << 1) | cf); cf = o;";
                    string ofx = i.Mnemonic == Mnemonic.Rcr ? $"of = (uint8_t)(((a0 >> {bits - 1}) & 1) ^ c0);" : $"of = (uint8_t)(((a >> {bits - 1}) & 1) ^ cf);";
                    sb.Append($"{{ {Ea(i)}unsigned n = {count}{(size < 4 ? $" % {bits + 1}" : "")}; if (n) {{ {T} a = {Read(i, 0, size)}, a0 = a; uint8_t c0 = cf; (void)a0; (void)c0; " +
                              $"for (unsigned k = 0; k < n; k++) {{ {step} }} {Write(i, 0, size, "a")} {ofx} }} }}");
                    return;
                }

            case Mnemonic.Xadd:
                {
                    int size = OpSize(i, 0);
                    sb.Append($"{{ {Ea(i)}{U(size)} a = {Read(i, 0, size)}, b = {Read(i, 1, size)}, r = a + b; {Write(i, 1, size, "a")} {Write(i, 0, size, "r")} FL_ADD({S(size)}, a, b, r); }}");
                    return;
                }
            case Mnemonic.Cmpxchg:
                {
                    int size = OpSize(i, 0);
                    string acc = RegRead(size switch { 1 => Register.AL, 2 => Register.AX, 4 => Register.EAX, _ => Register.RAX });
                    string accW = RegWrite(size switch { 1 => Register.AL, 2 => Register.AX, 4 => Register.EAX, _ => Register.RAX }, "d");
                    sb.Append($"{{ {Ea(i)}{U(size)} a = {acc}, d = {Read(i, 0, size)}, r = a - d; FL_SUB({S(size)}, a, d, r); if (zf) {{ {Write(i, 0, size, Read(i, 1, size))} }} else {{ {accW} }} }}");
                    return;
                }

            case Mnemonic.Movsb: case Mnemonic.Movsw: case Mnemonic.Movsq: case Mnemonic.Stosb: case Mnemonic.Stosw:
            case Mnemonic.Stosd: case Mnemonic.Stosq: case Mnemonic.Cmpsb: case Mnemonic.Scasb:
                EmitString(i);
                return;
            case Mnemonic.Movsd:
                if (i.Code == Code.Movsd_m32_m32) { EmitString(i); return; }
                EmitSse(i);
                return;
            case Mnemonic.Cmpsd:
                if (i.Code == Code.Cmpsd_m32_m32) { EmitString(i); return; }
                EmitSse(i);
                return;
        }
        // A processor without 3DNow! (what rt_cpuid reports) faults on it: only a guarded probe runs one.
        if (i.Encoding == EncodingKind.D3NOW) { sb.Append($"rt_trap(c, {Hex(i.IP)});"); return; }
        if (i.Mnemonic.ToString().StartsWith('F')) { EmitX87(i); return; }
        EmitSse(i);
    }

    void EmitAlu(in Instruction i)
    {
        int size = OpSize(i, 0);
        string T = U(size), ST = S(size);
        string a = Read(i, 0, size), b = Read(i, 1, size);
        sb.Append($"{{ {Ea(i)}{T} a = {a}, b = {b}; ");
        switch (i.Mnemonic)
        {
            case Mnemonic.Add: sb.Append($"{T} r = a + b; {Write(i, 0, size, "r")} FL_ADD({ST}, a, b, r);"); break;
            case Mnemonic.Sub: sb.Append($"{T} r = a - b; {Write(i, 0, size, "r")} FL_SUB({ST}, a, b, r);"); break;
            case Mnemonic.Cmp: sb.Append($"{T} r = a - b; FL_SUB({ST}, a, b, r);"); break;
            case Mnemonic.And: sb.Append($"{T} r = a & b; {Write(i, 0, size, "r")} FL_LOGIC({ST}, r);"); break;
            case Mnemonic.Or: sb.Append($"{T} r = a | b; {Write(i, 0, size, "r")} FL_LOGIC({ST}, r);"); break;
            case Mnemonic.Xor: sb.Append($"{T} r = a ^ b; {Write(i, 0, size, "r")} FL_LOGIC({ST}, r);"); break;
            case Mnemonic.Test: sb.Append($"{T} r = a & b; FL_LOGIC({ST}, r);"); break;
            case Mnemonic.Adc:
                sb.Append($"{T} ci = cf, r = a + b + ci; {Write(i, 0, size, "r")} cf = (r < a) || (ci && r == a); zf = r == 0; sf = ({ST})r < 0; of = ({ST})((a ^ r) & (b ^ r)) < 0; pf = PF8(r);");
                break;
            case Mnemonic.Sbb:
                sb.Append($"{T} ci = cf, r = a - b - ci; {Write(i, 0, size, "r")} cf = (a < b) || (ci && a == b); zf = r == 0; sf = ({ST})r < 0; of = ({ST})((a ^ b) & (a ^ r)) < 0; pf = PF8(r);");
                break;
        }
        sb.Append(" }");
    }

    void EmitUnary(in Instruction i)
    {
        int size = OpSize(i, 0);
        string T = U(size), ST = S(size);
        sb.Append($"{{ {Ea(i)}{T} a = {Read(i, 0, size)}; ");
        switch (i.Mnemonic)
        {
            case Mnemonic.Inc: sb.Append($"{T} r = a + 1; {Write(i, 0, size, "r")} zf = r == 0; sf = ({ST})r < 0; of = ({ST})(~a & r) < 0; pf = PF8(r);"); break;
            case Mnemonic.Dec: sb.Append($"{T} r = a - 1; {Write(i, 0, size, "r")} zf = r == 0; sf = ({ST})r < 0; of = ({ST})(a & ~r) < 0; pf = PF8(r);"); break;
            case Mnemonic.Neg: sb.Append($"{T} r = ({T})(0 - a); {Write(i, 0, size, "r")} cf = a != 0; zf = r == 0; sf = ({ST})r < 0; of = ({ST})(a & r) < 0; pf = PF8(r);"); break;
            case Mnemonic.Not: sb.Append($"{Write(i, 0, size, $"({T})~a")}"); break;
        }
        sb.Append(" }");
    }

    void EmitShift(in Instruction i)
    {
        int size = OpSize(i, 0), bits = size * 8;
        string T = U(size), ST = S(size);
        int mask = size == 8 ? 63 : 31;
        string count;
        if (i.OpCount == 1) count = "1";
        else if (IsImm(i.Op1Kind)) count = $"{(int)(i.GetImmediate(1) & (ulong)mask)}";
        else count = $"((unsigned)(uint8_t)c->rcx & {mask})";
        if (count == "0") { sb.Append(';'); return; }
        sb.Append($"{{ {Ea(i)}unsigned n = {count}; if (n) {{ {T} a = {Read(i, 0, size)}; ");
        switch (i.Mnemonic)
        {
            case Mnemonic.Shl: case Mnemonic.Sal:
                sb.Append($"{T} r = ({T})((uint64_t)a << n); cf = n <= {bits} ? (uint8_t)(((uint64_t)a >> ({bits} - n)) & 1) : 0; of = (({ST})r < 0) ^ cf;");
                break;
            case Mnemonic.Shr:
                sb.Append($"{T} r = ({T})((uint64_t)a >> n); cf = (uint8_t)(((uint64_t)a >> (n - 1)) & 1); of = ({ST})a < 0;");
                break;
            case Mnemonic.Sar:
                sb.Append($"{T} r = ({T})((int64_t)({ST})a >> n); cf = (uint8_t)(((int64_t)({ST})a >> (n - 1)) & 1); of = 0;");
                break;
            case Mnemonic.Rol:
                sb.Append($"unsigned m = n % {bits}; {T} r = m ? ({T})((a << m) | (a >> ({bits} - m))) : a; cf = r & 1; of = (({ST})r < 0) ^ cf;");
                sb.Append($" {Write(i, 0, size, "r")} }} }}");
                return;
            case Mnemonic.Ror:
                sb.Append($"unsigned m = n % {bits}; {T} r = m ? ({T})((a >> m) | (a << ({bits} - m))) : a; cf = ({ST})r < 0; of = (({ST})r < 0) ^ ((({ST})(r << 1)) < 0);");
                sb.Append($" {Write(i, 0, size, "r")} }} }}");
                return;
        }
        sb.Append($" {Write(i, 0, size, "r")} zf = r == 0; sf = ({ST})r < 0; pf = PF8(r); }} }}");
    }

    void EmitMulDiv(in Instruction i)
    {
        if (i.Mnemonic == Mnemonic.Imul && i.OpCount >= 2)
        {
            int size = OpSize(i, 0);
            string a = i.OpCount == 3 ? Read(i, 1, size) : Read(i, 0, size);
            string b = i.OpCount == 3 ? Read(i, 2, size) : Read(i, 1, size);
            string wide = size == 8 ? "__int128" : "int64_t";
            sb.Append($"{{ {Ea(i)}{wide} p = ({wide})({S(size)}){a} * ({wide})({S(size)}){b}; {U(size)} r = ({U(size)})p; {Write(i, 0, size, "r")} cf = of = p != ({wide})({S(size)})r; zf = r == 0; sf = ({S(size)})r < 0; }}");
            return;
        }
        int sz = OpSize(i, 0);
        string src = Read(i, 0, sz);
        string e = Ea(i);
        switch (i.Mnemonic, sz)
        {
            case (Mnemonic.Mul, 8):
                sb.Append($"{{ {e}unsigned __int128 p = (unsigned __int128)c->rax * {src}; c->rax = (uint64_t)p; c->rdx = (uint64_t)(p >> 64); cf = of = c->rdx != 0; }}");
                return;
            case (Mnemonic.Mul, 4):
                sb.Append($"{{ {e}uint64_t p = (uint64_t)(uint32_t)c->rax * {src}; c->rax = (uint32_t)p; c->rdx = (uint32_t)(p >> 32); cf = of = (p >> 32) != 0; }}");
                return;
            case (Mnemonic.Imul, 8):
                sb.Append($"{{ {e}__int128 p = (__int128)(int64_t)c->rax * (int64_t){src}; c->rax = (uint64_t)p; c->rdx = (uint64_t)(p >> 64); cf = of = p != (__int128)(int64_t)p; }}");
                return;
            case (Mnemonic.Imul, 4):
                sb.Append($"{{ {e}int64_t p = (int64_t)(int32_t)c->rax * (int32_t){src}; c->rax = (uint32_t)p; c->rdx = (uint32_t)((uint64_t)p >> 32); cf = of = p != (int32_t)p; }}");
                return;
            case (Mnemonic.Div, 8):
                sb.Append($"{{ {e}uint64_t d = {src}; if (!d) rt_divide_error(c, {Hex(i.IP)}); unsigned __int128 n = ((unsigned __int128)c->rdx << 64) | c->rax; c->rax = (uint64_t)(n / d); c->rdx = (uint64_t)(n % d); }}");
                return;
            case (Mnemonic.Div, 4):
                sb.Append($"{{ {e}uint32_t d = {src}; if (!d) rt_divide_error(c, {Hex(i.IP)}); uint64_t n = ((uint64_t)(uint32_t)c->rdx << 32) | (uint32_t)c->rax; c->rax = (uint32_t)(n / d); c->rdx = (uint32_t)(n % d); }}");
                return;
            case (Mnemonic.Idiv, 8):
                sb.Append($"{{ {e}int64_t d = (int64_t){src}; if (!d) rt_divide_error(c, {Hex(i.IP)}); __int128 n = (__int128)(((unsigned __int128)c->rdx << 64) | c->rax); c->rax = (uint64_t)(int64_t)(n / d); c->rdx = (uint64_t)(int64_t)(n % d); }}");
                return;
            case (Mnemonic.Idiv, 4):
                sb.Append($"{{ {e}int32_t d = (int32_t){src}; if (!d) rt_divide_error(c, {Hex(i.IP)}); int64_t n = (int64_t)(((uint64_t)(uint32_t)c->rdx << 32) | (uint32_t)c->rax); c->rax = (uint32_t)(int32_t)(n / d); c->rdx = (uint32_t)(int32_t)(n % d); }}");
                return;
            case (Mnemonic.Div, 1):
                sb.Append($"{{ {e}uint8_t d = {src}; if (!d) rt_divide_error(c, {Hex(i.IP)}); uint16_t n = (uint16_t)c->rax; c->rax = (c->rax & ~0xFFFFull) | (uint16_t)(((n % d) << 8) | (uint8_t)(n / d)); }}");
                return;
            case (Mnemonic.Imul, 1):
                sb.Append($"{{ {e}int16_t p = (int16_t)((int8_t)c->rax * (int8_t){src}); c->rax = (c->rax & ~0xFFFFull) | (uint16_t)p; cf = of = p != (int8_t)p; }}");
                return;
            case (Mnemonic.Mul, 1):
                sb.Append($"{{ {e}uint16_t p = (uint16_t)((uint8_t)c->rax * {src}); c->rax = (c->rax & ~0xFFFFull) | p; cf = of = (p >> 8) != 0; }}");
                return;
        }
        throw new NotSupportedException($"{i.Mnemonic} with a {sz}-byte operand");
    }

    void EmitLocked(in Instruction i)
    {
        int size = OpSize(i, 0);
        string T = U(size), ST = S(size);
        string p = W == 4 ? $"({T}*)G2H(ea)" : $"({T}*)ea";
        switch (i.Mnemonic)
        {
            case Mnemonic.Xadd:
                sb.Append($"{{ {Ea(i)}{T} b = {Read(i, 1, size)}; {T} a = __atomic_fetch_add({p}, b, __ATOMIC_SEQ_CST); {T} r = a + b; {Write(i, 1, size, "a")} FL_ADD({ST}, a, b, r); }}");
                return;
            case Mnemonic.Add:
                sb.Append($"{{ {Ea(i)}{T} b = {Read(i, 1, size)}; {T} a = __atomic_fetch_add({p}, b, __ATOMIC_SEQ_CST); {T} r = a + b; FL_ADD({ST}, a, b, r); }}");
                return;
            case Mnemonic.Sub:
                sb.Append($"{{ {Ea(i)}{T} b = {Read(i, 1, size)}; {T} a = __atomic_fetch_sub({p}, b, __ATOMIC_SEQ_CST); {T} r = a - b; FL_SUB({ST}, a, b, r); }}");
                return;
            case Mnemonic.Inc:
                sb.Append($"{{ {Ea(i)}{T} a = __atomic_fetch_add({p}, 1, __ATOMIC_SEQ_CST); {T} r = a + 1; zf = r == 0; sf = ({ST})r < 0; of = ({ST})(~a & r) < 0; pf = PF8(r); }}");
                return;
            case Mnemonic.Dec:
                sb.Append($"{{ {Ea(i)}{T} a = __atomic_fetch_sub({p}, 1, __ATOMIC_SEQ_CST); {T} r = a - 1; zf = r == 0; sf = ({ST})r < 0; of = ({ST})(a & ~r) < 0; pf = PF8(r); }}");
                return;
            case Mnemonic.And: case Mnemonic.Or: case Mnemonic.Xor:
                {
                    string op = i.Mnemonic == Mnemonic.And ? "and" : i.Mnemonic == Mnemonic.Or ? "or" : "xor";
                    string c = i.Mnemonic == Mnemonic.And ? "&" : i.Mnemonic == Mnemonic.Or ? "|" : "^";
                    sb.Append($"{{ {Ea(i)}{T} b = {Read(i, 1, size)}; {T} a = __atomic_fetch_{op}({p}, b, __ATOMIC_SEQ_CST); {T} r = a {c} b; FL_LOGIC({ST}, r); }}");
                    return;
                }
            case Mnemonic.Cmpxchg:
                {
                    var accReg = size switch { 1 => Register.AL, 2 => Register.AX, 4 => Register.EAX, _ => Register.RAX };
                    sb.Append($"{{ {Ea(i)}{T} e = {RegRead(accReg)}, a = e; {T} d = {Read(i, 1, size)}; bool ok = __atomic_compare_exchange_n({p}, &e, d, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); {T} r = a - e; FL_SUB({ST}, a, e, r); zf = ok; if (!ok) {{ {RegWrite(accReg, "e")} }} }}");
                    return;
                }
        }
        throw new NotSupportedException($"lock {i.Mnemonic}");
    }

    void EmitString(in Instruction i)
    {
        bool rep = i.HasRepPrefix || i.HasRepePrefix || i.HasRepnePrefix;
        string fn = i.Mnemonic switch
        {
            Mnemonic.Movsb => "rt_movs(c, 1", Mnemonic.Movsw => "rt_movs(c, 2", Mnemonic.Movsd => "rt_movs(c, 4", Mnemonic.Movsq => "rt_movs(c, 8",
            Mnemonic.Stosb => "rt_stos(c, 1", Mnemonic.Stosw => "rt_stos(c, 2", Mnemonic.Stosd => "rt_stos(c, 4", Mnemonic.Stosq => "rt_stos(c, 8",
            _ => "",
        };
        if (fn != "")
        {
            if (dfLocal) sb.Append($"if (df) {fn.Replace("rt_movs", "rt_movs_down").Replace("rt_stos", "rt_stos_down")}, {(rep ? 1 : 0)}); else {fn}, {(rep ? 1 : 0)});");
            else sb.Append($"{fn}, {(rep ? 1 : 0)});");
            return;
        }
        if (i.Mnemonic == Mnemonic.Cmpsd && i.HasRepePrefix)
        {
            string step = dfLocal ? "(df ? (uint64_t)-4 : 4)" : "4";
            string cnt = W == 4 ? "(uint32_t)c->rcx" : "c->rcx";
            sb.Append($"{{ if ({cnt} != 0) {{ uint32_t a, b; do {{ a = LD32(c->rsi); b = LD32(c->rdi); c->rsi += {step}; c->rdi += {step}; c->rcx--; }} " +
                      $"while (a == b && {cnt} != 0); uint32_t r = a - b; FL_SUB(int32_t, a, b, r); }} }}");
            return;
        }
        if (i.Mnemonic == Mnemonic.Cmpsb && i.HasRepePrefix)
        {
            sb.Append("{ uint8_t a = 0, b = 0; int any = rt_repe_cmpsb(c, &a, &b); if (any) { uint8_t r = a - b; FL_SUB(int8_t, a, b, r); } }");
            return;
        }
        if (i.Mnemonic == Mnemonic.Scasb && i.HasRepnePrefix)
        {
            sb.Append("{ uint8_t a = 0, b = 0; int any = rt_repne_scasb(c, &a, &b); if (any) { uint8_t r = a - b; FL_SUB(int8_t, a, b, r); } }");
            return;
        }
        throw new NotSupportedException($"{(rep ? "rep " : "")}{i.Mnemonic}");
    }

    // ── SSE ────────────────────────────────────────────────────────────────

    static int X(Register r)
    {
        if (!r.IsXMM()) throw new NotSupportedException($"expected xmm, got {r}");
        return r - Register.XMM0;
    }

    static bool IsMm(Register r) => r >= Register.MM0 && r <= Register.MM7;

    /// <summary>An xmm register, or an mm register: MMX code runs on the same lanes, half as many.</summary>
    static string V(Register r) =>
        r.IsXMM() ? $"c->xmm[{r - Register.XMM0}]" : IsMm(r) ? $"c->mmx[{r - Register.MM0}]" : throw new NotSupportedException($"expected xmm, got {r}");

    /// <summary>The bytes of the instruction's vector: 8 for MMX, else 16.</summary>
    static int VBytes(in Instruction i) => i.Op0Kind == OpKind.Register && IsMm(i.Op0Register) ? 8 : 16;

    /// <summary>A vector source operand (register or memory) as an Xmm value; a narrower memory operand fills the low lanes.</summary>
    string XSrc(in Instruction i, int op) => i.GetOpKind(op) == OpKind.Register ? V(i.GetOpRegister(op))
        : i.MemorySize.GetSize() switch { 8 => "LDQX(ea)", 4 => "LDDX(ea)", _ => "LDX(ea)" };

    string F32Src(in Instruction i, int op) => i.GetOpKind(op) == OpKind.Register ? $"c->xmm[{X(i.GetOpRegister(op))}].f32[0]" : "LDF(ea)";
    string F64Src(in Instruction i, int op) => i.GetOpKind(op) == OpKind.Register ? $"c->xmm[{X(i.GetOpRegister(op))}].f64[0]" : "LDD(ea)";

    void EmitSse(Instruction i)
    {
        string e = Ea(i);
        var op0 = i.Op0Register;
        string D() => V(op0);
        bool dReg = i.Op0Kind == OpKind.Register && i.Op0Register.IsXMM();
        bool dMm = i.Op0Kind == OpKind.Register && IsMm(i.Op0Register);
        int vb = VBytes(i);
        switch (i.Mnemonic)
        {
            case Mnemonic.Movaps: case Mnemonic.Movups: case Mnemonic.Movdqa: case Mnemonic.Movdqu: case Mnemonic.Movapd: case Mnemonic.Movupd:
                if (dReg) sb.Append($"{{ {e}{D()} = {XSrc(i, 1)}; }}");
                else sb.Append($"{{ {e}STX(ea, c->xmm[{X(i.Op1Register)}]); }}");
                return;
            case Mnemonic.Movss:
                if (!dReg) sb.Append($"{{ {e}STF(ea, c->xmm[{X(i.Op1Register)}].f32[0]); }}");
                else if (IsMem(i.Op1Kind)) sb.Append($"{{ {e}Xmm t = {{}}; t.f32[0] = LDF(ea); {D()} = t; }}");
                else sb.Append($"{D()}.u32[0] = c->xmm[{X(i.Op1Register)}].u32[0];");
                return;
            case Mnemonic.Movsd:
                if (!dReg) sb.Append($"{{ {e}STD(ea, c->xmm[{X(i.Op1Register)}].f64[0]); }}");
                else if (IsMem(i.Op1Kind)) sb.Append($"{{ {e}Xmm t = {{}}; t.f64[0] = LDD(ea); {D()} = t; }}");
                else sb.Append($"{D()}.u64[0] = c->xmm[{X(i.Op1Register)}].u64[0];");
                return;
            case Mnemonic.Movd:
                if (dReg || dMm) sb.Append($"{{ {e}Xmm t = {{}}; t.u32[0] = {Read(i, 1, 4)}; {D()} = t; }}");
                else sb.Append($"{{ {e}{Write(i, 0, 4, $"{V(i.Op1Register)}.u32[0]")} }}");
                return;
            case Mnemonic.Movq:
                if (dReg || dMm)
                {
                    string src = i.Op1Kind == OpKind.Register && (i.Op1Register.IsXMM() || IsMm(i.Op1Register)) ? $"{V(i.Op1Register)}.u64[0]" : Read(i, 1, 8);
                    sb.Append($"{{ {e}Xmm t = {{}}; t.u64[0] = {src}; {D()} = t; }}");
                }
                else sb.Append($"{{ {e}{Write(i, 0, 8, $"{V(i.Op1Register)}.u64[0]")} }}");
                return;
            case Mnemonic.Movntq: sb.Append($"{{ {e}ST64(ea, {V(i.Op1Register)}.u64[0]); }}"); return;
            case Mnemonic.Movntps: case Mnemonic.Movntpd: case Mnemonic.Movntdq:
                sb.Append($"{{ {e}STX(ea, c->xmm[{X(i.Op1Register)}]); }}");
                return;
            case Mnemonic.Movlps: case Mnemonic.Movlpd:
                if (dReg) sb.Append($"{{ {e}{D()}.u64[0] = LD64(ea); }}");
                else sb.Append($"{{ {e}ST64(ea, c->xmm[{X(i.Op1Register)}].u64[0]); }}");
                return;
            case Mnemonic.Movhps: case Mnemonic.Movhpd:
                if (dReg) sb.Append($"{{ {e}{D()}.u64[1] = LD64(ea); }}");
                else sb.Append($"{{ {e}ST64(ea, c->xmm[{X(i.Op1Register)}].u64[1]); }}");
                return;
            case Mnemonic.Movlhps: sb.Append($"{D()}.u64[1] = c->xmm[{X(i.Op1Register)}].u64[0];"); return;
            case Mnemonic.Movhlps: sb.Append($"{D()}.u64[0] = c->xmm[{X(i.Op1Register)}].u64[1];"); return;

            case Mnemonic.Addss: sb.Append($"{{ {e}{D()}.f32[0] = {D()}.f32[0] + {F32Src(i, 1)}; }}"); return;
            case Mnemonic.Subss: sb.Append($"{{ {e}{D()}.f32[0] = {D()}.f32[0] - {F32Src(i, 1)}; }}"); return;
            case Mnemonic.Mulss: sb.Append($"{{ {e}{D()}.f32[0] = {D()}.f32[0] * {F32Src(i, 1)}; }}"); return;
            case Mnemonic.Divss: sb.Append($"{{ {e}{D()}.f32[0] = {D()}.f32[0] / {F32Src(i, 1)}; }}"); return;
            case Mnemonic.Minss: sb.Append($"{{ {e}float a = {D()}.f32[0], b = {F32Src(i, 1)}; {D()}.f32[0] = a < b ? a : b; }}"); return;
            case Mnemonic.Maxss: sb.Append($"{{ {e}float a = {D()}.f32[0], b = {F32Src(i, 1)}; {D()}.f32[0] = a > b ? a : b; }}"); return;
            case Mnemonic.Sqrtss: sb.Append($"{{ {e}{D()}.f32[0] = __builtin_sqrtf({F32Src(i, 1)}); }}"); return;
            // The reciprocals, exactly (the processor's are 12-bit approximations).
            case Mnemonic.Rsqrtss: sb.Append($"{{ {e}{D()}.f32[0] = 1.0f / __builtin_sqrtf({F32Src(i, 1)}); }}"); return;
            case Mnemonic.Rcpss: sb.Append($"{{ {e}{D()}.f32[0] = 1.0f / {F32Src(i, 1)}; }}"); return;
            case Mnemonic.Rsqrtps: case Mnemonic.Rcpps: case Mnemonic.Sqrtps:
                {
                    string fn = i.Mnemonic switch
                    {
                        Mnemonic.Rsqrtps => "1.0f / __builtin_sqrtf(s.f32[k])", Mnemonic.Rcpps => "1.0f / s.f32[k]", _ => "__builtin_sqrtf(s.f32[k])",
                    };
                    sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; for (int k = 0; k < 4; k++) {D()}.f32[k] = {fn}; }}");
                    return;
                }
            case Mnemonic.Sqrtpd:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; for (int k = 0; k < 2; k++) {D()}.f64[k] = __builtin_sqrt(s.f64[k]); }}"); return;
            case Mnemonic.Addsd: sb.Append($"{{ {e}{D()}.f64[0] = {D()}.f64[0] + {F64Src(i, 1)}; }}"); return;
            case Mnemonic.Subsd: sb.Append($"{{ {e}{D()}.f64[0] = {D()}.f64[0] - {F64Src(i, 1)}; }}"); return;
            case Mnemonic.Mulsd: sb.Append($"{{ {e}{D()}.f64[0] = {D()}.f64[0] * {F64Src(i, 1)}; }}"); return;
            case Mnemonic.Divsd: sb.Append($"{{ {e}{D()}.f64[0] = {D()}.f64[0] / {F64Src(i, 1)}; }}"); return;
            case Mnemonic.Minsd: sb.Append($"{{ {e}double a = {D()}.f64[0], b = {F64Src(i, 1)}; {D()}.f64[0] = a < b ? a : b; }}"); return;
            case Mnemonic.Maxsd: sb.Append($"{{ {e}double a = {D()}.f64[0], b = {F64Src(i, 1)}; {D()}.f64[0] = a > b ? a : b; }}"); return;
            case Mnemonic.Sqrtsd: sb.Append($"{{ {e}{D()}.f64[0] = __builtin_sqrt({F64Src(i, 1)}); }}"); return;

            case Mnemonic.Addps: case Mnemonic.Subps: case Mnemonic.Mulps: case Mnemonic.Divps: case Mnemonic.Minps: case Mnemonic.Maxps:
                {
                    string op = i.Mnemonic switch
                    {
                        Mnemonic.Addps => "a + b", Mnemonic.Subps => "a - b", Mnemonic.Mulps => "a * b", Mnemonic.Divps => "a / b",
                        Mnemonic.Minps => "a < b ? a : b", _ => "a > b ? a : b",
                    };
                    sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; for (int k = 0; k < 4; k++) {{ float a = {D()}.f32[k], b = s.f32[k]; {D()}.f32[k] = {op}; }} }}");
                    return;
                }
            case Mnemonic.Addpd: case Mnemonic.Subpd: case Mnemonic.Mulpd: case Mnemonic.Divpd:
                {
                    string op = i.Mnemonic switch { Mnemonic.Addpd => "+", Mnemonic.Subpd => "-", Mnemonic.Mulpd => "*", _ => "/" };
                    sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; for (int k = 0; k < 2; k++) {D()}.f64[k] = {D()}.f64[k] {op} s.f64[k]; }}");
                    return;
                }

            case Mnemonic.Xorps: case Mnemonic.Xorpd: case Mnemonic.Pxor:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; {D()}.u64[0] ^= s.u64[0]; {D()}.u64[1] ^= s.u64[1]; }}"); return;
            case Mnemonic.Andps: case Mnemonic.Andpd: case Mnemonic.Pand:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; {D()}.u64[0] &= s.u64[0]; {D()}.u64[1] &= s.u64[1]; }}"); return;
            case Mnemonic.Orps: case Mnemonic.Orpd: case Mnemonic.Por:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; {D()}.u64[0] |= s.u64[0]; {D()}.u64[1] |= s.u64[1]; }}"); return;
            case Mnemonic.Andnps: case Mnemonic.Andnpd: case Mnemonic.Pandn:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; {D()}.u64[0] = ~{D()}.u64[0] & s.u64[0]; {D()}.u64[1] = ~{D()}.u64[1] & s.u64[1]; }}"); return;

            case Mnemonic.Ucomiss: case Mnemonic.Comiss:
                sb.Append($"{{ {e}float a = {D()}.f32[0], b = {F32Src(i, 1)}; FL_FCMP(a, b); }}"); return;
            case Mnemonic.Ucomisd: case Mnemonic.Comisd:
                sb.Append($"{{ {e}double a = {D()}.f64[0], b = {F64Src(i, 1)}; FL_FCMP(a, b); }}"); return;
            case Mnemonic.Cmpss:
                sb.Append($"{{ {e}float a = {D()}.f32[0], b = {F32Src(i, 1)}; {D()}.u32[0] = FCMP_PRED(a, b, {i.GetImmediate(2)}) ? 0xFFFFFFFFu : 0; }}"); return;
            case Mnemonic.Cmpsd:
                sb.Append($"{{ {e}double a = {D()}.f64[0], b = {F64Src(i, 1)}; {D()}.u64[0] = FCMP_PRED(a, b, {i.GetImmediate(2)}) ? ~0ull : 0; }}"); return;
            case Mnemonic.Cmpps:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; for (int k = 0; k < 4; k++) {D()}.u32[k] = FCMP_PRED({D()}.f32[k], s.f32[k], {i.GetImmediate(2)}) ? 0xFFFFFFFFu : 0; }}"); return;
            case Mnemonic.Cmppd:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; for (int k = 0; k < 2; k++) {D()}.u64[k] = FCMP_PRED({D()}.f64[k], s.f64[k], {i.GetImmediate(2)}) ? ~0ull : 0; }}"); return;

            case Mnemonic.Cvtsi2ss:
                {
                    int ss = OpSize(i, 1);
                    sb.Append($"{{ {e}{D()}.f32[0] = (float)({S(ss)}){Read(i, 1, ss)}; }}");
                    return;
                }
            case Mnemonic.Cvtsi2sd:
                {
                    int ss = OpSize(i, 1);
                    sb.Append($"{{ {e}{D()}.f64[0] = (double)({S(ss)}){Read(i, 1, ss)}; }}");
                    return;
                }
            case Mnemonic.Cvttss2si: case Mnemonic.Cvtss2si:
                {
                    int ds = OpSize(i, 0);
                    string fn = (i.Mnemonic == Mnemonic.Cvttss2si ? "cvtt" : "cvtr") + (ds == 8 ? "64" : "32");
                    sb.Append($"{{ {e}{Write(i, 0, ds, $"{fn}((double){F32Src(i, 1)})")} }}");
                    return;
                }
            case Mnemonic.Cvttsd2si: case Mnemonic.Cvtsd2si:
                {
                    int ds = OpSize(i, 0);
                    string fn = (i.Mnemonic == Mnemonic.Cvttsd2si ? "cvtt" : "cvtr") + (ds == 8 ? "64" : "32");
                    sb.Append($"{{ {e}{Write(i, 0, ds, $"{fn}({F64Src(i, 1)})")} }}");
                    return;
                }
            case Mnemonic.Cvtss2sd: sb.Append($"{{ {e}{D()}.f64[0] = (double){F32Src(i, 1)}; }}"); return;
            case Mnemonic.Cvtsd2ss: sb.Append($"{{ {e}{D()}.f32[0] = (float){F64Src(i, 1)}; }}"); return;
            case Mnemonic.Cvtps2pd:
                sb.Append(IsMem(i.Op1Kind)
                    ? $"{{ {e}float a = LDF(ea), b = LDF(ea + 4); {D()}.f64[0] = a; {D()}.f64[1] = b; }}"
                    : $"{{ Xmm s = c->xmm[{X(i.Op1Register)}]; {D()}.f64[0] = s.f32[0]; {D()}.f64[1] = s.f32[1]; }}");
                return;
            case Mnemonic.Cvtpd2ps:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; Xmm t = {{}}; t.f32[0] = (float)s.f64[0]; t.f32[1] = (float)s.f64[1]; {D()} = t; }}"); return;
            case Mnemonic.Cvtdq2pd:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; {D()}.f64[0] = (double)s.i32[0]; {D()}.f64[1] = (double)s.i32[1]; }}"); return;
            case Mnemonic.Cvtpi2ps:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; {D()}.f32[0] = (float)s.i32[0]; {D()}.f32[1] = (float)s.i32[1]; }}"); return;
            case Mnemonic.Cvtps2pi: case Mnemonic.Cvttps2pi:
                {
                    string fn = i.Mnemonic == Mnemonic.Cvttps2pi ? "cvtt32" : "cvtr32";
                    sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; Xmm t = {{}}; t.u32[0] = {fn}((double)s.f32[0]); t.u32[1] = {fn}((double)s.f32[1]); {D()} = t; }}");
                    return;
                }
            case Mnemonic.Cvtdq2ps:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; for (int k = 0; k < 4; k++) {D()}.f32[k] = (float)s.i32[k]; }}"); return;
            case Mnemonic.Cvtps2dq: case Mnemonic.Cvttps2dq:
                {
                    string fn = i.Mnemonic == Mnemonic.Cvttps2dq ? "cvtt32" : "cvtr32";
                    sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; for (int k = 0; k < 4; k++) {D()}.u32[k] = {fn}((double)s.f32[k]); }}");
                    return;
                }

            case Mnemonic.Unpcklps:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}, d = {D()}; Xmm t; t.u32[0] = d.u32[0]; t.u32[1] = s.u32[0]; t.u32[2] = d.u32[1]; t.u32[3] = s.u32[1]; {D()} = t; }}"); return;
            case Mnemonic.Unpckhps:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}, d = {D()}; Xmm t; t.u32[0] = d.u32[2]; t.u32[1] = s.u32[2]; t.u32[2] = d.u32[3]; t.u32[3] = s.u32[3]; {D()} = t; }}"); return;
            case Mnemonic.Unpcklpd: case Mnemonic.Punpcklqdq:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; {D()}.u64[1] = s.u64[0]; }}"); return;
            case Mnemonic.Unpckhpd: case Mnemonic.Punpckhqdq:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; {D()}.u64[0] = {D()}.u64[1]; {D()}.u64[1] = s.u64[1]; }}"); return;
            case Mnemonic.Shufps:
                {
                    ulong m = i.GetImmediate(2);
                    sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}, d = {D()}; Xmm t; t.u32[0] = d.u32[{m & 3}]; t.u32[1] = d.u32[{(m >> 2) & 3}]; t.u32[2] = s.u32[{(m >> 4) & 3}]; t.u32[3] = s.u32[{(m >> 6) & 3}]; {D()} = t; }}");
                    return;
                }
            case Mnemonic.Shufpd:
                {
                    ulong m = i.GetImmediate(2);
                    sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}, d = {D()}; Xmm t; t.u64[0] = d.u64[{m & 1}]; t.u64[1] = s.u64[{(m >> 1) & 1}]; {D()} = t; }}");
                    return;
                }
            case Mnemonic.Pshufd:
                {
                    ulong m = i.GetImmediate(2);
                    sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; Xmm t; t.u32[0] = s.u32[{m & 3}]; t.u32[1] = s.u32[{(m >> 2) & 3}]; t.u32[2] = s.u32[{(m >> 4) & 3}]; t.u32[3] = s.u32[{(m >> 6) & 3}]; {D()} = t; }}");
                    return;
                }
            case Mnemonic.Punpcklbw: case Mnemonic.Punpckhbw: case Mnemonic.Punpcklwd: case Mnemonic.Punpckhwd:
            case Mnemonic.Punpckldq: case Mnemonic.Punpckhdq:
                {
                    var (lane, half) = i.Mnemonic switch
                    {
                        Mnemonic.Punpcklbw => ("u8", 0), Mnemonic.Punpckhbw => ("u8", 1),
                        Mnemonic.Punpcklwd => ("u16", 0), Mnemonic.Punpckhwd => ("u16", 1),
                        Mnemonic.Punpckldq => ("u32", 0), _ => ("u32", 1),
                    };
                    int n = (lane == "u8" ? 16 : lane == "u16" ? 8 : 4) * vb / 16;
                    sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}, d = {D()}; Xmm t; for (int k = 0; k < {n / 2}; k++) {{ t.{lane}[2 * k] = d.{lane}[{half * n / 2} + k]; t.{lane}[2 * k + 1] = s.{lane}[{half * n / 2} + k]; }} {D()} = t; }}");
                    return;
                }
            case Mnemonic.Paddb: case Mnemonic.Paddw: case Mnemonic.Paddd: case Mnemonic.Paddq:
            case Mnemonic.Psubb: case Mnemonic.Psubw: case Mnemonic.Psubd: case Mnemonic.Psubq:
                {
                    string name = i.Mnemonic.ToString();
                    string lane = name[^1] switch { 'b' => "u8", 'w' => "u16", 'd' => "u32", _ => "u64" };
                    int n = lane switch { "u8" => 16, "u16" => 8, "u32" => 4, _ => 2 } * vb / 16;
                    string op = name.StartsWith("Padd") ? "+" : "-";
                    sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; for (int k = 0; k < {n}; k++) {D()}.{lane}[k] = {D()}.{lane}[k] {op} s.{lane}[k]; }}");
                    return;
                }
            case Mnemonic.Pcmpeqb: case Mnemonic.Pcmpeqw: case Mnemonic.Pcmpeqd:
            case Mnemonic.Pcmpgtb: case Mnemonic.Pcmpgtw: case Mnemonic.Pcmpgtd:
                {
                    string name = i.Mnemonic.ToString();
                    var (u, s, n) = name[^1] switch { 'b' => ("u8", "i8", 16), 'w' => ("u16", "i16", 8), _ => ("u32", "i32", 4) };
                    string cmp = name.StartsWith("Pcmpeq") ? $"{D()}.{u}[k] == s.{u}[k]" : $"{D()}.{s}[k] > s.{s}[k]";
                    sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; for (int k = 0; k < {n * vb / 16}; k++) {D()}.{u}[k] = ({cmp}) ? ~0 : 0; }}");
                    return;
                }
            case Mnemonic.Pmullw:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; for (int k = 0; k < {8 * vb / 16}; k++) {D()}.u16[k] = (uint16_t)((int32_t){D()}.i16[k] * s.i16[k]); }}"); return;
            case Mnemonic.Pmulhw:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; for (int k = 0; k < {8 * vb / 16}; k++) {D()}.u16[k] = (uint16_t)(((int32_t){D()}.i16[k] * s.i16[k]) >> 16); }}"); return;
            case Mnemonic.Pmulhuw:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; for (int k = 0; k < {8 * vb / 16}; k++) {D()}.u16[k] = (uint16_t)(((uint32_t){D()}.u16[k] * s.u16[k]) >> 16); }}"); return;
            case Mnemonic.Paddsb: case Mnemonic.Paddsw: case Mnemonic.Paddusb: case Mnemonic.Paddusw:
            case Mnemonic.Psubsb: case Mnemonic.Psubsw: case Mnemonic.Psubusb: case Mnemonic.Psubusw:
                {
                    string name = i.Mnemonic.ToString();
                    bool uns = name.Contains("us"), w = name[^1] == 'w';
                    string lane = uns ? (w ? "u16" : "u8") : (w ? "i16" : "i8");
                    string sat = uns ? (w ? "SATU16" : "SATU8") : (w ? "SATI16" : "SATI8");
                    string op = name.StartsWith("Padd") ? "+" : "-";
                    sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; for (int k = 0; k < {(w ? 8 : 16) * vb / 16}; k++) {D()}.{lane}[k] = {sat}((int32_t){D()}.{lane}[k] {op} (int32_t)s.{lane}[k]); }}");
                    return;
                }
            case Mnemonic.Pmaxsw: case Mnemonic.Pminsw:
                {
                    string op = i.Mnemonic == Mnemonic.Pmaxsw ? ">" : "<";
                    sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; for (int k = 0; k < {8 * vb / 16}; k++) {{ int16_t a = {D()}.i16[k], b = s.i16[k]; {D()}.i16[k] = a {op} b ? a : b; }} }}");
                    return;
                }
            case Mnemonic.Pmuludq:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}; Xmm d = {D()}; {D()}.u64[0] = (uint64_t)d.u32[0] * s.u32[0]; {D()}.u64[1] = (uint64_t)d.u32[2] * s.u32[2]; }}"); return;
            case Mnemonic.Packuswb:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}, d = {D()}; Xmm t; for (int k = 0; k < {8 * vb / 16}; k++) {{ t.u8[k] = SATU8(d.i16[k]); t.u8[{8 * vb / 16} + k] = SATU8(s.i16[k]); }} {D()} = t; }}"); return;
            case Mnemonic.Packsswb:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}, d = {D()}; Xmm t; for (int k = 0; k < {8 * vb / 16}; k++) {{ t.i8[k] = SATI8(d.i16[k]); t.i8[{8 * vb / 16} + k] = SATI8(s.i16[k]); }} {D()} = t; }}"); return;
            case Mnemonic.Packssdw:
                sb.Append($"{{ {e}Xmm s = {XSrc(i, 1)}, d = {D()}; Xmm t; for (int k = 0; k < {4 * vb / 16}; k++) {{ t.i16[k] = SATI16(d.i32[k]); t.i16[{4 * vb / 16} + k] = SATI16(s.i32[k]); }} {D()} = t; }}"); return;
            case Mnemonic.Psllw: case Mnemonic.Pslld: case Mnemonic.Psllq: case Mnemonic.Psrlw: case Mnemonic.Psrld: case Mnemonic.Psrlq:
            case Mnemonic.Psraw: case Mnemonic.Psrad:
                {
                    string name = i.Mnemonic.ToString();
                    var (u, s, n, bits) = name[^1] switch { 'w' => ("u16", "i16", 8, 16), 'd' => ("u32", "i32", 4, 32), _ => ("u64", "i64", 2, 64) };
                    n = n * vb / 16;
                    string cnt = IsImm(i.Op1Kind) ? $"{i.GetImmediate(1)}ull" : $"{XSrc(i, 1)}.u64[0]";
                    string body = name.StartsWith("Psll") ? $"{D()}.{u}[k] = n >= {bits} ? 0 : {D()}.{u}[k] << n;"
                        : name.StartsWith("Psrl") ? $"{D()}.{u}[k] = n >= {bits} ? 0 : {D()}.{u}[k] >> n;"
                        : $"{D()}.{s}[k] = {D()}.{s}[k] >> (n >= {bits} ? {bits - 1} : n);";
                    sb.Append($"{{ {e}uint64_t n = {cnt}; for (int k = 0; k < {n}; k++) {body} }}");
                    return;
                }
            case Mnemonic.Psrldq: case Mnemonic.Pslldq:
                {
                    int n = (int)i.GetImmediate(1);
                    string body = i.Mnemonic == Mnemonic.Psrldq
                        ? $"for (int k = 0; k < 16; k++) t.u8[k] = k + {n} < 16 ? d.u8[k + {n}] : 0;"
                        : $"for (int k = 0; k < 16; k++) t.u8[k] = k >= {n} ? d.u8[k - {n}] : 0;";
                    sb.Append($"{{ Xmm d = {D()}, t; {body} {D()} = t; }}");
                    return;
                }
            case Mnemonic.Pextrw:
                sb.Append($"{RegWrite(i.Op0Register, $"c->xmm[{X(i.Op1Register)}].u16[{i.GetImmediate(2) & 7}]")}"); return;
            case Mnemonic.Pinsrw:
                {
                    string src = IsMem(i.Op1Kind) ? "LD16(ea)" : $"(uint16_t){Field(i.Op1Register.GetFullRegister())}";
                    sb.Append($"{{ {e}{D()}.u16[{i.GetImmediate(2) & 7}] = {src}; }}");
                    return;
                }
            case Mnemonic.Movmskps:
                sb.Append(RegWrite(i.Op0Register, $"((c->xmm[{X(i.Op1Register)}].u32[0] >> 31) | ((c->xmm[{X(i.Op1Register)}].u32[1] >> 31) << 1) | ((c->xmm[{X(i.Op1Register)}].u32[2] >> 31) << 2) | ((c->xmm[{X(i.Op1Register)}].u32[3] >> 31) << 3))"));
                return;
            case Mnemonic.Movmskpd:
                sb.Append(RegWrite(i.Op0Register, $"((c->xmm[{X(i.Op1Register)}].u64[0] >> 63) | ((c->xmm[{X(i.Op1Register)}].u64[1] >> 63) << 1))"));
                return;
            case Mnemonic.Pmovmskb:
                sb.Append($"{{ uint32_t m = 0; for (int k = 0; k < 16; k++) m |= (uint32_t)(c->xmm[{X(i.Op1Register)}].u8[k] >> 7) << k; {RegWrite(i.Op0Register, "m")} }}");
                return;
            case Mnemonic.Ldmxcsr: sb.Append($"{{ {e}c->mxcsr = LD32(ea); }}"); return;
            case Mnemonic.Stmxcsr: sb.Append($"{{ {e}ST32(ea, c->mxcsr); }}"); return;
        }
        throw new NotSupportedException(i.Mnemonic.ToString());
    }

    // ── x87 ────────────────────────────────────────────────────────────────
    // On host doubles: long-double library code, and a 32-bit program's float
    // returns, conversions, compares (fcom + fnstsw) and transcendentals.

    static int StIndex(Register r) => r - Register.ST0;

    const string StoreEnv = "ST32(ea, c->fcw); ST32(ea + 4, x87_sw(c)); ST32(ea + 8, 0); ST32(ea + 12, 0); ST32(ea + 16, 0); ST32(ea + 20, 0); ST32(ea + 24, 0);";
    const string LoadEnv = "c->fcw = LD16(ea); { uint16_t sw = LD16(ea + 4); c->fsw = (uint16_t)(sw & ~0x3800); c->ftop = (sw >> 11) & 7; }";

    void EmitX87(in Instruction i)
    {
        string e = Ea(i);
        switch (i.Mnemonic)
        {
            case Mnemonic.Fld:
                if (IsMem(i.Op0Kind))
                {
                    string v = i.MemorySize.GetSize() switch { 4 => "(double)LDF(ea)", 8 => "LDD(ea)", 10 => "rt_ld80(ea)", _ => throw new NotSupportedException("fld size") };
                    sb.Append($"{{ {e}x87_push(c, {v}); }}");
                }
                else sb.Append($"x87_push(c, X87(c, {StIndex(i.Op0Register)}));");
                return;
            case Mnemonic.Fild:
                {
                    int size = i.MemorySize.GetSize();
                    sb.Append($"{{ {e}x87_push(c, (double)({S(size)})LD{size * 8}(ea)); }}");
                    return;
                }
            case Mnemonic.Fldz: sb.Append("x87_push(c, 0.0);"); return;
            case Mnemonic.Fld1: sb.Append("x87_push(c, 1.0);"); return;
            case Mnemonic.Fst: case Mnemonic.Fstp:
                {
                    string pop = i.Mnemonic == Mnemonic.Fstp ? " x87_pop(c);" : "";
                    if (IsMem(i.Op0Kind))
                    {
                        string st = i.MemorySize.GetSize() switch { 4 => "STF(ea, (float)X87(c, 0));", 8 => "STD(ea, X87(c, 0));", 10 => "rt_st80(ea, X87(c, 0));", _ => throw new NotSupportedException("fst size") };
                        sb.Append($"{{ {e}{st}{pop} }}");
                    }
                    else sb.Append($"{{ X87(c, {StIndex(i.Op0Register)}) = X87(c, 0);{pop} }}");
                    return;
                }
            case Mnemonic.Fistp: case Mnemonic.Fist: case Mnemonic.Fisttp:
                {
                    int size = i.MemorySize.GetSize();
                    string conv = i.Mnemonic == Mnemonic.Fisttp ? "x87_trunc" : "x87_round";
                    string pop = i.Mnemonic == Mnemonic.Fist ? "" : " x87_pop(c);";
                    sb.Append($"{{ {e}ST{size * 8}(ea, ({U(size)}){conv}(c, X87(c, 0), {size}));{pop} }}");
                    return;
                }
            case Mnemonic.Fxch:
                {
                    int k = i.OpCount > 0 ? StIndex(i.GetOpRegister(i.OpCount - 1)) : 1;
                    if (k == 0 && i.OpCount > 1) k = StIndex(i.Op1Register);
                    sb.Append($"{{ double t = X87(c, 0); X87(c, 0) = X87(c, {k}); X87(c, {k}) = t; }}");
                    return;
                }
            case Mnemonic.Fucomi: case Mnemonic.Fucomip: case Mnemonic.Fcomi: case Mnemonic.Fcomip:
                {
                    int k = StIndex(i.Op1Register);
                    string pop = i.Mnemonic is Mnemonic.Fucomip or Mnemonic.Fcomip ? " x87_pop(c);" : "";
                    sb.Append($"{{ double a = X87(c, 0), b = X87(c, {k}); FL_FCMP(a, b);{pop} }}");
                    return;
                }
            case Mnemonic.Fstpnce:
                sb.Append($"{{ X87(c, {StIndex(i.Op0Register)}) = X87(c, 0); x87_pop(c); }}");
                return;
            case Mnemonic.Fnstsw: case Mnemonic.Fstsw:
                if (i.Op0Kind == OpKind.Register) sb.Append("c->rax = (c->rax & ~0xFFFFull) | x87_sw(c);");
                else sb.Append($"{{ {e}ST16(ea, x87_sw(c)); }}");
                return;
            case Mnemonic.Fcom: case Mnemonic.Fcomp: case Mnemonic.Fcompp: case Mnemonic.Fucom: case Mnemonic.Fucomp:
            case Mnemonic.Fucompp: case Mnemonic.Ficom: case Mnemonic.Ficomp: case Mnemonic.Ftst:
                {
                    string src;
                    if (i.Mnemonic == Mnemonic.Ftst) src = "0.0";
                    else if (HasMem(i))
                    {
                        int size = i.MemorySize.GetSize();
                        src = i.Mnemonic is Mnemonic.Ficom or Mnemonic.Ficomp ? $"(double)({S(size)})LD{size * 8}(ea)"
                            : size == 4 ? "(double)LDF(ea)" : "LDD(ea)";
                    }
                    else src = $"X87(c, {(i.OpCount >= 2 ? StIndex(i.Op1Register) : i.OpCount == 1 ? StIndex(i.Op0Register) : 1)})";
                    string pops = i.Mnemonic is Mnemonic.Fcompp or Mnemonic.Fucompp ? " x87_pop(c); x87_pop(c);"
                        : i.Mnemonic is Mnemonic.Fcomp or Mnemonic.Fucomp or Mnemonic.Ficomp ? " x87_pop(c);" : "";
                    sb.Append($"{{ {e}x87_cc(c, X87(c, 0), {src});{pops} }}");
                    return;
                }
            case Mnemonic.Fxam: sb.Append("x87_xam(c, X87(c, 0));"); return;
            case Mnemonic.Fsqrt: sb.Append("X87(c, 0) = __builtin_sqrt(X87(c, 0));"); return;
            case Mnemonic.Fsin: sb.Append("{ X87(c, 0) = __builtin_sin(X87(c, 0)); c->fsw &= ~0x0400; }"); return;
            case Mnemonic.Fcos: sb.Append("{ X87(c, 0) = __builtin_cos(X87(c, 0)); c->fsw &= ~0x0400; }"); return;
            case Mnemonic.Fsincos: sb.Append("{ double v = X87(c, 0); X87(c, 0) = __builtin_sin(v); x87_push(c, __builtin_cos(v)); c->fsw &= ~0x0400; }"); return;
            case Mnemonic.Fptan: sb.Append("{ X87(c, 0) = __builtin_tan(X87(c, 0)); x87_push(c, 1.0); c->fsw &= ~0x0400; }"); return;
            case Mnemonic.Fpatan: sb.Append("{ double x = X87(c, 0), y = X87(c, 1); x87_pop(c); X87(c, 0) = __builtin_atan2(y, x); }"); return;
            case Mnemonic.Fyl2x: sb.Append("{ double x = X87(c, 0), y = X87(c, 1); x87_pop(c); X87(c, 0) = y * __builtin_log2(x); }"); return;
            case Mnemonic.Fyl2xp1: sb.Append("{ double x = X87(c, 0), y = X87(c, 1); x87_pop(c); X87(c, 0) = y * (__builtin_log1p(x) / 0.6931471805599453); }"); return;
            case Mnemonic.F2xm1: sb.Append("X87(c, 0) = __builtin_exp2(X87(c, 0)) - 1.0;"); return;
            case Mnemonic.Fscale:
                sb.Append("{ double s = __builtin_trunc(X87(c, 1)); X87(c, 0) = __builtin_ldexp(X87(c, 0), s > 65536 ? 65536 : s < -65536 ? -65536 : (int)s); }");
                return;
            case Mnemonic.Frndint: sb.Append("X87(c, 0) = x87_rndint(c, X87(c, 0));"); return;
            case Mnemonic.Fprem: sb.Append("x87_prem(c, 0);"); return;
            case Mnemonic.Fprem1: sb.Append("x87_prem(c, 1);"); return;
            case Mnemonic.Fldpi: sb.Append("x87_push(c, 3.141592653589793);"); return;
            case Mnemonic.Fldl2e: sb.Append("x87_push(c, 1.4426950408889634);"); return;
            case Mnemonic.Fldl2t: sb.Append("x87_push(c, 3.3219280948873622);"); return;
            case Mnemonic.Fldln2: sb.Append("x87_push(c, 0.6931471805599453);"); return;
            case Mnemonic.Fldlg2: sb.Append("x87_push(c, 0.30102999566398120);"); return;
            case Mnemonic.Fiadd: case Mnemonic.Fisub: case Mnemonic.Fisubr: case Mnemonic.Fimul: case Mnemonic.Fidiv: case Mnemonic.Fidivr:
                {
                    int size = i.MemorySize.GetSize();
                    string v = $"(double)({S(size)})LD{size * 8}(ea)";
                    string expr = i.Mnemonic switch
                    {
                        Mnemonic.Fiadd => $"X87(c, 0) + {v}", Mnemonic.Fisub => $"X87(c, 0) - {v}", Mnemonic.Fisubr => $"{v} - X87(c, 0)",
                        Mnemonic.Fimul => $"X87(c, 0) * {v}", Mnemonic.Fidiv => $"X87(c, 0) / {v}", _ => $"{v} / X87(c, 0)",
                    };
                    sb.Append($"{{ {e}X87(c, 0) = {expr}; }}");
                    return;
                }
            case Mnemonic.Fnclex: case Mnemonic.Fclex: sb.Append("c->fsw &= 0x7f00;"); return;
            case Mnemonic.Fninit: case Mnemonic.Finit: sb.Append("{ c->fcw = 0x037f; c->fsw = 0; c->ftop = 0; }"); return;
            // The 32-bit protected-mode environment (28 bytes); storing it masks every exception.
            case Mnemonic.Fnstenv: case Mnemonic.Fstenv:
                sb.Append($"{{ {e}{StoreEnv} c->fcw |= 0x3f; }}");
                return;
            case Mnemonic.Fldenv:
                sb.Append($"{{ {e}{LoadEnv} }}");
                return;
            case Mnemonic.Fnsave: case Mnemonic.Fsave:
                sb.Append($"{{ {e}{StoreEnv} for (int k = 0; k < 8; k++) rt_st80(ea + 28 + 10 * k, X87(c, k)); c->fcw = 0x037f; c->fsw = 0; c->ftop = 0; }}");
                return;
            case Mnemonic.Frstor:
                sb.Append($"{{ {e}{LoadEnv} for (int k = 0; k < 8; k++) X87(c, k) = rt_ld80(ea + 28 + 10 * k); }}");
                return;
            case Mnemonic.Fcmovb: case Mnemonic.Fcmove: case Mnemonic.Fcmovbe: case Mnemonic.Fcmovu:
            case Mnemonic.Fcmovnb: case Mnemonic.Fcmovne: case Mnemonic.Fcmovnbe: case Mnemonic.Fcmovnu:
                {
                    string cond = i.Mnemonic switch
                    {
                        Mnemonic.Fcmovb => "cf", Mnemonic.Fcmove => "zf", Mnemonic.Fcmovbe => "(cf|zf)", Mnemonic.Fcmovu => "pf",
                        Mnemonic.Fcmovnb => "!cf", Mnemonic.Fcmovne => "!zf", Mnemonic.Fcmovnbe => "!(cf|zf)", _ => "!pf",
                    };
                    sb.Append($"if ({cond}) X87(c, 0) = X87(c, {StIndex(i.Op1Register)});");
                    return;
                }
            case Mnemonic.Fchs: sb.Append("X87(c, 0) = -X87(c, 0);"); return;
            case Mnemonic.Fabs: sb.Append("X87(c, 0) = __builtin_fabs(X87(c, 0));"); return;
            case Mnemonic.Fnstcw: sb.Append($"{{ {e}ST16(ea, c->fcw); }}"); return;
            case Mnemonic.Fldcw: sb.Append($"{{ {e}c->fcw = LD16(ea); }}"); return;
            case Mnemonic.Fadd: case Mnemonic.Faddp: case Mnemonic.Fsub: case Mnemonic.Fsubp: case Mnemonic.Fsubr: case Mnemonic.Fsubrp:
            case Mnemonic.Fmul: case Mnemonic.Fmulp: case Mnemonic.Fdiv: case Mnemonic.Fdivp: case Mnemonic.Fdivr: case Mnemonic.Fdivrp:
                {
                    string name = i.Mnemonic.ToString();
                    bool pop = name.EndsWith('p');
                    string baseOp = pop ? name[..^1] : name;
                    bool rev = baseOp.EndsWith('r');
                    if (rev) baseOp = baseOp[..^1];
                    string op = baseOp switch { "Fadd" => "+", "Fsub" => "-", "Fmul" => "*", _ => "/" };
                    string dst, src;
                    if (i.OpCount == 1 && IsMem(i.Op0Kind))
                    {
                        dst = "X87(c, 0)";
                        src = i.MemorySize.GetSize() == 4 ? "(double)LDF(ea)" : "LDD(ea)";
                    }
                    else if (i.OpCount == 2)
                    {
                        dst = $"X87(c, {StIndex(i.Op0Register)})";
                        src = $"X87(c, {StIndex(i.Op1Register)})";
                    }
                    else if (i.OpCount == 0)
                    {
                        dst = "X87(c, 1)";
                        src = "X87(c, 0)";
                    }
                    else throw new NotSupportedException($"{name} form");
                    string expr = rev ? $"{src} {op} {dst}" : $"{dst} {op} {src}";
                    sb.Append($"{{ {e}{dst} = {expr};{(pop ? " x87_pop(c);" : "")} }}");
                    return;
                }
        }
        throw new NotSupportedException(i.Mnemonic.ToString());
    }
}
