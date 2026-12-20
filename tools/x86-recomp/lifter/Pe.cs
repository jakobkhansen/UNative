// A minimal PE/COFF reader (PE32 and PE32+): what the lifter needs and no more.
//
// The image is mapped the way the Windows loader maps it -- headers and
// sections at their RVAs -- and rebased to the address the lifter assigns it,
// with the base relocations applied, so every absolute address in its code and
// data is final when the code is decoded. A game's DLLs mostly share one
// preferred base; lifted code has its addresses compiled in, so each module of
// a program gets an address of its own here, not when it is loaded.

using System.Buffers.Binary;
using System.Text;

namespace X86Recomp;

sealed class PeSection
{
    public required string Name;
    public ulong Addr;          // VA at the image's base
    public uint VirtualSize;
    public uint RawOffset;
    public uint RawSize;
    public uint Characteristics;

    public bool IsExec => (Characteristics & 0x20000000) != 0;
    public bool IsWrite => (Characteristics & 0x80000000) != 0;
    public ulong End => Addr + Math.Max(VirtualSize, RawSize);
}

sealed class PeImport
{
    public required string Dll;     // lower case, as the runtime binds it
    public string? Name;            // null when imported by ordinal
    public int Ordinal;
    public ulong Slot;              // the IAT slot the program calls through
    public bool Delay;              // a delay-load import (resolved on first call)

    public string Key => Name != null ? $"{Dll}!{Name}" : $"{Dll}!#{Ordinal}";
}

sealed class PeExport
{
    public string? Name;
    public int Ordinal;
    public ulong Addr;              // 0 for a forwarder
    public string? Forwarder;       // "DLL.Name"
}

sealed class PeFile
{
    public readonly string Path;
    public readonly string FileName;
    public readonly byte[] Image;
    public readonly ushort Machine;
    public readonly bool Is64;
    public readonly bool IsDll;
    public readonly ulong PreferredBase;
    public readonly ulong Base;
    public readonly uint SizeOfImage;
    public readonly ulong Entry;    // 0 when the module has none
    public readonly List<PeSection> Sections = new();
    public readonly List<PeImport> Imports = new();
    public readonly List<PeExport> Exports = new();
    /// <summary>VAs (at [Base]) of the absolute addresses the loader would fix up.</summary>
    public readonly List<ulong> Relocs = new();
    public readonly List<ulong> TlsCallbacks = new();
    public readonly string BuildId;
    /// <summary>The loader's tables (imports, exports, debug, load config...): data, wherever the linker put them.</summary>
    readonly List<(ulong Lo, ulong Hi)> dataRanges = new();

    public const ushort IMAGE_FILE_MACHINE_I386 = 0x14c;
    public const ushort IMAGE_FILE_MACHINE_AMD64 = 0x8664;

    public static bool IsPe(string path)
    {
        using var f = File.OpenRead(path);
        Span<byte> mz = stackalloc byte[2];
        return f.Read(mz) == 2 && mz[0] == 'M' && mz[1] == 'Z';
    }

