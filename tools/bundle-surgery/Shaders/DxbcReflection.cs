using AssetsTools.NET;
using System.Buffers.Binary;
using System.Text;

namespace BundleSurgery;

// A player's D3D11 programs have their RDEF reflection chunk stripped, and
// HLSLcc cannot translate without it. The same facts are kept beside each
// program: the stage's m_CommonParameters (names by index into the pass's
// m_NameIndices) and a per-variant parameter blob (names inline). Merged and
// checked against what the bytecode declares, they are everything RDEF holds.

sealed class Var
{
    public string Name = "";
    public int Offset, Type, Rows = 1, Cols = 1, Elements, StructSize;
    public bool Matrix;
    public List<Var>? Members;
}

sealed class CBuf
{
    public string Name = "";
    public int Size;
    public List<Var> Vars = new();
}

readonly record struct TextureParam(string Name, int Sampler, int Dim);

readonly record struct BufferParam(string Name, int Extra);

sealed class ParamModel
{
    public readonly Dictionary<string, CBuf> CBufs = new();
    public readonly Dictionary<int, string> CBufBindings = new();
    public readonly Dictionary<int, TextureParam> Textures = new();
    public readonly Dictionary<int, BufferParam> Buffers = new();
    public readonly Dictionary<int, BufferParam> Uavs = new();
    public readonly Dictionary<int, uint> InlineSamplers = new();
    public readonly List<string> Notes = new();

    CBuf CB(string name, int size)
    {
        if (!CBufs.TryGetValue(name, out var cb)) CBufs[name] = cb = new CBuf { Name = name };
        cb.Size = Math.Max(cb.Size, size);
        return cb;
    }

    static void AddVar(CBuf cb, Var v)
    {
        if (cb.Vars.Any(x => x.Offset == v.Offset || x.Name == v.Name)) return;
        cb.Vars.Add(v);
    }

    public void AddCommon(AssetTypeValueField common, Dictionary<int, string> names)
    {
        if (common.IsDummy) return;
        string N(AssetTypeValueField f) => names.TryGetValue(f["m_NameIndex"].AsInt, out var n) ? n : $"name{f["m_NameIndex"].AsInt}";
        static List<AssetTypeValueField> A(AssetTypeValueField f, string name) =>
            f[name].IsDummy ? new List<AssetTypeValueField>() : f[name]["Array"].Children;

        if (A(common, "m_VectorParams").Count + A(common, "m_MatrixParams").Count > 0)
            Notes.Add("common params outside constant buffers");
        foreach (var cb in A(common, "m_ConstantBuffers"))
        {
            var buf = CB(N(cb), cb["m_Size"].AsInt);
            foreach (var v in A(cb, "m_VectorParams"))
                AddVar(buf, new Var { Name = N(v), Offset = v["m_Index"].AsInt, Type = v["m_Type"].AsInt, Cols = v["m_Dim"].AsInt, Elements = v["m_ArraySize"].AsInt });
            foreach (var m in A(cb, "m_MatrixParams"))
                AddVar(buf, new Var { Name = N(m), Offset = m["m_Index"].AsInt, Type = m["m_Type"].AsInt, Rows = m["m_RowCount"].AsInt, Cols = 4, Matrix = true, Elements = m["m_ArraySize"].AsInt });
            foreach (var s in A(cb, "m_StructParams"))
            {
                var sv = new Var { Name = N(s), Offset = s["m_Index"].AsInt, Elements = s["m_ArraySize"].AsInt, StructSize = s["m_StructSize"].AsInt, Members = new() };
                foreach (var v in A(s, "m_VectorMembers"))
                    sv.Members.Add(new Var { Name = N(v), Offset = v["m_Index"].AsInt, Type = v["m_Type"].AsInt, Cols = v["m_Dim"].AsInt, Elements = v["m_ArraySize"].AsInt });
                foreach (var m in A(s, "m_MatrixMembers"))
                    sv.Members.Add(new Var { Name = N(m), Offset = m["m_Index"].AsInt, Type = m["m_Type"].AsInt, Rows = m["m_RowCount"].AsInt, Cols = 4, Matrix = true, Elements = m["m_ArraySize"].AsInt });
                sv.Members.Sort((a, b) => a.Offset.CompareTo(b.Offset));
                AddVar(buf, sv);
            }
        }
        foreach (var b in A(common, "m_ConstantBufferBindings")) CBufBindings[b["m_Index"].AsInt] = N(b);
        foreach (var t in A(common, "m_TextureParams"))
            Textures[t["m_Index"].AsInt] = new TextureParam(N(t), t["m_SamplerIndex"].AsInt, (t["m_Dim"].AsInt << 1) | (t["m_MultiSampled"].AsBool ? 1 : 0));
        foreach (var b in A(common, "m_BufferParams")) Buffers[b["m_Index"].AsInt] = new BufferParam(N(b), b["m_ArraySize"].IsDummy ? 0 : b["m_ArraySize"].AsInt);
        foreach (var u in A(common, "m_UAVParams")) Uavs[u["m_Index"].AsInt] = new BufferParam(N(u), u["m_OriginalIndex"].IsDummy ? 0 : u["m_OriginalIndex"].AsInt);
        foreach (var s in A(common, "m_Samplers")) InlineSamplers[s["bindPoint"].AsInt] = s["sampler"].AsUInt;
    }

