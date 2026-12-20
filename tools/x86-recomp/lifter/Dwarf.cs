// Struct layouts from DWARF, for host code that reads a program's objects.
//
// A port's own native code (a dual-screen panel, a fix) can name the fields
// it reads -- "Player::health", "A::b.c" -- in a manifest, and the
// lift writes their offsets into fields.h from the user's own binary's debug
// information. Like compiling C# patches against a game's assemblies, the
// code then follows the binary it is built for; a field the binary does not
// have fails the build instead of reading the wrong bytes.

using System.Text;

namespace X86Recomp;

sealed class DwarfTypes
{
    sealed class Member { public string Name = ""; public long Offset; public long TypeRef; public bool Static; }
    sealed class Base { public long TypeRef; public long Offset; }
    sealed class Type
    {
        public string Name = "";
        public int Tag;
        public long Size;
        public long Target = -1;     // typedef/const/volatile/pointer/array: the type it is made from
        public long Count = -1;      // array: elements
        public bool Declaration;
        public List<Member> Members = new();
        public List<Base> Bases = new();
    }

    readonly Dictionary<long, Type> byOffset = new();
    readonly Dictionary<string, List<long>> byName = new();

    const int TagClass = 0x02, TagStruct = 0x13, TagUnion = 0x17, TagMember = 0x0d, TagInheritance = 0x1c,
              TagNamespace = 0x39, TagTypedef = 0x16, TagConst = 0x26, TagVolatile = 0x35,
              TagBase = 0x24, TagPointer = 0x0f, TagReference = 0x10, TagRvalueReference = 0x42,
              TagEnum = 0x04, TagArray = 0x01, TagSubrange = 0x21;

