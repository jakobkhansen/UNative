// A minimal ELF64 little-endian reader: what the lifter needs and no more.
//
// Program headers (to know what the loader maps), section headers (code,
// PLT, symbol tables), the static and dynamic symbol tables, and the PLT
// relocations that name each import.

using System.Buffers.Binary;
using System.Text;

namespace X64Recomp;

sealed class ElfSection
{
    public required string Name;
    public uint Type;
    public ulong Flags;
    public ulong Addr;
    public ulong Offset;
    public ulong Size;
    public uint Link;
    public uint Info;
    public ulong EntSize;

    public bool IsAlloc => (Flags & 0x2) != 0;
    public bool IsExec => (Flags & 0x4) != 0;
    public bool IsWrite => (Flags & 0x1) != 0;
    public bool HasBits => Type != 8; // SHT_NOBITS
}

sealed class ElfSegment
{
    public uint Type;
    public uint Flags;
    public ulong Offset;
    public ulong VAddr;
    public ulong FileSize;
    public ulong MemSize;
    public ulong Align;
}

sealed class ElfSymbol
{
    public required string Name;
    public ulong Value;
    public ulong Size;
    public byte Type;   // STT_*
    public byte Bind;   // STB_*
    public ushort Shndx;

    public bool IsFunc => Type == 2;
    public bool IsObject => Type == 1;
}

sealed class ElfFile
{
    public readonly byte[] Data;
    public readonly ushort Type;
    public readonly ushort Machine;
    public readonly ulong Entry;
    public readonly List<ElfSection> Sections = new();
    public readonly List<ElfSegment> Segments = new();
    public readonly List<ElfSymbol> Symbols = new();
    public readonly List<ElfSymbol> DynSymbols = new();
    /// <summary>PLT relocations in table order: (GOT slot address, symbol name).</summary>
    public readonly List<(ulong Got, string Name)> PltRelocs = new();
    /// <summary>Other dynamic relocations: (address, type, symbol name).</summary>
    public readonly List<(ulong Addr, uint Type, string Name)> DynRelocs = new();
    public readonly List<string> Needed = new();

    public const ushort ET_EXEC = 2;
    public const ushort EM_X86_64 = 62;

    public ElfFile(string path)
    {
        Data = File.ReadAllBytes(path);
        if (Data.Length < 64 || Data[0] != 0x7f || Data[1] != 'E' || Data[2] != 'L' || Data[3] != 'F')
            throw new InvalidDataException($"{path}: not an ELF file");
        if (Data[4] != 2 || Data[5] != 1) throw new InvalidDataException($"{path}: not ELF64 little-endian");
        Type = U16(16);
        Machine = U16(18);
        Entry = U64(24);
        ulong phoff = U64(32), shoff = U64(40);
        ushort phentsize = U16(54), phnum = U16(56), shentsize = U16(58), shnum = U16(60), shstrndx = U16(62);

        for (int i = 0; i < phnum; i++)
        {
            int o = (int)(phoff + (ulong)(i * phentsize));
            Segments.Add(new ElfSegment
            {
                Type = U32(o), Flags = U32(o + 4), Offset = U64(o + 8), VAddr = U64(o + 16),
                FileSize = U64(o + 32), MemSize = U64(o + 40), Align = U64(o + 48),
            });
        }

        var raw = new List<(uint name, ElfSection s)>();
        for (int i = 0; i < shnum; i++)
        {
            int o = (int)(shoff + (ulong)(i * shentsize));
            raw.Add((U32(o), new ElfSection
            {
                Name = "", Type = U32(o + 4), Flags = U64(o + 8), Addr = U64(o + 16), Offset = U64(o + 24),
                Size = U64(o + 32), Link = U32(o + 40), Info = U32(o + 44), EntSize = U64(o + 56),
            }));
        }
        var shstr = raw[shstrndx].s;
        foreach (var (name, s) in raw)
        {
            s.Name = CStr((int)(shstr.Offset + name));
            Sections.Add(s);
        }

        ReadSymbols(".symtab", Symbols);
        ReadSymbols(".dynsym", DynSymbols);
        ReadRelocs();
        ReadNeeded();
    }