    /// <param name="baseOverride">Where to map it; its preferred base when null.</param>
    public PeFile(string path, ulong? baseOverride = null)
    {
        Path = path;
        FileName = System.IO.Path.GetFileName(path);
        var file = File.ReadAllBytes(path);
        if (file.Length < 0x40 || file[0] != 'M' || file[1] != 'Z') throw new InvalidDataException($"{path}: not a PE file");
        int pe = (int)BinaryPrimitives.ReadUInt32LittleEndian(file.AsSpan(0x3c));
        if (pe + 24 > file.Length || BinaryPrimitives.ReadUInt32LittleEndian(file.AsSpan(pe)) != 0x00004550)
            throw new InvalidDataException($"{path}: no PE signature");
        int coff = pe + 4;
        Machine = BinaryPrimitives.ReadUInt16LittleEndian(file.AsSpan(coff));
        int nsec = BinaryPrimitives.ReadUInt16LittleEndian(file.AsSpan(coff + 2));
        int optSize = BinaryPrimitives.ReadUInt16LittleEndian(file.AsSpan(coff + 16));
        ushort characteristics = BinaryPrimitives.ReadUInt16LittleEndian(file.AsSpan(coff + 18));
        IsDll = (characteristics & 0x2000) != 0;
        int opt = coff + 20;
        ushort magic = BinaryPrimitives.ReadUInt16LittleEndian(file.AsSpan(opt));
        Is64 = magic == 0x20b;
        if (magic != 0x10b && magic != 0x20b) throw new InvalidDataException($"{path}: unknown optional header 0x{magic:x}");
        if (Machine != (Is64 ? IMAGE_FILE_MACHINE_AMD64 : IMAGE_FILE_MACHINE_I386))
            throw new InvalidDataException($"{path}: machine 0x{Machine:x} is not x86 or x86-64");
        uint entryRva = BinaryPrimitives.ReadUInt32LittleEndian(file.AsSpan(opt + 16));
        PreferredBase = Is64 ? BinaryPrimitives.ReadUInt64LittleEndian(file.AsSpan(opt + 24))
                             : BinaryPrimitives.ReadUInt32LittleEndian(file.AsSpan(opt + 28));
        SizeOfImage = BinaryPrimitives.ReadUInt32LittleEndian(file.AsSpan(opt + 56));
        uint sizeOfHeaders = BinaryPrimitives.ReadUInt32LittleEndian(file.AsSpan(opt + 60));
        int dirs = opt + (Is64 ? 112 : 96);
        int ndirs = (int)BinaryPrimitives.ReadUInt32LittleEndian(file.AsSpan(dirs - 4));
        (uint rva, uint size) Dir(int k) => k < ndirs
            ? (BinaryPrimitives.ReadUInt32LittleEndian(file.AsSpan(dirs + 8 * k)), BinaryPrimitives.ReadUInt32LittleEndian(file.AsSpan(dirs + 8 * k + 4)))
            : (0, 0);

        Base = baseOverride ?? PreferredBase;
        if (Base != PreferredBase && Dir(5).size == 0)
            throw new InvalidDataException($"{path}: has no relocations, so it can only be at 0x{PreferredBase:x}");
        Image = new byte[SizeOfImage];
        Array.Copy(file, 0, Image, 0, Math.Min(sizeOfHeaders, (uint)file.Length));
        int sec = opt + optSize;
        for (int k = 0; k < nsec; k++)
        {
            int o = sec + 40 * k;
            var s = new PeSection
            {
                Name = Encoding.ASCII.GetString(file, o, 8).TrimEnd('\0'),
                VirtualSize = BinaryPrimitives.ReadUInt32LittleEndian(file.AsSpan(o + 8)),
                Addr = Base + BinaryPrimitives.ReadUInt32LittleEndian(file.AsSpan(o + 12)),
                RawSize = BinaryPrimitives.ReadUInt32LittleEndian(file.AsSpan(o + 16)),
                RawOffset = BinaryPrimitives.ReadUInt32LittleEndian(file.AsSpan(o + 20)),
                Characteristics = BinaryPrimitives.ReadUInt32LittleEndian(file.AsSpan(o + 36)),
            };
            Sections.Add(s);
            uint rva = (uint)(s.Addr - Base);
            uint n = Math.Min(s.RawSize, s.VirtualSize == 0 ? s.RawSize : s.VirtualSize);
            n = (uint)Math.Min(n, Math.Max(0, file.Length - (long)s.RawOffset));
            n = Math.Min(n, SizeOfImage - Math.Min(rva, SizeOfImage));
            if (n > 0) Array.Copy(file, s.RawOffset, Image, rva, n);
        }
        Entry = entryRva != 0 ? Base + entryRva : 0;

        ReadRelocs(Dir(5));
        ReadImports(Dir(1));
        ReadDelayImports(Dir(13));
        ReadExports(Dir(0));
        ReadTls(Dir(9));
        BuildId = ReadBuildId(Dir(6)) ?? $"{BinaryPrimitives.ReadUInt32LittleEndian(file.AsSpan(coff + 4)):x8}{SizeOfImage:x}";
        foreach (int k in new[] { 0, 1, 2, 3, 6, 9, 10, 12, 13 })
        {
            var (rva, size) = Dir(k);
            if (size != 0 && rva < SizeOfImage) AddData(rva, size);
        }
    }