    public DwarfTypes(ElfFile elf)
    {
        var info = elf.Section(".debug_info") ?? throw new InvalidDataException("the binary has no DWARF (.debug_info)");
        var abbrevSec = elf.Section(".debug_abbrev") ?? throw new InvalidDataException("no .debug_abbrev");
        var strSec = elf.Section(".debug_str");
        byte[] d = elf.Data;
        int strBase = strSec != null ? (int)strSec.Offset : 0;
        int pos = (int)info.Offset, end = (int)(info.Offset + info.Size);
        var abbrevCache = new Dictionary<long, Dictionary<ulong, Abbrev>>();

        while (pos < end)
        {
            int cuStart = pos;
            long unitLength = BitConverter.ToUInt32(d, pos); pos += 4;
            if (unitLength == 0xffffffff) throw new InvalidDataException("64-bit DWARF is not supported");
            int cuEnd = pos + (int)unitLength;
            ushort version = BitConverter.ToUInt16(d, pos); pos += 2;
            long abbrevOff = BitConverter.ToUInt32(d, pos); pos += 4;
            byte addrSize = d[pos++];
            if (version < 2 || version > 4) { pos = cuEnd; continue; }
            if (!abbrevCache.TryGetValue(abbrevOff, out var abbrevs))
                abbrevCache[abbrevOff] = abbrevs = ReadAbbrevs(d, (int)abbrevSec.Offset + (int)abbrevOff);

            // The chain of enclosing DIEs, for qualified names and members.
            var stack = new List<(int Tag, string Name, Type? T)>();
            while (pos < cuEnd)
            {
                long dieOff = pos - (int)info.Offset;
                ulong code = Uleb(d, ref pos);
                if (code == 0)
                {
                    if (stack.Count > 0) stack.RemoveAt(stack.Count - 1);
                    continue;
                }
                var ab = abbrevs[code];
                string name = "";
                long loc = -1, typeRef = -1, size = 0, upper = -1, count = -1;
                bool decl = false;
                foreach (var (at, form) in ab.Attrs)
                {
                    long v = 0;
                    string? s = null;
                    ReadForm(d, ref pos, form, addrSize, version, strBase, ref v, ref s, out bool isLoc);
                    switch (at)
                    {
                        case 0x03: if (s != null) name = s; break;                        // DW_AT_name
                        case 0x38: loc = v; break;                                       // DW_AT_data_member_location
                        case 0x49: typeRef = (cuStart - (int)info.Offset) + v; break;     // DW_AT_type (CU-relative)
                        case 0x0b: size = v; break;                                      // DW_AT_byte_size
                        case 0x3c: decl = v != 0; break;                                 // DW_AT_declaration
                        case 0x2f: upper = v; break;                                     // DW_AT_upper_bound
                        case 0x37: count = v; break;                                     // DW_AT_count
                    }
                }
                var parent = stack.Count > 0 ? stack[^1] : default;
                Type? made = null;
                switch (ab.Tag)
                {
                    case TagClass: case TagStruct: case TagUnion: case TagTypedef: case TagConst: case TagVolatile:
                    case TagBase: case TagPointer: case TagReference: case TagRvalueReference: case TagEnum: case TagArray:
                        {
                            string qual = ab.Tag is TagBase or TagPointer or TagReference or TagRvalueReference or TagArray
                                ? name : Qualified(stack, name);
                            made = new Type { Name = qual, Tag = ab.Tag, Size = size, Target = typeRef, Declaration = decl };
                            byOffset[dieOff] = made;
                            if (name.Length > 0 && ab.Tag is TagClass or TagStruct or TagUnion && !decl)
                            {
                                if (!byName.TryGetValue(qual, out var list)) byName[qual] = list = new();
                                list.Add(dieOff);
                            }
                            break;
                        }
                    case TagSubrange:
                        if (parent.T != null && parent.T.Tag == TagArray && parent.T.Count < 0)
                            parent.T.Count = count >= 0 ? count : upper >= 0 ? upper + 1 : -1;
                        break;
                    case TagMember:
                        // A member with no location is static (a declaration), except in a union.
                        if (parent.T != null && name.Length > 0)
                            parent.T.Members.Add(new Member
                            {
                                Name = name, Offset = loc < 0 ? 0 : loc, TypeRef = typeRef,
                                Static = decl || (loc < 0 && parent.T.Tag != TagUnion),
                            });
                        break;
                    case TagInheritance:
                        parent.T?.Bases.Add(new Base { TypeRef = typeRef, Offset = loc < 0 ? 0 : loc });
                        break;
                }
                if (ab.HasChildren) stack.Add((ab.Tag, name, made));
            }
            pos = cuEnd;
        }
    }

    static string Qualified(List<(int Tag, string Name, Type? T)> stack, string name)
    {
        var parts = stack.Where(s => s.Tag is TagNamespace or TagClass or TagStruct && s.Name.Length > 0).Select(s => s.Name).ToList();
        parts.Add(name);
        return string.Join("::", parts);
    }

    sealed class Abbrev { public int Tag; public bool HasChildren; public List<(int At, int Form)> Attrs = new(); }

    static Dictionary<ulong, Abbrev> ReadAbbrevs(byte[] d, int pos)
    {
        var map = new Dictionary<ulong, Abbrev>();
        while (true)
        {
            ulong code = Uleb(d, ref pos);
            if (code == 0) break;
            var a = new Abbrev { Tag = (int)Uleb(d, ref pos), HasChildren = d[pos++] != 0 };
            while (true)
            {
                int at = (int)Uleb(d, ref pos), form = (int)Uleb(d, ref pos);
                if (at == 0 && form == 0) break;
                a.Attrs.Add((at, form));
            }
            map[code] = a;
        }
        return map;
    }

