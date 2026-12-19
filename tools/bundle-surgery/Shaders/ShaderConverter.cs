using AssetsTools.NET;
using AssetsTools.NET.Extra;
using System.Buffers.Binary;
using System.Collections.Concurrent;
using System.Text;

namespace BundleSurgery;

sealed class ShaderStats
{
    public int Shaders, Converted, AlreadyVulkan, Skipped, Variants, Failed, Unpaired, UnsupportedPasses, InvalidSourcePairs;
    readonly ConcurrentDictionary<string, (int count, string example)> errors = new();

    public void Fail(string shader, string message)
    {
        Interlocked.Increment(ref Failed);
        var key = message.Length > 200 ? message[..200] : message;
        errors.AddOrUpdate(key, (1, shader), (_, v) => (v.count + 1, v.example));
    }

    public void Add(ShaderStats o)
    {
        Interlocked.Add(ref Shaders, o.Shaders);
        Interlocked.Add(ref Converted, o.Converted);
        Interlocked.Add(ref AlreadyVulkan, o.AlreadyVulkan);
        Interlocked.Add(ref Skipped, o.Skipped);
        Interlocked.Add(ref Variants, o.Variants);
        Interlocked.Add(ref Failed, o.Failed);
        Interlocked.Add(ref Unpaired, o.Unpaired);
        Interlocked.Add(ref UnsupportedPasses, o.UnsupportedPasses);
        Interlocked.Add(ref InvalidSourcePairs, o.InvalidSourcePairs);
        foreach (var (k, v) in o.errors) errors.AddOrUpdate(k, v, (_, w) => (w.count + v.count, w.example));
    }

    public string Summary() =>
        $"{Shaders} shaders: {Converted} converted to Vulkan ({Variants} variants, {Failed} failed, {Unpaired} unpaired programs, " +
        $"{UnsupportedPasses} passes with unsupported stages, {InvalidSourcePairs} inconsistent source pairs omitted), {AlreadyVulkan} already Vulkan, {Skipped} with no Metal/D3D11 programs";

    public IEnumerable<string> TopErrors(int n) =>
        errors.OrderByDescending(e => e.Value.count).Take(n).Select(e => $"{e.Value.count}x {e.Key} (e.g. {e.Value.example})");
}

// Rewrites a Shader whose programs are Metal source or D3D11 bytecode into one Unity's Vulkan
// renderer loads: every vertex/fragment variant pair recompiled to SPIR-V and
// laid out the way the editor lays out its own Vulkan shaders.
static class ShaderConverter
{
    const uint D3D11 = 4, Metal = 14, Vulkan = 18;
    const int SpirvProgramType = 25;
    const int EntryVersion = 202012090;
    const int CodeHeaderSize = 176;
    const uint CodeFlags = 0x02000060;
    const int AttributeChannelBase = 13;
    static readonly string[] OtherStages = { "progGeometry", "progHull", "progDomain", "progRayTracing" };
    static readonly string? DumpDirectory = Environment.GetEnvironmentVariable("UNITYNATIVE_SHADER_DUMP");

    static void Dump(string shader, int pass, List<string> keywords, CompiledPair pair, string? vertex, string? fragment)
    {
        static string Safe(string s) => string.Concat(s.Select(c => char.IsLetterOrDigit(c) || c is '-' or '_' ? c : '_'));
        var variant = keywords.Count == 0 ? "none" : string.Join('+', keywords.OrderBy(k => k, StringComparer.Ordinal));
        if (variant.Length > 120) variant = variant[..80] + "_" + System.Convert.ToHexString(System.Security.Cryptography.SHA1.HashData(Encoding.UTF8.GetBytes(variant)))[..12];
        var directory = Path.Combine(DumpDirectory!, Safe(shader));
        Directory.CreateDirectory(directory);
        var stem = Path.Combine(directory, $"p{pass}_{Safe(variant)}");
        File.WriteAllBytes(stem + ".vs.smolv", pair.Vertex);
        File.WriteAllBytes(stem + ".fs.smolv", pair.Fragment);
        if (vertex != null) File.WriteAllText(stem + ".vs.hlsl", vertex);
        if (fragment != null) File.WriteAllText(stem + ".fs.hlsl", fragment);
    }

    sealed class Sub
    {
        public uint Blob, Param;
        public int[] Keywords = [];
        public long Requirements;
    }

    sealed class Stage
    {
        public byte[] Dxbc = [];
        public MetalShader? Metal;
        public ParamModel Model = new();
        public List<string> Keywords = new();
    }