    // Groups (the first is the unnamed globals, the rest constant buffers), then bindings.
    public void AddBlob(byte[] b)
    {
        int p = 0;
        int I() { int v = BinaryPrimitives.ReadInt32LittleEndian(b.AsSpan(p)); p += 4; return v; }
        string S() { int n = I(); var s = Encoding.UTF8.GetString(b, p, n); p += (n + 3) & ~3; return s; }
        Var Param()
        {
            var v = new Var { Name = S(), Type = I(), Rows = I(), Cols = I() };
            v.Matrix = I() != 0;
            v.Elements = I();
            v.Offset = I();
            return v;
        }

        I();
        int groups = I();
        for (int g = 0; g < groups; g++)
        {
            string name = S();
            int used = I();
            int count = I();
            var buf = g == 0 ? null : CB(name, used);
            for (int k = 0; k < count; k++)
            {
                var v = Param();
                if (buf != null) AddVar(buf, v);
                else Notes.Add("variant params outside constant buffers");
            }
            int structs = I();
            for (int k = 0; k < structs; k++)
            {
                var sv = new Var { Name = S(), Offset = I(), Elements = I(), StructSize = I(), Members = new() };
                int members = I();
                for (int j = 0; j < members; j++) sv.Members.Add(Param());
                sv.Members.Sort((x, y) => x.Offset.CompareTo(y.Offset));
                if (buf != null) AddVar(buf, sv);
            }
        }
        int bindings = I();
        for (int k = 0; k < bindings; k++)
        {
            string name = S();
            int type = I(), index = I(), extra = I();
            switch (type)
            {
                case 0: Textures[index] = new TextureParam(name, extra, I()); break;
                case 1: CBufBindings[index] = name; break;
                case 2: Buffers[index] = new BufferParam(name, extra); break;
                case 3: Uavs[index] = new BufferParam(name, extra); break;
                case 4: InlineSamplers[index] = (uint)extra; break;
                default: throw new NotSupportedException($"binding type {type}");
            }
        }
        if (p != b.Length) Notes.Add($"variant blob has {b.Length - p} trailing bytes");
    }
}

sealed class Decls
{
    public int Major, Minor, ProgramType;
    public readonly SortedDictionary<int, int> CBufs = new();
    public readonly SortedDictionary<int, (int dim, int ret, int samples, int kind, int stride)> Resources = new();
    public readonly SortedDictionary<int, bool> Samplers = new();
    public readonly SortedDictionary<int, (int kind, int stride)> Uavs = new();