    void AddData(uint rva, uint size) => dataRanges.Add((Base + rva, Base + rva + size));

    public bool InDataDirectory(ulong va)
    {
        foreach (var (lo, hi) in dataRanges) if (va >= lo && va < hi) return true;
        return false;
    }

    // ── reading the mapped image ────────────────────────────────────────────

    public uint U32(uint rva) => BinaryPrimitives.ReadUInt32LittleEndian(Image.AsSpan((int)rva));
    public ulong U64(uint rva) => BinaryPrimitives.ReadUInt64LittleEndian(Image.AsSpan((int)rva));
    ushort U16(uint rva) => BinaryPrimitives.ReadUInt16LittleEndian(Image.AsSpan((int)rva));

    string CStr(uint rva)
    {
        int end = (int)rva;
        while (end < Image.Length && Image[end] != 0) end++;
        return Encoding.ASCII.GetString(Image, (int)rva, end - (int)rva);
    }

    public bool Contains(ulong va) => va >= Base && va < Base + SizeOfImage;

    public PeSection? SectionAt(ulong va) => Sections.FirstOrDefault(s => va >= s.Addr && va < s.End);

    public bool IsExec(ulong va) => SectionAt(va)?.IsExec == true;

    public ReadOnlySpan<byte> Bytes(ulong va, int length)
    {
        if (!Contains(va)) throw new InvalidDataException($"0x{va:x} is not in {FileName}");
        int rva = (int)(va - Base);
        return Image.AsSpan(rva, Math.Min(length, Image.Length - rva));
    }

    public bool TryReadU32(ulong va, out uint value)
    {
        value = 0;
        if (!Contains(va) || va + 4 > Base + SizeOfImage) return false;
        value = U32((uint)(va - Base));
        return true;
    }

    /// <summary>A pointer-sized value at [va]: 4 bytes in a PE32, 8 in a PE32+.</summary>
    public bool TryReadPtr(ulong va, out ulong value)
    {
        value = 0;
        int w = Is64 ? 8 : 4;
        if (!Contains(va) || va + (ulong)w > Base + SizeOfImage) return false;
        value = Is64 ? U64((uint)(va - Base)) : U32((uint)(va - Base));
        return true;
    }

    // ── directories ─────────────────────────────────────────────────────────

    void ReadRelocs((uint rva, uint size) dir)
    {
        if (dir.size == 0) return;
        long delta = (long)(Base - PreferredBase);
        uint o = dir.rva, end = dir.rva + dir.size;
        while (o + 8 <= end)
        {
            uint page = U32(o), blockSize = U32(o + 4);
            if (blockSize < 8) break;
            for (uint e = o + 8; e + 2 <= o + blockSize; e += 2)
            {
                ushort entry = U16(e);
                int type = entry >> 12;
                uint at = page + (uint)(entry & 0xfff);
                switch (type)
                {
                    case 0: break; // padding
                    case 3: // HIGHLOW
                        if (delta != 0) BinaryPrimitives.WriteUInt32LittleEndian(Image.AsSpan((int)at), (uint)(U32(at) + delta));
                        Relocs.Add(Base + at);
                        break;
                    case 10: // DIR64
                        if (delta != 0) BinaryPrimitives.WriteUInt64LittleEndian(Image.AsSpan((int)at), (ulong)((long)U64(at) + delta));
                        Relocs.Add(Base + at);
                        break;
                    default:
                        throw new InvalidDataException($"{FileName}: base relocation type {type} at RVA 0x{at:x}");
                }
            }
            o += blockSize;
        }
    }

    void ReadImports((uint rva, uint size) dir)
    {
        if (dir.size == 0) return;
        for (uint d = dir.rva; ; d += 20)
        {
            uint ilt = U32(d), nameRva = U32(d + 12), iat = U32(d + 16);
            if (nameRva == 0 && iat == 0) break;
            string dll = CStr(nameRva).ToLowerInvariant();
            ReadThunks(dll, ilt != 0 ? ilt : iat, iat, delay: false);
        }
    }