    public static bool Convert(AssetTypeValueField shader, ShaderStats stats)
    {
        Interlocked.Increment(ref stats.Shaders);
        var platforms = shader["platforms"]["Array"].Children;
        int platform = platforms.FindIndex(c => c.AsUInt == Metal);
        bool metal = platform >= 0;
        if (platform < 0) platform = platforms.FindIndex(c => c.AsUInt == D3D11);
        if (platform < 0)
        {
            if (platforms.Any(c => c.AsUInt == Vulkan)) Interlocked.Increment(ref stats.AlreadyVulkan);
            else Interlocked.Increment(ref stats.Skipped);
            return false;
        }

        var job = new Job(shader["m_ParsedForm"]["m_Name"].AsString, ReadTable(shader, platform), stats, metal);
        foreach (var subShader in shader["m_ParsedForm"]["m_SubShaders"]["Array"].Children)
            foreach (var pass in subShader["m_Passes"]["Array"].Children)
                job.Pass(pass);
        WriteTable(shader, job.Table.Build());
        Interlocked.Increment(ref stats.Converted);
        return true;
    }

    sealed class Job(string name, List<byte[]> entries, ShaderStats stats, bool metal)
    {
        public readonly TableWriter Table = new();
        readonly Dictionary<(int, uint, uint), Stage?> stages = new();
        int passIndex = -1;

        public void Pass(AssetTypeValueField pass)
        {
            passIndex++;
            stages.Clear();
            var names = new Dictionary<int, string>();
            foreach (var pair in pass["m_NameIndices"]["Array"].Children) names[pair["second"].AsInt] = pair["first"].AsString;

            var vs = pass["progVertex"];
            var fs = pass["progFragment"];
            bool unsupported = OtherStages.Any(s => !pass[s].IsDummy && HasSourcePrograms(pass[s]));
            if (unsupported) Interlocked.Increment(ref stats.UnsupportedPasses);

            if (!vs.IsDummy && !fs.IsDummy)
            {
                var vsLists = vs["m_PlayerSubPrograms"]["Array"];
                var vsParams = vs["m_ParameterBlobIndices"]["Array"];
                var fsLists = fs["m_PlayerSubPrograms"]["Array"].Children;
                var fsParams = fs["m_ParameterBlobIndices"]["Array"].Children;
                var vsKnown = Known(vs, vsLists.Children);
                var fsKnown = Known(fs, fsLists);

                while (vsParams.Children.Count < vsLists.Children.Count)
                    vsParams.Children.Add(ValueBuilder.DefaultValueFieldFromArrayTemplate(vsParams));

                var plans = new List<List<(Sub v, Sub f)>>();
                for (int li = 0; li < vsLists.Children.Count; li++)
                {
                    var vSubs = Subs(vsLists.Children[li], vsParams.Children[li]);
                    var fSubs = li < fsLists.Count ? Subs(fsLists[li], li < fsParams.Count ? fsParams[li] : null) : new();
                    plans.Add(unsupported ? new() : Pair(vSubs, fSubs, vsKnown, fsKnown));
                }

                var built = Build(plans.SelectMany(p => p), vs, fs, names);
                for (int li = 0; li < plans.Count; li++)
                {
                    var produced = new List<(Sub sub, uint code, uint param)>();
                    foreach (var (v, f) in plans[li])
                    {
                        if (built[(v.Blob, v.Param, f.Blob, f.Param)] is not { } entry) continue;
                        produced.Add((new Sub
                        {
                            Keywords = v.Keywords.Union(f.Keywords).OrderBy(k => k).ToArray(),
                            Requirements = v.Requirements | f.Requirements,
                        }, Table.Add(entry.code), Table.Add(entry.param)));
                    }
                    Interlocked.Add(ref stats.Variants, produced.Count);
                    SetSubprograms(vsLists.Children[li]["Array"], produced);
                    SetUInts(vsParams.Children[li]["Array"], produced.Select(p => p.param));
                }

                var mask = vsKnown.Union(fsKnown).OrderBy(k => k).ToList();
                SetMask(vs, mask);
                SetMask(fs, mask);
                Clear(fs["m_PlayerSubPrograms"]["Array"]);
                Clear(fs["m_ParameterBlobIndices"]["Array"]);
                ClearCommon(vs);
                ClearCommon(fs);
            }

            foreach (var s in OtherStages)
            {
                var prog = pass[s];
                if (prog.IsDummy) continue;
                Clear(prog["m_PlayerSubPrograms"]["Array"]);
                Clear(prog["m_ParameterBlobIndices"]["Array"]);
                ClearCommon(prog);
            }

            var passPlatforms = pass["m_Platforms"];
            if (!passPlatforms.IsDummy && passPlatforms["Array"].Children.Count > 0) SetUInts(passPlatforms["Array"], [Vulkan]);
        }