    public static Decls Scan(byte[] dxbc)
    {
        var d = new Decls();
        int count = BitConverter.ToInt32(dxbc, 28);
        for (int c = 0; c < count; c++)
        {
            int at = BitConverter.ToInt32(dxbc, 32 + 4 * c);
            string cc = Encoding.ASCII.GetString(dxbc, at, 4);
            if (cc is not ("SHDR" or "SHEX")) continue;
            int start = at + 8;
            uint T(int i) => BitConverter.ToUInt32(dxbc, start + 4 * i);
            uint ver = T(0);
            d.ProgramType = (int)(ver >> 16);
            d.Major = (int)(ver >> 4) & 0xF;
            d.Minor = (int)ver & 0xF;
            int length = (int)T(1);
            for (int i = 2; i < length;)
            {
                uint tok = T(i);
                int op = (int)(tok & 0x7FF);
                int len = op == 53 ? (int)T(i + 1) : (int)((tok >> 24) & 0x7F);
                if (len <= 0) break;
                bool isDecl = op is 88 or 89 or 90 or 156 or 157 or 158 or 161 or 162;
                int ext = isDecl ? (int)(T(i + 1) >> 31) : 0;
                int reg = isDecl ? (int)T(i + 2 + ext) : -1;
                switch (op)
                {
                    case 89: d.CBufs[reg] = (int)T(i + 3 + ext); break;
                    case 88: d.Resources[reg] = ((int)(tok >> 11) & 0x1F, (int)(T(i + 3 + ext) & 0xF), (int)(tok >> 16) & 0x7F, 0, 0); break;
                    case 161: d.Resources[reg] = (11, 0, 0, 1, 0); break;
                    case 162: d.Resources[reg] = (12, 0, 0, 2, (int)T(i + 3 + ext)); break;
                    case 90: d.Samplers[reg] = ((tok >> 11) & 0xF) == 1; break;
                    case 156: d.Uavs[reg] = (0, 0); break;
                    case 157: d.Uavs[reg] = (1, 0); break;
                    case 158: d.Uavs[reg] = (2, (int)T(i + 3 + ext)); break;
                }
                i += len;
            }
        }
        return d;
    }
}

static class Rdef
{
    static readonly int[] SrvDim = { 0, 1, 2, 4, 6, 8, 9, 3, 5, 7, 10, 11, 1 };

    static int SvType(int unityType) => unityType switch { 1 or 4 => 2, 2 => 1, 5 => 19, _ => 3 };

    // A structured buffer's element layout travels in RDEF as a constant buffer
    // of the same name holding one $Element variable; HLSLcc reads the stride
    // from it.
    static CBuf ElementLayout(string name, int stride)
    {
        var element = stride is > 0 and <= 16
            ? new Var { Name = "$Element", Type = 5, Cols = stride / 4 }
            : new Var
            {
                Name = "$Element", StructSize = stride,
                Members = Enumerable.Range(0, stride / 4).Select(k => new Var { Name = $"value{k}", Offset = 4 * k, Type = 5 }).ToList(),
            };
        return new CBuf { Name = name, Size = stride, Vars = { element } };
    }

    static int VarSize(Var v)
    {
        int size = v.Members != null ? v.StructSize : v.Matrix ? (v.Cols - 1) * 16 + v.Rows * 4 : v.Cols * 4;
        return v.Elements > 1 ? (v.Elements - 1) * ((size + 15) / 16 * 16) + size : size;
    }

    static int TypeBytes(Var v) => 16 + (v.Members != null ? 28 * v.Members.Count : 0);

    static void WriteType(BinaryWriter bw, Var v, int at, Func<string, int> str)
    {
        if (v.Members != null)
        {
            bw.Write((ushort)5); bw.Write((ushort)0); bw.Write((ushort)1); bw.Write((ushort)(v.StructSize / 4));
            bw.Write((ushort)v.Elements); bw.Write((ushort)v.Members.Count); bw.Write(at + 16);
            for (int j = 0; j < v.Members.Count; j++)
            {
                bw.Write(str(v.Members[j].Name)); bw.Write(at + 16 + 12 * v.Members.Count + 16 * j); bw.Write(v.Members[j].Offset);
            }
            foreach (var m in v.Members) WriteType(bw, m, 0, str);
            return;
        }
        int cls = v.Matrix ? 3 : v.Cols > 1 ? 1 : 0;
        bw.Write((ushort)cls); bw.Write((ushort)SvType(v.Type)); bw.Write((ushort)(v.Matrix ? v.Rows : 1)); bw.Write((ushort)v.Cols);
        bw.Write((ushort)v.Elements); bw.Write((ushort)0); bw.Write(0);
    }