    static void ReadForm(byte[] d, ref int pos, int form, int addrSize, int version, int strBase, ref long v, ref string? s, out bool isLoc)
    {
        isLoc = false;
        switch (form)
        {
            case 0x01: v = addrSize == 8 ? (long)BitConverter.ToUInt64(d, pos) : BitConverter.ToUInt32(d, pos); pos += addrSize; break;
            case 0x03: { int n = BitConverter.ToUInt16(d, pos); pos += 2 + n; break; }
            case 0x04: { int n = (int)BitConverter.ToUInt32(d, pos); pos += 4 + n; break; }
            case 0x05: v = BitConverter.ToUInt16(d, pos); pos += 2; break;
            case 0x06: v = BitConverter.ToUInt32(d, pos); pos += 4; break;
            case 0x07: v = (long)BitConverter.ToUInt64(d, pos); pos += 8; break;
            case 0x08: { int e = pos; while (d[e] != 0) e++; s = Encoding.UTF8.GetString(d, pos, e - pos); pos = e + 1; break; }
            case 0x09: { int n = (int)Uleb(d, ref pos); pos += n; break; }
            case 0x0a: { int n = d[pos++]; pos += n; break; }
            case 0x0b: v = d[pos++]; break;
            case 0x0c: v = d[pos++]; break;
            case 0x0d: v = Sleb(d, ref pos); break;
            case 0x0e: { int o = (int)BitConverter.ToUInt32(d, pos); pos += 4; int e = strBase + o; int st = e; while (d[e] != 0) e++; s = Encoding.UTF8.GetString(d, st, e - st); break; }
            case 0x0f: v = (long)Uleb(d, ref pos); break;
            case 0x10: v = version <= 2 ? BitConverter.ToUInt32(d, pos) : BitConverter.ToUInt32(d, pos); pos += 4; break;
            case 0x11: v = d[pos++]; break;
            case 0x12: v = BitConverter.ToUInt16(d, pos); pos += 2; break;
            case 0x13: v = BitConverter.ToUInt32(d, pos); pos += 4; break;
            case 0x14: v = (long)BitConverter.ToUInt64(d, pos); pos += 8; break;
            case 0x15: v = (long)Uleb(d, ref pos); break;
            case 0x16: { int f = (int)Uleb(d, ref pos); ReadForm(d, ref pos, f, addrSize, version, strBase, ref v, ref s, out isLoc); break; }
            case 0x17: v = BitConverter.ToUInt32(d, pos); pos += 4; break;
            case 0x18:
                {
                    // exprloc: a member location is DW_OP_plus_uconst <offset>.
                    int n = (int)Uleb(d, ref pos);
                    int e = pos + n;
                    if (n > 0 && d[pos] == 0x23) { int p = pos + 1; v = (long)Uleb(d, ref p); isLoc = true; }
                    pos = e;
                    break;
                }
            case 0x19: v = 1; break;
            case 0x20: pos += 8; break;
            default: throw new InvalidDataException($"DWARF form 0x{form:x} is not supported");
        }
    }

    static ulong Uleb(byte[] d, ref int pos)
    {
        ulong r = 0; int shift = 0;
        while (true)
        {
            byte b = d[pos++];
            r |= (ulong)(b & 0x7f) << shift;
            shift += 7;
            if ((b & 0x80) == 0) return r;
        }
    }

    static long Sleb(byte[] d, ref int pos)
    {
        long r = 0; int shift = 0; byte b;
        do { b = d[pos++]; r |= (long)(b & 0x7f) << shift; shift += 7; } while ((b & 0x80) != 0);
        if (shift < 64 && (b & 0x40) != 0) r |= -1L << shift;
        return r;
    }

    Type? Resolve(long typeRef)
    {
        for (int guard = 0; guard < 32 && typeRef >= 0; guard++)
        {
            if (!byOffset.TryGetValue(typeRef, out var t)) return null;
            if (t.Tag is TagTypedef or TagConst or TagVolatile) { typeRef = t.Target; continue; }
            if (t.Declaration && byName.TryGetValue(t.Name, out var defs)) return byOffset[defs[0]];
            return t;
        }
        return null;
    }