        List<(Sub v, Sub f)> Pair(List<Sub> vs, List<Sub> fs, HashSet<int> vsKnown, HashSet<int> fsKnown)
        {
            var shared = new HashSet<int>(vsKnown);
            shared.IntersectWith(fsKnown);
            string Key(Sub s) => string.Join(',', s.Keywords.Where(shared.Contains).OrderBy(k => k));

            var byKey = new Dictionary<string, List<Sub>>();
            foreach (var f in fs)
            {
                var key = Key(f);
                if (!byKey.TryGetValue(key, out var list)) byKey[key] = list = new();
                list.Add(f);
            }
            var result = new List<(Sub, Sub)>();
            var matched = new HashSet<Sub>();
            foreach (var v in vs)
            {
                if (!byKey.TryGetValue(Key(v), out var list))
                {
                    Interlocked.Increment(ref stats.Unpaired);
                    continue;
                }
                foreach (var f in list)
                {
                    result.Add((v, f));
                    matched.Add(f);
                }
            }
            Interlocked.Add(ref stats.Unpaired, fs.Count(f => !matched.Contains(f)));
            return result;
        }

        Dictionary<(uint, uint, uint, uint), (byte[] code, byte[] param)?> Build(
            IEnumerable<(Sub v, Sub f)> wanted, AssetTypeValueField vsProg, AssetTypeValueField fsProg, Dictionary<int, string> names)
        {
            var work = new List<((uint, uint, uint, uint) key, Stage vs, Stage fs)>();
            var result = new Dictionary<(uint, uint, uint, uint), (byte[] code, byte[] param)?>();
            int pass = passIndex;
            foreach (var (v, f) in wanted)
            {
                var key = (v.Blob, v.Param, f.Blob, f.Param);
                if (result.ContainsKey(key)) continue;
                result[key] = null;
                try
                {
                    work.Add((key, StageFor(0, v, vsProg, names), StageFor(1, f, fsProg, names)));
                }
                catch (Exception e)
                {
                    stats.Fail(name, e.Message);
                }
            }

            var compiled = new (byte[] code, byte[] param)?[work.Count];
            Parallel.For(0, work.Count, i =>
            {
                var (_, vsStage, fsStage) = work[i];
                try
                {
                    CompiledPair pair;
                    string? vertex = null, fragment = null;
                    var vm = vsStage.Metal == null ? null : new MetalShader(vsStage.Metal.Source);
                    var fm = fsStage.Metal == null ? null : new MetalShader(fsStage.Metal.Source);
                    if (vm != null && fm != null)
                    {
                        var missing = MetalShader.MissingVaryings(vm, fm);
                        if (missing.Length > 0)
                        {
                            Interlocked.Increment(ref stats.InvalidSourcePairs);
                            Console.Error.WriteLine($"  omitted inconsistent source pair in {name}: vertex does not declare {string.Join(", ", missing)}");
                            return;
                        }
                        var locations = MetalShader.Locations(vm, fm);
                        vertex = vm.Translate(locations, 0);
                        fragment = fm.Translate(locations, 1);
                        pair = ShaderTool.Compile(Encoding.UTF8.GetBytes(vertex), Encoding.UTF8.GetBytes(fragment), hlsl: true);
                    }
                    else pair = ShaderTool.Compile(vsStage.Dxbc, fsStage.Dxbc);
                    var keywords = vsStage.Keywords.Concat(fsStage.Keywords.Where(k => !vsStage.Keywords.Contains(k))).ToList();
                    if (DumpDirectory != null) Dump(name, pass, keywords, pair, vertex, fragment);
                    compiled[i] = (CodeEntry(keywords, pair), ParamEntry(vsStage.Model, fsStage.Model, pair, Suffix(pair), vm, fm));
                }
                catch (Exception e)
                {
                    stats.Fail(name, e.Message);
                }
            });
            for (int i = 0; i < work.Count; i++) result[work[i].key] = compiled[i];
            return result;
        }

        Stage StageFor(int stage, Sub sub, AssetTypeValueField prog, Dictionary<int, string> names)
        {
            var key = (stage, sub.Blob, sub.Param);
            if (stages.TryGetValue(key, out var cached))
                return cached ?? throw new InvalidDataException("program could not be read");
            stages[key] = null;
            var (keywords, code) = ParseEntry(Entry(sub.Blob));
            var model = new ParamModel();
            model.AddCommon(prog["m_CommonParameters"], names);
            if (sub.Param != uint.MaxValue) model.AddBlob(Entry(sub.Param));
            if (metal)
            {
                var parsed = new Stage { Metal = new MetalShader(code), Model = model, Keywords = keywords };
                stages[key] = parsed;
                return parsed;
            }
            int at = code.AsSpan().IndexOf("DXBC"u8);
            if (at < 0 || at + 32 > code.Length) throw new InvalidDataException("no DXBC in a D3D11 program");
            int size = BitConverter.ToInt32(code, at + 24);
            if (size <= 0 || at + size > code.Length) throw new InvalidDataException("DXBC overruns its program");
            var dxbc = code.AsSpan(at, size).ToArray();
            var result = new Stage
            {
                Dxbc = Dxbc.WithChunk(dxbc, "RDEF", Rdef.Build(model, Decls.Scan(dxbc))),
                Model = model,
                Keywords = keywords,
            };
            stages[key] = result;
            return result;
        }

