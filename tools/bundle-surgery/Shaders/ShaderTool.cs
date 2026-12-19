using System.Runtime.InteropServices;
using System.Text;

namespace BundleSurgery;

sealed class ShaderToolException(string message) : Exception(message);

enum ResourceKind : uint
{
    SampledImage = 0,
    UniformBuffer = 1,
    StorageBuffer = 2,
    StorageImage = 3,
    UniformTexelBuffer = 4,
    StorageTexelBuffer = 5,
    Sampler = 6,
    Image = 7,
}

sealed record BlockMember(string Path, uint Offset, uint ArrayStride);

sealed record CompiledResource(uint Stages, ResourceKind Kind, uint Set, uint Binding, uint Dim, uint ImageFlags, uint Count, string Name)
{
    public uint BlockSize;
    public string Sampler = "";
    public readonly List<BlockMember>[] Members = [new(), new()];
}

sealed class CompiledPair
{
    public const uint FragmentDiscards = 1, VertexWritesLayer = 2, FlexibleInstancing = 4;

    public uint Flags, OutputMask;
    public byte[] Vertex = [], Fragment = [];
    public readonly List<(int Location, string Name)> Inputs = new();
    public readonly List<CompiledResource> Resources = new();
    public string Diagnostics = "";
}

static class ShaderTool
{
    const string Library = "shadertool";
    const int ExpectedVersion = 3;

    static ShaderTool()
    {
        NativeLibrary.SetDllImportResolver(typeof(ShaderTool).Assembly, (name, _, _) =>
        {
            if (name != Library) return IntPtr.Zero;
            var path = Environment.GetEnvironmentVariable("SHADERTOOL");
            if (string.IsNullOrEmpty(path)) throw new DllNotFoundException("SHADERTOOL is not set: it must name the libshadertool build to load");
            return NativeLibrary.Load(path);
        });
    }

    [DllImport(Library)]
    static extern int shadertool_version();

    [DllImport(Library)]
    static extern int shadertool_compile(byte[] vs, int vsSize, byte[] fs, int fsSize, out IntPtr result, out int resultSize);
    [DllImport(Library)]
    static extern int shadertool_compile_hlsl(byte[] vs, int vsSize, byte[] fs, int fsSize, out IntPtr result, out int resultSize);

    [DllImport(Library)]
    static extern void shadertool_free(IntPtr p);

    static readonly Lazy<int> Version = new(() =>
    {
        int v = shadertool_version();
        if (v != ExpectedVersion) throw new ShaderToolException($"libshadertool is version {v}, this build of bundle-surgery needs {ExpectedVersion}");
        return v;
    });

    public static void EnsureLoaded() => _ = Version.Value;

    public static CompiledPair Compile(byte[] vs, byte[] fs, bool hlsl = false)
    {
        EnsureLoaded();
        IntPtr ptr;
        int size;
        int code = hlsl
            ? shadertool_compile_hlsl(vs, vs.Length, fs, fs.Length, out ptr, out size)
            : shadertool_compile(vs, vs.Length, fs, fs.Length, out ptr, out size);
        var bytes = new byte[Math.Max(size, 0)];
        if (ptr != IntPtr.Zero)
        {
            if (size > 0) Marshal.Copy(ptr, bytes, 0, size);
            shadertool_free(ptr);
        }
        if (code != 0) throw new ShaderToolException(bytes.Length > 0 ? Encoding.UTF8.GetString(bytes) : $"shadertool_compile returned {code}");
        return Parse(bytes);
    }

    static CompiledPair Parse(byte[] b)
    {
        int p = 0;
        uint U() { uint v = BitConverter.ToUInt32(b, p); p += 4; return v; }
        byte[] Bytes() { int n = (int)U(); var r = b.AsSpan(p, n).ToArray(); p += n; return r; }
        string S() => Encoding.UTF8.GetString(Bytes());

        if (U() != 0x31525453) throw new ShaderToolException("libshadertool returned a record this build cannot read");
        var r = new CompiledPair { Flags = U(), OutputMask = U(), Vertex = Bytes(), Fragment = Bytes() };
        for (uint i = 0, n = U(); i < n; i++)
        {
            int location = (int)U();
            r.Inputs.Add((location, S()));
        }
        for (uint i = 0, n = U(); i < n; i++)
        {
            var resource = new CompiledResource(U(), (ResourceKind)U(), U(), U(), U(), U(), U(), S()) { Sampler = S(), BlockSize = U() };
            foreach (var members in resource.Members)
                for (uint k = 0, m = U(); k < m; k++)
                    members.Add(new BlockMember(S(), U(), U()));
            r.Resources.Add(resource);
        }
        r.Diagnostics = S();
        return r;
    }
}