    void ReadDelayImports((uint rva, uint size) dir)
    {
        if (dir.size == 0) return;
        for (uint d = dir.rva; d + 32 <= dir.rva + dir.size; d += 32)
        {
            uint attrs = U32(d), name = U32(d + 4), iat = U32(d + 12), intRva = U32(d + 16);
            if (name == 0) break;
            // Old (VC6) descriptors hold VAs at the preferred base rather than RVAs.
            uint Rva(uint v) => (attrs & 1) != 0 ? v : (uint)(v - PreferredBase);
            ReadThunks(CStr(Rva(name)).ToLowerInvariant(), Rva(intRva), Rva(iat), delay: true);
        }
    }

    void ReadThunks(string dll, uint names, uint iat, bool delay)
    {
        int w = Is64 ? 8 : 4;
        uint k = 0;
        for (; ; k++)
        {
            ulong thunk = Is64 ? U64(names + k * (uint)w) : U32(names + k * (uint)w);
            if (thunk == 0) break;
            var imp = new PeImport { Dll = dll, Slot = Base + iat + k * (uint)w, Delay = delay };
            bool byOrdinal = Is64 ? (thunk >> 63) != 0 : (thunk >> 31) != 0;
            if (byOrdinal) imp.Ordinal = (int)(thunk & 0xffff);
            else
            {
                uint hint = (uint)(thunk & 0x7fffffff);
                imp.Name = CStr(hint + 2);
                AddData(hint, (uint)imp.Name.Length + 3);
            }
            Imports.Add(imp);
        }
        AddData(names, (k + 1) * (uint)w);
        AddData(iat, (k + 1) * (uint)w);
    }

    void ReadExports((uint rva, uint size) dir)
    {
        if (dir.size == 0) return;
        uint ordBase = U32(dir.rva + 16), nFuncs = U32(dir.rva + 20), nNames = U32(dir.rva + 24);
        uint funcs = U32(dir.rva + 28), names = U32(dir.rva + 32), ords = U32(dir.rva + 36);
        var byIndex = new Dictionary<uint, PeExport>();
        for (uint k = 0; k < nFuncs; k++)
        {
            uint rva = U32(funcs + 4 * k);
            if (rva == 0) continue;
            var e = new PeExport { Ordinal = (int)(ordBase + k) };
            if (rva >= dir.rva && rva < dir.rva + dir.size) e.Forwarder = CStr(rva);
            else e.Addr = Base + rva;
            byIndex[k] = e;
        }
        for (uint k = 0; k < nNames; k++)
        {
            uint idx = U16(ords + 2 * k);
            if (byIndex.TryGetValue(idx, out var e)) e.Name = CStr(U32(names + 4 * k));
        }
        Exports.AddRange(byIndex.OrderBy(kv => kv.Key).Select(kv => kv.Value));
    }

    void ReadTls((uint rva, uint size) dir)
    {
        if (dir.size == 0) return;
        int w = Is64 ? 8 : 4;
        ulong callbacks = Is64 ? U64(dir.rva + 24) : U32(dir.rva + 12);
        if (callbacks == 0 || !Contains(callbacks)) return;
        for (ulong a = callbacks; TryReadPtr(a, out var cb) && cb != 0; a += (ulong)w) TlsCallbacks.Add(cb);
    }

    /// <summary>The CodeView record's GUID and age: what identifies this exact build.</summary>
    string? ReadBuildId((uint rva, uint size) dir)
    {
        for (uint d = dir.rva; dir.size != 0 && d + 28 <= dir.rva + dir.size; d += 28)
        {
            if (U32(d + 20) != 0 && U32(d + 16) != 0) AddData(U32(d + 20), U32(d + 16));
            if (U32(d + 12) != 2) continue; // IMAGE_DEBUG_TYPE_CODEVIEW
            uint data = U32(d + 20);
            if (data == 0 || data + 24 > Image.Length || U32(data) != 0x53445352) continue; // "RSDS"
            return Convert.ToHexString(Image, (int)data + 4, 16).ToLowerInvariant() + U32(data + 20).ToString("x");
        }
        return null;
    }
}