        byte[] Entry(uint index) =>
            index < entries.Count ? entries[(int)index] : throw new InvalidDataException($"blob index {index} is out of range");

        static bool HasSourcePrograms(AssetTypeValueField prog) =>
            prog["m_PlayerSubPrograms"]["Array"].Children.Any(l => l["Array"].Children.Any(sp => sp["m_GpuProgramType"].AsInt is >= 15 and <= 24));

        static HashSet<int> Known(AssetTypeValueField prog, List<AssetTypeValueField> lists)
        {
            var known = new HashSet<int>();
            var mask = prog["m_SerializedKeywordStateMask"];
            if (!mask.IsDummy) foreach (var k in mask["Array"].Children) known.Add(k.AsUShort);
            foreach (var list in lists)
                foreach (var sp in list["Array"].Children)
                    if (sp["m_GpuProgramType"].AsInt is >= 15 and <= 24)
                        foreach (var k in sp["m_KeywordIndices"]["Array"].Children) known.Add(k.AsUShort);
            return known;
        }

        static List<Sub> Subs(AssetTypeValueField list, AssetTypeValueField? paramList)
        {
            var subs = new List<Sub>();
            var items = list["Array"].Children;
            var indices = paramList?["Array"].Children;
            for (int k = 0; k < items.Count; k++)
            {
                var sp = items[k];
                if (sp["m_GpuProgramType"].AsInt is < 15 or > 24) continue;
                subs.Add(new Sub
                {
                    Blob = sp["m_BlobIndex"].AsUInt,
                    Param = indices != null && k < indices.Count ? indices[k].AsUInt : uint.MaxValue,
                    Keywords = sp["m_KeywordIndices"]["Array"].Children.Select(c => (int)c.AsUShort).ToArray(),
                    Requirements = sp["m_ShaderRequirements"].AsLong,
                });
            }
            return subs;
        }
    }

    internal static (List<string> keywords, byte[] code) ParseEntry(byte[] e)
    {
        int p = 24;
        int I() { int v = BinaryPrimitives.ReadInt32LittleEndian(e.AsSpan(p)); p += 4; return v; }
        var keywords = new List<string>();
        for (int n = I(), k = 0; k < n; k++)
        {
            int len = I();
            keywords.Add(Encoding.UTF8.GetString(e, p, len));
            p += (len + 3) & ~3;
        }
        int codeLength = I();
        if (codeLength < 0 || p + codeLength > e.Length) throw new InvalidDataException("program entry is truncated");
        return (keywords, e.AsSpan(p, codeLength).ToArray());
    }

    static byte[] CodeEntry(List<string> keywords, CompiledPair c)
    {
        var code = new BlobWriter();
        uint flags = CodeFlags
            | ((c.Flags & CompiledPair.FragmentDiscards) != 0 ? 0x01u : 0u)
            | ((c.Flags & CompiledPair.VertexWritesLayer) != 0 ? 0x10u : 0u);
        code.UInt(flags);
        code.Int(CodeHeaderSize + c.Fragment.Length);
        code.Int(c.Vertex.Length);
        code.Int(CodeHeaderSize);
        code.Int(c.Fragment.Length);
        for (int i = 0; i < 4 * 2 + 6; i++) code.Int(0);
        code.UInt(c.OutputMask);
        code.Raw(Murmur3.Hash128(c.Vertex));
        code.Raw(Murmur3.Hash128(c.Fragment));
        code.Raw(new byte[16 * 4]);
        if (code.Length != CodeHeaderSize) throw new InvalidOperationException("Vulkan code header is the wrong size");
        code.Raw(c.Fragment);
        code.Raw(c.Vertex);

        var channels = new List<(int source, int target)>();
        foreach (var (location, input) in c.Inputs.OrderBy(i => i.Location))
        {
            int source = SourceChannel(input);
            if (source < 0) throw new NotSupportedException($"vertex input {input} has no mesh channel");
            channels.Add((source, AttributeChannelBase + location));
        }

        var w = new BlobWriter();
        w.Int(EntryVersion);
        w.Int(SpirvProgramType);
        for (int i = 0; i < 4; i++) w.Int(0);
        w.Int(keywords.Count);
        foreach (var k in keywords) w.Str(k);
        w.Bytes(code.ToArray());
        w.Int(channels.Aggregate(0, (m, ch) => m | (1 << ch.source)));
        w.Int(channels.Count);
        foreach (var (source, target) in channels)
        {
            w.Int(source);
            w.Int(target);
        }
        return w.ToArray();
    }