    /// <summary>A member's offset within [type], searching its bases too.</summary>
    bool FindMember(Type type, string member, out long offset, out Type? memberType, int depth = 0)
    {
        offset = 0; memberType = null;
        foreach (var m in type.Members)
            if (m.Name == member && !m.Static) { offset = m.Offset; memberType = Resolve(m.TypeRef); return true; }
        if (depth > 16) return false;
        foreach (var b in type.Bases)
        {
            var bt = Resolve(b.TypeRef);
            if (bt != null && FindMember(bt, member, out long o, out memberType, depth + 1)) { offset = b.Offset + o; return true; }
        }
        return false;
    }

    /// <summary>"Class::member" or "Class::member.member...": the byte offset from the start of Class.</summary>
    public long Offset(string path)
    {
        int sep = path.LastIndexOf("::", StringComparison.Ordinal);
        if (sep < 0) throw new InvalidDataException($"{path}: expected Class::member");
        string cls = path[..sep];
        var chain = path[(sep + 2)..].Split('.');
        if (!byName.TryGetValue(cls, out var defs)) throw new InvalidDataException($"{path}: the binary has no class {cls}");
        // A class can be described in many units; any complete one will do.
        var type = defs.Select(o => byOffset[o]).FirstOrDefault(t => t.Members.Count > 0 || t.Bases.Count > 0) ?? byOffset[defs[0]];
        long total = 0;
        foreach (var m in chain)
        {
            if (type == null || !FindMember(type, m, out long o, out var next))
                throw new InvalidDataException($"{path}: no member {m}");
            total += o;
            type = next!;
        }
        return total;
    }

    /// <summary>The size of a class, for code that walks arrays of it.</summary>
    public long Size(string cls)
    {
        if (!byName.TryGetValue(cls, out var defs)) throw new InvalidDataException($"the binary has no class {cls}");
        return defs.Select(o => byOffset[o].Size).Max();
    }

    /// <summary>A readable dump of a class: size, bases, members with offsets and types.</summary>
    public string Describe(string cls)
    {
        var sb = new StringBuilder();
        if (!byName.TryGetValue(cls, out var defs)) return $"{cls}: not in the binary\n";
        var t = defs.Select(o => byOffset[o]).FirstOrDefault(x => x.Members.Count > 0 || x.Bases.Count > 0) ?? byOffset[defs[0]];
        sb.Append($"{cls} (size {t.Size})\n");
        foreach (var b in t.Bases) sb.Append($"  base +0x{b.Offset:x} {Resolve(b.TypeRef)?.Name}\n");
        foreach (var m in t.Members.Where(m => !m.Static)) sb.Append($"  +0x{m.Offset:x} {m.Name} : {TypeName(m.TypeRef)}\n");
        foreach (var m in t.Members.Where(m => m.Static)) sb.Append($"  static {m.Name} : {TypeName(m.TypeRef)}\n");
        return sb.ToString();
    }

    string TypeName(long typeRef, int depth = 0)
    {
        if (depth > 16) return "...";
        if (typeRef < 0) return "void";
        if (!byOffset.TryGetValue(typeRef, out var t)) return "?";
        return t.Tag switch
        {
            TagTypedef => t.Name.Length > 0 ? t.Name : TypeName(t.Target, depth + 1),
            TagConst => "const " + TypeName(t.Target, depth + 1),
            TagVolatile => "volatile " + TypeName(t.Target, depth + 1),
            TagPointer => TypeName(t.Target, depth + 1) + "*",
            TagReference => TypeName(t.Target, depth + 1) + "&",
            TagRvalueReference => TypeName(t.Target, depth + 1) + "&&",
            TagArray => TypeName(t.Target, depth + 1) + (t.Count >= 0 ? $"[{t.Count}]" : "[]"),
            TagEnum => "enum " + (t.Name.Length > 0 ? t.Name : "(anonymous)"),
            _ => t.Name.Length > 0 ? t.Name : "(anonymous)",
        };
    }
}