    public static byte[] Build(ParamModel m, Decls d)
    {
        var cbufs = new List<CBuf>();
        var cbufRegs = new List<int>();
        foreach (var (reg, regs) in d.CBufs)
        {
            string name = m.CBufBindings.TryGetValue(reg, out var n) ? n : $"cb{reg}";
            var src = m.CBufs.TryGetValue(name, out var cb) ? cb : new CBuf { Name = name };
            var copy = new CBuf { Name = name, Size = Math.Max(src.Size, regs * 16) };
            copy.Vars.AddRange(src.Vars);
            Pad(copy, regs, $"hlslcc_pad_cb{reg}_");
            copy.Vars.Sort((a, b) => a.Offset.CompareTo(b.Offset));
            cbufs.Add(copy);
            cbufRegs.Add(reg);
        }

        var res = new List<(string name, int type, int ret, int dim, uint samples, int bind, int flags)>();
        for (int i = 0; i < cbufs.Count; i++) res.Add((cbufs[i].Name, 0, 0, 0, 0, cbufRegs[i], 0));
        foreach (var (reg, (dim, ret, samples, kind, stride)) in d.Resources)
        {
            string name = kind == 0
                ? (m.Textures.TryGetValue(reg, out var t) ? t.Name : $"t{reg}")
                : (m.Buffers.TryGetValue(reg, out var b) ? b.Name : $"t{reg}");
            int type = kind switch { 1 => 7, 2 => 5, _ => 2 };
            bool ms = dim is 4 or 9;
            res.Add((name, type, kind == 0 ? Math.Max(ret, 1) : 6, SrvDim[Math.Min(dim, 12)], kind == 0 && !ms ? 0xFFFFFFFF : (uint)samples, reg, kind == 0 ? 0xC : 0));
            if (kind == 2) cbufs.Add(ElementLayout(name, stride));
        }
        foreach (var (reg, comparison) in d.Samplers)
        {
            var tex = m.Textures.Values.FirstOrDefault(t => t.Sampler == reg && t.Name != null);
            string name = tex.Name != null ? "sampler" + tex.Name : m.InlineSamplers.ContainsKey(reg) ? $"inlineSampler{reg}" : $"s{reg}";
            res.Add((name, 3, 0, 0, 0, reg, comparison ? 2 : 0));
        }
        foreach (var (reg, (kind, stride)) in d.Uavs)
        {
            string name = m.Uavs.TryGetValue(reg, out var u) ? u.Name : $"u{reg}";
            res.Add((name, kind switch { 1 => 8, 2 => 6, _ => 4 }, 5, 4, 0, reg, 0));
            if (kind == 2) cbufs.Add(ElementLayout(name, stride));
        }

        int varStride = d.Major >= 5 ? 40 : 24;
        int off = 28;
        int resOff = off; off += res.Count * 32;
        int cbOff = off; off += cbufs.Count * 24;
        var varOffs = new int[cbufs.Count];
        for (int i = 0; i < cbufs.Count; i++) { varOffs[i] = off; off += cbufs[i].Vars.Count * varStride; }
        var typeOffs = new List<int>();
        foreach (var cb in cbufs) foreach (var v in cb.Vars) { typeOffs.Add(off); off += TypeBytes(v); }

        var strings = new MemoryStream();
        var stringOffs = new Dictionary<string, int>();
        int Str(string s)
        {
            if (!stringOffs.TryGetValue(s, out var o))
            {
                stringOffs[s] = o = off + (int)strings.Length;
                strings.Write(Encoding.UTF8.GetBytes(s));
                strings.WriteByte(0);
            }
            return o;
        }

        var w = new MemoryStream();
        var bw = new BinaryWriter(w);
        bw.Write(cbufs.Count); bw.Write(cbOff); bw.Write(res.Count); bw.Write(resOff);
        bw.Write((d.ProgramType << 16) | (d.Major << 8) | d.Minor); bw.Write(0); bw.Write(Str("bundle-surgery"));
        foreach (var (name, type, ret, dim, samples, bind, flags) in res)
        {
            bw.Write(Str(name)); bw.Write(type); bw.Write(ret); bw.Write(dim); bw.Write(samples); bw.Write(bind); bw.Write(1); bw.Write(flags);
        }
        for (int i = 0; i < cbufs.Count; i++)
        {
            bw.Write(Str(cbufs[i].Name)); bw.Write(cbufs[i].Vars.Count); bw.Write(varOffs[i]); bw.Write(cbufs[i].Size); bw.Write(0); bw.Write(0);
        }
        int ti = 0;
        foreach (var cb in cbufs)
            foreach (var v in cb.Vars)
            {
                bw.Write(Str(v.Name)); bw.Write(v.Offset); bw.Write(VarSize(v)); bw.Write(2); bw.Write(typeOffs[ti++]); bw.Write(0);
                if (d.Major >= 5) { bw.Write(-1); bw.Write(0); bw.Write(-1); bw.Write(0); }
            }
        ti = 0;
        foreach (var cb in cbufs)
            foreach (var v in cb.Vars)
                WriteType(bw, v, typeOffs[ti++], Str);
        bw.Flush();
        if (w.Length != off) throw new InvalidOperationException($"RDEF layout mismatch: {w.Length} != {off}");
        strings.WriteTo(w);
        while (w.Length % 4 != 0) w.WriteByte(0);
        return w.ToArray();
    }