    static int SourceChannel(string input)
    {
        var semantic = System.Text.RegularExpressions.Regex.Match(input,
            @"(?:^|[._])((?:POSITION|NORMAL|TANGENT|COLOR|TEXCOORD|BLENDWEIGHTS?|BLENDINDICES)\d*)$",
            System.Text.RegularExpressions.RegexOptions.IgnoreCase);
        if (semantic.Success) input = semantic.Groups[1].Value;
        var s = input.StartsWith("in_", StringComparison.Ordinal) ? input[3..] : input;
        int end = s.Length;
        while (end > 0 && char.IsDigit(s[end - 1])) end--;
        int index = end < s.Length ? int.Parse(s[end..]) : 0;
        return s[..end].ToUpperInvariant() switch
        {
            "POSITION" when index == 0 => 0,
            "NORMAL" when index == 0 => 1,
            "TANGENT" when index == 0 => 2,
            "COLOR" when index == 0 => 3,
            "TEXCOORD" when index < 8 => 4 + index,
            "BLENDWEIGHT" or "BLENDWEIGHTS" when index == 0 => 12,
            "BLENDINDICES" when index == 0 => 13,
            _ => -1,
        };
    }

    static uint Suffix(CompiledPair c)
    {
        var both = new byte[c.Vertex.Length + c.Fragment.Length];
        c.Vertex.CopyTo(both, 0);
        c.Fragment.CopyTo(both, c.Vertex.Length);
        return BinaryPrimitives.ReadUInt32LittleEndian(Murmur3.Hash128(both));
    }

    static byte[] ParamEntry(ParamModel vs, ParamModel fs, CompiledPair c, uint suffix, MetalShader? vertex = null, MetalShader? fragment = null)
    {
        var groups = new List<(string name, int used, List<Var> vars)>();
        var bindings = new List<(string name, int kind, int index, int extra, int dim)>();
        foreach (var r in c.Resources)
        {
            int index = (int)((r.Stages << 24) | (r.Set << 16) | r.Binding);
            bool inVs = (r.Stages & 0x04) != 0, inFs = (r.Stages & 0x08) != 0;
            switch (r.Kind)
            {
                case ResourceKind.UniformBuffer:
                {
                    CBuf? cb = r.Name switch
                    {
                        "VGlobals" => vs.CBufs.GetValueOrDefault("VGlobals") ?? vs.CBufs.GetValueOrDefault("$Globals"),
                        "FGlobals" or "PGlobals" => fs.CBufs.GetValueOrDefault(r.Name) ?? fs.CBufs.GetValueOrDefault("$Globals"),
                        _ => Merge(inVs ? vs.CBufs.GetValueOrDefault(r.Name) : null, inFs ? fs.CBufs.GetValueOrDefault(r.Name) : null),
                    };
                    if (cb == null) throw new InvalidDataException($"constant buffer {r.Name} is not in the program's parameters");
                    string group = ConstantBufferGroupName(r.Name, suffix);
                    groups.Add((group, Math.Max(cb.Size, (int)r.BlockSize), Relayout(cb, r)));
                    bindings.Add((group, 1, index, 0, 0));
                    break;
                }
                case ResourceKind.SampledImage:
                {
                    var t = FindTexture(inVs ? vs : null, inFs ? fs : null, r.Name);
                    if (t == null && vertex?.Textures.Contains(r.Name) != true && fragment?.Textures.Contains(r.Name) != true)
                        throw new InvalidDataException($"texture {r.Name} is absent from the program parameters and source");
                    bindings.Add((r.Name, 0, index, -1, t?.Dim ?? Dimension(r)));
                    var source = inVs ? vertex : fragment;
                    if (source != null && source.InlineSamplers.TryGetValue(r.Sampler, out var state))
                    {
                        uint sampler = MetalShader.SamplerState(state);
                        bindings.Add(("", 4, index, (int)sampler, 0));
                    }
                    break;
                }
                case ResourceKind.StorageBuffer:
                case ResourceKind.StorageImage:
                case ResourceKind.StorageTexelBuffer:
                case ResourceKind.UniformTexelBuffer:
                {
                    var uav = FindBuffer(inVs ? vs.Uavs : null, inFs ? fs.Uavs : null, r.Name);
                    var srv = FindBuffer(inVs ? vs.Buffers : null, inFs ? fs.Buffers : null, r.Name);
                    if (uav is { } u) bindings.Add((r.Name, 3, index, u.Extra, 0));
                    else if (srv is { } b) bindings.Add((r.Name, 2, index, b.Extra, 0));
                    else throw new NotSupportedException($"{r.Kind} {r.Name} is not in the program's parameters");
                    break;
                }
                default:
                    throw new NotSupportedException($"{r.Kind} {r.Name} has no Unity binding");
            }
        }

        var w = new BlobWriter();
        groups.Sort((a, b) => StringComparer.Ordinal.Compare(a.name, b.name));
        bindings.Sort((a, b) =>
        {
            int kind = a.kind.CompareTo(b.kind);
            if (kind != 0) return kind;
            int name = StringComparer.Ordinal.Compare(a.name, b.name);
            return name != 0 ? name : a.index.CompareTo(b.index);
        });
        w.Int(EntryVersion);
        w.Int(groups.Count + 1);
        w.Str("");
        w.Int(0);
        w.Int(0);
        w.Int(0);
        foreach (var (group, used, vars) in groups)
        {
            w.Str(group);
            w.Int(used);
            var plain = vars.Where(v => v.Members == null).ToList();
            w.Int(plain.Count);
            foreach (var v in plain) Param(w, v);
            var structs = vars.Where(v => v.Members != null).ToList();
            w.Int(structs.Count);
            foreach (var s in structs)
            {
                w.Str(s.Name);
                w.Int(s.Offset);
                w.Int(s.Elements);
                w.Int(s.StructSize);
                w.Int(s.Members!.Count);
                foreach (var m in s.Members) Param(w, m);
            }
        }
        w.Int(bindings.Count);
        foreach (var (bname, kind, index, extra, dim) in bindings)
        {
            w.Str(bname);
            w.Int(kind);
            w.Int(index);
            w.Int(extra);
            if (kind == 0) w.Int(dim);
        }
        return w.ToArray();

        static void Param(BlobWriter w, Var v)
        {
            w.Str(v.Name);
            w.Int(v.Type);
            w.Int(v.Rows);
            w.Int(v.Cols);
            w.Int(v.Matrix ? 1 : 0);
            w.Int(v.Elements);
            w.Int(v.Offset);
        }
    }

