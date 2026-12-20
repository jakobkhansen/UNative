// Exception-handling tables: the FDEs in .eh_frame (one per function the
// compiler gave unwind information) and, through their LSDA pointers, the
// call-site tables in .gcc_except_table that name every landing pad.
//
// The lifter needs both: FDEs find functions a symbol table may not name,
// and landing pads are places execution resumes at when an exception
// unwinds into a function, so they have to be labels in its body.

namespace X86Recomp;

static class Eh
{
    const byte DW_EH_PE_omit = 0xff;

    sealed class Reader
    {
        readonly ElfFile elf;
        public ulong Va;
        readonly ElfSection sec;

        public Reader(ElfFile elf, ulong va)
        {
            this.elf = elf;
            Va = va;
            sec = elf.SectionAt(va) ?? throw new InvalidDataException($"0x{va:x} is not in a section");
        }

        int Off(ulong va) => (int)(sec.Offset + (va - sec.Addr));

        public byte U8() => elf.Data[Off(Va++)];
        public ushort U16() { var v = elf.U16(Off(Va)); Va += 2; return v; }
        public uint U32() { var v = elf.U32(Off(Va)); Va += 4; return v; }
        public ulong U64() { var v = elf.U64(Off(Va)); Va += 8; return v; }

        public ulong Uleb()
        {
            ulong r = 0; int shift = 0;
            while (true)
            {
                byte b = U8();
                r |= (ulong)(b & 0x7f) << shift;
                shift += 7;
                if ((b & 0x80) == 0) return r;
            }
        }

        public long Sleb()
        {
            long r = 0; int shift = 0; byte b;
            do
            {
                b = U8();
                r |= (long)(b & 0x7f) << shift;
                shift += 7;
            } while ((b & 0x80) != 0);
            if (shift < 64 && (b & 0x40) != 0) r |= -1L << shift;
            return r;
        }

        public string CStr()
        {
            var sb = new System.Text.StringBuilder();
            byte b;
            while ((b = U8()) != 0) sb.Append((char)b);
            return sb.ToString();
        }

        /// <summary>A pointer in DWARF EH encoding [enc]. Data/text-relative encodings are not used by GCC on x86-64 executables.</summary>
        public ulong Pointer(byte enc, ulong funcStart = 0)
        {
            if (enc == DW_EH_PE_omit) return 0;
            ulong at = Va;
            ulong v = (enc & 0x0f) switch
            {
                0x00 => U64(),
                0x01 => Uleb(),
                0x02 => U16(),
                0x03 => U32(),
                0x04 => U64(),
                0x09 => (ulong)Sleb(),
                0x0a => (ulong)(long)(short)U16(),
                0x0b => (ulong)(long)(int)U32(),
                0x0c => U64(),
                _ => throw new InvalidDataException($"unsupported pointer encoding 0x{enc:x2}"),
            };
            switch (enc & 0x70)
            {
                case 0x00: break;
                case 0x10: v += at; break;               // pcrel
                case 0x40: v += funcStart; break;        // funcrel
                default: throw new InvalidDataException($"unsupported pointer application 0x{enc:x2}");
            }
            if ((enc & 0x80) != 0)
            {
                if (!elf.TryReadU64(v, out v)) throw new InvalidDataException("indirect EH pointer outside the image");
            }
            return v;
        }
    }

    sealed class Cie
    {
        public byte FdeEnc = 0x00;
        public byte LsdaEnc = DW_EH_PE_omit;
        public bool HasAug;
    }

    public static void ReadFdes(ElfFile elf, List<(ulong Start, ulong End, ulong Lsda)> into)
    {
        var sec = elf.Section(".eh_frame");
        if (sec == null) return;
        var cies = new Dictionary<ulong, Cie>();
        ulong va = sec.Addr, end = sec.Addr + sec.Size;
        while (va + 4 <= end)
        {
            var r = new Reader(elf, va);
            ulong len = r.U32();
            if (len == 0) break;
            if (len == 0xffffffff) len = r.U64();
            ulong body = r.Va;
            ulong next = body + len;
            ulong idAt = r.Va;
            uint id = r.U32();
            if (id == 0)
            {
                cies[va] = ParseCie(r);
            }
            else
            {
                ulong cieAt = idAt - id;
                if (!cies.TryGetValue(cieAt, out var cie))
                {
                    var cr = new Reader(elf, cieAt);
                    ulong clen = cr.U32();
                    if (clen == 0xffffffff) cr.U64();
                    cr.U32();
                    cie = ParseCie(cr);
                    cies[cieAt] = cie;
                }
                ulong start = r.Pointer(cie.FdeEnc);
                ulong range = r.Pointer((byte)(cie.FdeEnc & 0x0f));
                ulong lsda = 0;
                if (cie.HasAug)
                {
                    ulong augLen = r.Uleb();
                    ulong augEnd = r.Va + augLen;
                    if (cie.LsdaEnc != DW_EH_PE_omit) lsda = r.Pointer(cie.LsdaEnc);
                    r.Va = augEnd;
                }
                if (start != 0) into.Add((start, start + range, lsda));
            }
            va = next;
        }
    }

    static Cie ParseCie(Reader r)
    {
        var cie = new Cie();
        byte version = r.U8();
        string aug = r.CStr();
        if (aug.Contains("eh")) r.U64();
        r.Uleb();          // code alignment
        r.Sleb();          // data alignment
        if (version == 1) r.U8(); else r.Uleb(); // return address register
        if (aug.StartsWith('z'))
        {
            cie.HasAug = true;
            ulong augLen = r.Uleb();
            ulong augEnd = r.Va + augLen;
            foreach (char ch in aug.Skip(1))
            {
                switch (ch)
                {
                    case 'R': cie.FdeEnc = r.U8(); break;
                    case 'L': cie.LsdaEnc = r.U8(); break;
                    case 'P': { byte enc = r.U8(); r.Pointer((byte)(enc & 0x7f)); break; }
                    case 'S': break;
                    default: r.Va = augEnd; goto done;
                }
            }
            done:
            r.Va = augEnd;
        }
        return cie;
    }

    /// <summary>Every landing pad named by a function's LSDA call-site table.</summary>
    public static List<ulong> LandingPads(ElfFile elf, ulong lsda, ulong funcStart)
    {
        var pads = new List<ulong>();
        var r = new Reader(elf, lsda);
        byte lpStartEnc = r.U8();
        ulong lpStart = lpStartEnc == DW_EH_PE_omit ? funcStart : r.Pointer(lpStartEnc, funcStart);
        byte ttypeEnc = r.U8();
        if (ttypeEnc != DW_EH_PE_omit) r.Uleb();
        byte csEnc = r.U8();
        ulong csLen = r.Uleb();
        ulong csEnd = r.Va + csLen;
        while (r.Va < csEnd)
        {
            r.Pointer((byte)(csEnc & 0x0f)); // start
            r.Pointer((byte)(csEnc & 0x0f)); // length
            ulong lp = r.Pointer((byte)(csEnc & 0x0f));
            r.Uleb();                        // action
            if (lp != 0) pads.Add(lpStart + lp);
        }
        return pads;
    }
}