    // Every component of every declared register must belong to some
    // variable: HLSLcc looks each constant buffer access up by offset and does
    // not check for a miss.
    static void Pad(CBuf cb, int regs, string prefix)
    {
        var covered = new bool[regs * 4];
        foreach (var v in cb.Vars)
        {
            int size = VarSize(v);
            for (int b = v.Offset; b < v.Offset + size && b / 4 < covered.Length; b += 4) covered[b / 4] = true;
        }
        for (int r = 0; r < regs; r++)
        {
            bool none = !covered[4 * r] && !covered[4 * r + 1] && !covered[4 * r + 2] && !covered[4 * r + 3];
            if (none)
            {
                int end = r;
                while (end + 1 < regs && !covered[4 * (end + 1)] && !covered[4 * (end + 1) + 1] && !covered[4 * (end + 1) + 2] && !covered[4 * (end + 1) + 3]) end++;
                int n = end - r + 1;
                cb.Vars.Add(new Var { Name = $"{prefix}{r}", Offset = r * 16, Type = 0, Cols = 4, Elements = n > 1 ? n : 0 });
                r = end;
                continue;
            }
            for (int c = 0; c < 4; c++)
                if (!covered[4 * r + c]) cb.Vars.Add(new Var { Name = $"{prefix}{r}_{c}", Offset = r * 16 + c * 4, Type = 0, Cols = 1 });
        }
    }
}

static class Dxbc
{
    public static byte[] WithChunk(byte[] dxbc, string fourcc, byte[] data)
    {
        int count = BitConverter.ToInt32(dxbc, 28);
        var chunks = new List<byte[]>();
        var head = new byte[8 + data.Length];
        Encoding.ASCII.GetBytes(fourcc).CopyTo(head, 0);
        BitConverter.GetBytes(data.Length).CopyTo(head, 4);
        data.CopyTo(head, 8);
        chunks.Add(head);
        for (int i = 0; i < count; i++)
        {
            int at = BitConverter.ToInt32(dxbc, 32 + 4 * i);
            if (Encoding.ASCII.GetString(dxbc, at, 4) == fourcc) continue;
            int size = BitConverter.ToInt32(dxbc, at + 4);
            chunks.Add(dxbc.AsSpan(at, 8 + size).ToArray());
        }
        int header = 32 + 4 * chunks.Count;
        int total = header + chunks.Sum(c => c.Length);
        var result = new byte[total];
        dxbc.AsSpan(0, 24).CopyTo(result);
        BitConverter.GetBytes(total).CopyTo(result, 24);
        BitConverter.GetBytes(chunks.Count).CopyTo(result, 28);
        int pos = header;
        for (int i = 0; i < chunks.Count; i++)
        {
            BitConverter.GetBytes(pos).CopyTo(result, 32 + 4 * i);
            chunks[i].CopyTo(result, pos);
            pos += chunks[i].Length;
        }
        return result;
    }
}