    static CBuf? Merge(CBuf? a, CBuf? b)
    {
        if (a == null || b == null) return a ?? b;
        var merged = new CBuf { Name = a.Name, Size = Math.Max(a.Size, b.Size) };
        merged.Vars.AddRange(MergeVars(a.Vars, b.Vars));
        return merged;
    }

    static string ConstantBufferGroupName(string name, uint suffix)
    {
        string canonical = name == "FGlobals" ? "PGlobals" : name;
        return canonical.EndsWith("Globals", StringComparison.Ordinal) ? canonical + suffix : canonical;
    }

    static List<Var> MergeVars(List<Var> a, List<Var> b)
    {
        var result = new List<Var>(a);
        foreach (var variable in b)
        {
            int index = result.FindIndex(v => v.Name == variable.Name);
            if (index < 0) { result.Add(variable); continue; }
            var previous = result[index];
            if (previous.Type != variable.Type || previous.Rows != variable.Rows ||
                previous.Cols != variable.Cols || previous.Elements != variable.Elements ||
                previous.Matrix != variable.Matrix || (previous.Members == null) != (variable.Members == null))
                throw new InvalidDataException($"shared parameter {variable.Name} differs between stages");
            if (previous.Members != null)
                result[index] = new Var
                {
                    Name = previous.Name, Offset = previous.Offset, Type = previous.Type,
                    Rows = previous.Rows, Cols = previous.Cols, Elements = previous.Elements,
                    StructSize = Math.Max(previous.StructSize, variable.StructSize), Matrix = previous.Matrix,
                    Members = MergeVars(previous.Members, variable.Members!),
                };
        }
        return result;
    }

    static List<Var> Relayout(CBuf cb, CompiledResource r)
    {
        var stages = r.Members.Where(m => m.Count > 0).Select(m => m.GroupBy(x => x.Path).ToDictionary(g => g.Key, g => g.First())).ToList();
        var result = new List<Var>();
        foreach (var v in cb.Vars)
        {
            if (Locate(stages, "", v.Name) is not { } at) continue;
            var copy = new Var { Name = v.Name, Offset = (int)at.Offset, Type = v.Type, Rows = v.Rows, Cols = v.Cols, Elements = v.Elements, StructSize = v.StructSize, Matrix = v.Matrix };
            if (v.Members != null)
            {
                if (at.ArrayStride > 0) copy.StructSize = (int)at.ArrayStride;
                copy.Members = new List<Var>();
                foreach (var m in v.Members)
                {
                    if (Locate(stages, at.Path + ".", m.Name) is not { } inner) continue;
                    copy.Members.Add(new Var { Name = m.Name, Offset = (int)inner.Offset, Type = m.Type, Rows = m.Rows, Cols = m.Cols, Elements = m.Elements, Matrix = m.Matrix });
                }
            }
            result.Add(copy);
        }
        return result;
    }