    public ElfSection? Section(string name) => Sections.FirstOrDefault(s => s.Name == name);

    void ReadSymbols(string secName, List<ElfSymbol> into)
    {
        var sec = Section(secName);
        if (sec == null) return;
        var strtab = Sections[(int)sec.Link];
        int n = (int)(sec.Size / 24);
        for (int i = 0; i < n; i++)
        {
            int o = (int)sec.Offset + i * 24;
            byte info = Data[o + 4];
            into.Add(new ElfSymbol
            {
                Name = CStr((int)(strtab.Offset + U32(o))),
                Type = (byte)(info & 0xf), Bind = (byte)(info >> 4),
                Shndx = U16(o + 6), Value = U64(o + 8), Size = U64(o + 16),
            });
        }
    }

    void ReadRelocs()
    {
        foreach (var sec in Sections.Where(s => s.Type == 4)) // SHT_RELA
        {
            var symtab = Sections[(int)sec.Link];
            var syms = symtab.Name == ".dynsym" ? DynSymbols : Symbols;
            int n = (int)(sec.Size / 24);
            for (int i = 0; i < n; i++)
            {
                int o = (int)sec.Offset + i * 24;
                ulong off = U64(o), info = U64(o + 8);
                uint type = (uint)(info & 0xffffffff);
                int sym = (int)(info >> 32);
                string name = sym < syms.Count ? syms[sym].Name : "";
                if (sec.Name == ".rela.plt") PltRelocs.Add((off, name));
                else DynRelocs.Add((off, type, name));
            }
        }
    }

    void ReadNeeded()
    {
        var dyn = Section(".dynamic");
        var dynstr = Section(".dynstr");
        if (dyn == null || dynstr == null) return;
        for (ulong o = dyn.Offset; o + 16 <= dyn.Offset + dyn.Size; o += 16)
        {
            long tag = (long)U64((int)o);
            if (tag == 0) break;
            if (tag == 1) Needed.Add(CStr((int)(dynstr.Offset + U64((int)o + 8))));
        }
    }

    /// <summary>The section holding [va], with file bytes, or null.</summary>
    public ElfSection? SectionAt(ulong va) =>
        Sections.FirstOrDefault(s => s.IsAlloc && va >= s.Addr && va < s.Addr + s.Size);

    public bool TryReadU64(ulong va, out ulong value)
    {
        value = 0;
        var s = SectionAt(va);
        if (s == null || !s.HasBits || va + 8 > s.Addr + s.Size) return false;
        value = U64((int)(s.Offset + (va - s.Addr)));
        return true;
    }

    public ReadOnlySpan<byte> Bytes(ulong va, int length)
    {
        var s = SectionAt(va) ?? throw new InvalidDataException($"0x{va:x} is not in a section");
        if (!s.HasBits) throw new InvalidDataException($"0x{va:x} is in {s.Name}, which has no file bytes");
        long avail = (long)(s.Addr + s.Size - va);
        return Data.AsSpan((int)(s.Offset + (va - s.Addr)), (int)Math.Min(length, avail));
    }

    public ushort U16(int o) => BinaryPrimitives.ReadUInt16LittleEndian(Data.AsSpan(o));
    public uint U32(int o) => BinaryPrimitives.ReadUInt32LittleEndian(Data.AsSpan(o));
    public ulong U64(int o) => BinaryPrimitives.ReadUInt64LittleEndian(Data.AsSpan(o));

    string CStr(int o)
    {
        int end = o;
        while (end < Data.Length && Data[end] != 0) end++;
        return Encoding.UTF8.GetString(Data, o, end - o);
    }
}