    static BlockMember? Locate(List<Dictionary<string, BlockMember>> stages, string prefix, string name)
    {
        BlockMember? found = null;
        foreach (var stage in stages)
        {
            if (!stage.TryGetValue(prefix + name, out var hit))
                hit = stage.Values.FirstOrDefault(x => x.Path.StartsWith(prefix, StringComparison.Ordinal) && IsMatrixMember(x.Path.AsSpan(prefix.Length), name));
            if (hit == null) continue;
            if (found != null && found.Offset != hit.Offset)
                throw new NotSupportedException($"{name} is at offset {found.Offset} in the vertex program and {hit.Offset} in the fragment program");
            found = hit;
        }
        return found;
    }

    static bool IsMatrixMember(ReadOnlySpan<char> path, string name)
    {
        const string prefix = "hlslcc_mtx";
        if (!path.StartsWith(prefix, StringComparison.Ordinal) || !path.EndsWith(name, StringComparison.Ordinal)) return false;
        var dims = path[prefix.Length..^name.Length];
        int x = dims.IndexOf('x');
        return x > 0 && x < dims.Length - 1 && int.TryParse(dims[..x], out _) && int.TryParse(dims[(x + 1)..], out _);
    }

    static TextureParam? FindTexture(ParamModel? vs, ParamModel? fs, string name)
    {
        foreach (var m in new[] { vs, fs })
            if (m != null)
                foreach (var t in m.Textures.Values)
                    if (t.Name == name) return t;
        return null;
    }

    static BufferParam? FindBuffer(Dictionary<int, BufferParam>? vs, Dictionary<int, BufferParam>? fs, string name)
    {
        foreach (var d in new[] { vs, fs })
            if (d != null)
                foreach (var b in d.Values)
                    if (b.Name == name) return b;
        return null;
    }

    static int Dimension(CompiledResource r)
    {
        bool arrayed = (r.ImageFlags & 1) != 0, ms = (r.ImageFlags & 2) != 0;
        int dim = r.Dim switch
        {
            2 => 3,
            3 => arrayed ? 6 : 4,
            _ => arrayed ? 5 : 2,
        };
        return (dim << 1) | (ms ? 1 : 0);
    }

    static void SetSubprograms(AssetTypeValueField array, List<(Sub sub, uint code, uint param)> subs)
    {
        var fields = new List<AssetTypeValueField>();
        foreach (var (sub, code, _) in subs)
        {
            var el = ValueBuilder.DefaultValueFieldFromArrayTemplate(array);
            el["m_BlobIndex"].AsUInt = code;
            var kw = el["m_KeywordIndices"]["Array"];
            SetUInts(kw, sub.Keywords.Select(k => (uint)k));
            el["m_ShaderRequirements"].AsLong = sub.Requirements;
            el["m_GpuProgramType"].AsSByte = SpirvProgramType;
            fields.Add(el);
        }
        array.Children = fields;
        array.AsArray = new AssetTypeArrayInfo(fields.Count);
    }

    static void SetUInts(AssetTypeValueField array, IEnumerable<uint> values)
    {
        var fields = new List<AssetTypeValueField>();
        foreach (var v in values)
        {
            var el = ValueBuilder.DefaultValueFieldFromArrayTemplate(array);
            el.AsUInt = v;
            fields.Add(el);
        }
        array.Children = fields;
        array.AsArray = new AssetTypeArrayInfo(fields.Count);
    }

    static void SetMask(AssetTypeValueField prog, List<int> keywords)
    {
        var mask = prog["m_SerializedKeywordStateMask"];
        if (!mask.IsDummy) SetUInts(mask["Array"], keywords.Select(k => (uint)k));
    }

    static void Clear(AssetTypeValueField array)
    {
        if (array.IsDummy) return;
        array.Children = new List<AssetTypeValueField>();
        array.AsArray = new AssetTypeArrayInfo(0);
    }

    static void ClearCommon(AssetTypeValueField prog)
    {
        var common = prog["m_CommonParameters"];
        if (common.IsDummy) return;
        foreach (var child in common.Children)
            if (child.Children.Count > 0 && child.Children[0].FieldName == "Array") Clear(child["Array"]);
    }

    static List<uint> Values(AssetTypeValueField f) =>
        f.Children.Count > 0 && f.Children[0].FieldName == "Array"
            ? f["Array"].Children.Select(c => c.AsUInt).ToList()
            : new List<uint> { f.AsUInt };

    internal static List<byte[]> ReadTable(AssetTypeValueField shader, int platform)
    {
        var blob = shader["compressedBlob"]["Array"].AsByteArray;
        var offsets = Values(shader["offsets"]["Array"].Children[platform]);
        var compressed = Values(shader["compressedLengths"]["Array"].Children[platform]);
        var decompressed = Values(shader["decompressedLengths"]["Array"].Children[platform]);
        var segments = new byte[offsets.Count][];
        for (int s = 0; s < segments.Length; s++)
        {
            segments[s] = new byte[decompressed[s]];
            int n = LZ4ps.LZ4Codec.Decode64(blob, (int)offsets[s], (int)compressed[s], segments[s], 0, segments[s].Length, true);
            if (n != segments[s].Length) throw new InvalidDataException($"shader blob segment {s} decompressed to {n} of {segments[s].Length} bytes");
        }
        var head = segments[0];
        int count = BitConverter.ToInt32(head, 0);
        var entries = new List<byte[]>(count);
        for (int i = 0; i < count; i++)
        {
            int off = BitConverter.ToInt32(head, 4 + 12 * i), len = BitConverter.ToInt32(head, 8 + 12 * i), seg = BitConverter.ToInt32(head, 12 + 12 * i);
            if (seg < 0 || seg >= segments.Length || off < 0 || len < 0 || off + len > segments[seg].Length)
                throw new InvalidDataException($"shader blob entry {i} is out of range");
            entries.Add(segments[seg].AsSpan(off, len).ToArray());
        }
        return entries;
    }

    static void WriteTable(AssetTypeValueField shader, byte[] segment)
    {
        var compressed = LZ4ps.LZ4Codec.Encode64(segment, 0, segment.Length);
        SetUInts(shader["platforms"]["Array"], [Vulkan]);
        SetNested(shader["offsets"]["Array"], 0);
        SetNested(shader["compressedLengths"]["Array"], (uint)compressed.Length);
        SetNested(shader["decompressedLengths"]["Array"], (uint)segment.Length);
        if (!shader["stageCounts"].IsDummy) SetUInts(shader["stageCounts"]["Array"], [1u]);
        shader["compressedBlob"]["Array"].AsByteArray = compressed;
    }

    static void SetNested(AssetTypeValueField array, uint value)
    {
        var outer = array.Children.Count > 0 ? array.Children[0] : ValueBuilder.DefaultValueFieldFromArrayTemplate(array);
        if (outer.Children.Count > 0 && outer.Children[0].FieldName == "Array") SetUInts(outer["Array"], [value]);
        else outer.AsUInt = value;
        array.Children = new List<AssetTypeValueField> { outer };
        array.AsArray = new AssetTypeArrayInfo(1);
    }
}

sealed class TableWriter
{
    readonly List<byte[]> entries = new();
    readonly Dictionary<byte[], uint> seen = new(ByteArrayComparer.Instance);

    public uint Add(byte[] entry)
    {
        if (seen.TryGetValue(entry, out var index)) return index;
        index = (uint)entries.Count;
        entries.Add(entry);
        seen[entry] = index;
        return index;
    }

    public byte[] Build()
    {
        static int Align(int n) => (n + 3) & ~3;
        var w = new BlobWriter();
        w.Int(entries.Count);
        int offset = Align(4 + 12 * entries.Count);
        foreach (var e in entries)
        {
            w.Int(offset);
            w.Int(e.Length);
            w.Int(0);
            offset = Align(offset + e.Length);
        }
        w.Pad();
        foreach (var e in entries)
        {
            w.Raw(e);
            w.Pad();
        }
        return w.ToArray();
    }
}

sealed class BlobWriter
{
    readonly MemoryStream ms = new();

    public int Length => (int)ms.Length;

    public void Int(int v)
    {
        Span<byte> b = stackalloc byte[4];
        BinaryPrimitives.WriteInt32LittleEndian(b, v);
        ms.Write(b);
    }

    public void UInt(uint v) => Int(unchecked((int)v));

    public void Raw(ReadOnlySpan<byte> data) => ms.Write(data);

    public void Pad()
    {
        while (ms.Length % 4 != 0) ms.WriteByte(0);
    }

    public void Bytes(byte[] data)
    {
        Int(data.Length);
        Raw(data);
        Pad();
    }

    public void Str(string s) => Bytes(Encoding.UTF8.GetBytes(s));

    public byte[] ToArray() => ms.ToArray();
}
