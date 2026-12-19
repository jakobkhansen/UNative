using System.Buffers.Binary;
using System.Text;

namespace BundleSurgery;

sealed class UnityFsBundle
{
    public const uint CompressionMask = 0x3F, BlocksInfoAtEnd = 0x80, PaddingAtStart = 0x200;
    const int BlockSize = 128 * 1024;

    public readonly record struct Block(uint Uncompressed, uint Compressed, ushort Flags);
    public readonly record struct Node(long Offset, long Size, uint Flags, string Path);

    public string Signature = "", Generation = "", Engine = "";
    public uint Version, Flags;
    public byte[] Hash = new byte[16];
    public List<Block> Blocks = new();
    public List<Node> Nodes = new();
    public long DataOffset;

    public static UnityFsBundle Read(Stream s)
    {
        var b = new UnityFsBundle();
        s.Position = 0;
        b.Signature = CString(s);
        if (b.Signature != "UnityFS") throw new InvalidDataException($"not a UnityFS bundle ({b.Signature})");
        b.Version = BinaryPrimitives.ReadUInt32BigEndian(Exactly(s, 4));
        b.Generation = CString(s);
        b.Engine = CString(s);
        var head = Exactly(s, 20);
        long total = BinaryPrimitives.ReadInt64BigEndian(head);
        uint infoCompressed = BinaryPrimitives.ReadUInt32BigEndian(head.AsSpan(8));
        uint infoSize = BinaryPrimitives.ReadUInt32BigEndian(head.AsSpan(12));
        b.Flags = BinaryPrimitives.ReadUInt32BigEndian(head.AsSpan(16));
        long at = s.Position;
        if (b.Version >= 7) at = (at + 15) & ~15L;
        long infoAt = (b.Flags & BlocksInfoAtEnd) != 0 ? total - infoCompressed : at;
        b.DataOffset = (b.Flags & BlocksInfoAtEnd) != 0 ? at : at + infoCompressed;
        if ((b.Flags & PaddingAtStart) != 0) b.DataOffset = (b.DataOffset + 15) & ~15L;

        s.Position = infoAt;
        var info = Decode(Exactly(s, (int)infoCompressed), (int)infoSize, b.Flags & CompressionMask);
        int p = 0;
        b.Hash = info.AsSpan(0, 16).ToArray();
        p = 16;
        int blocks = BinaryPrimitives.ReadInt32BigEndian(info.AsSpan(p));
        p += 4;
        for (int i = 0; i < blocks; i++, p += 10)
            b.Blocks.Add(new Block(
                BinaryPrimitives.ReadUInt32BigEndian(info.AsSpan(p)),
                BinaryPrimitives.ReadUInt32BigEndian(info.AsSpan(p + 4)),
                BinaryPrimitives.ReadUInt16BigEndian(info.AsSpan(p + 8))));
        int nodes = BinaryPrimitives.ReadInt32BigEndian(info.AsSpan(p));
        p += 4;
        for (int i = 0; i < nodes; i++)
        {
            long offset = BinaryPrimitives.ReadInt64BigEndian(info.AsSpan(p));
            long size = BinaryPrimitives.ReadInt64BigEndian(info.AsSpan(p + 8));
            uint flags = BinaryPrimitives.ReadUInt32BigEndian(info.AsSpan(p + 16));
            p += 20;
            int end = Array.IndexOf(info, (byte)0, p);
            b.Nodes.Add(new Node(offset, size, flags, Encoding.UTF8.GetString(info, p, end - p)));
            p = end + 1;
        }
        return b;
    }

    public static bool Retarget(string path, int target)
    {
        var tempPath = path + ".tmp";
        using (var src = File.OpenRead(path))
        {
            var bundle = Read(src);
            if ((bundle.Flags & CompressionMask) == 1 || bundle.Blocks.Any(bl => (bl.Flags & CompressionMask) == 1))
                throw new NotSupportedException("LZMA bundles are not supported");

            var starts = new long[bundle.Blocks.Count + 1];
            var fileAt = new long[bundle.Blocks.Count];
            long file = bundle.DataOffset;
            for (int i = 0; i < bundle.Blocks.Count; i++)
            {
                starts[i + 1] = starts[i] + bundle.Blocks[i].Uncompressed;
                fileAt[i] = file;
                file += bundle.Blocks[i].Compressed;
            }

            var decoded = new Dictionary<int, byte[]>();
            var changed = new HashSet<int>();
            byte[] BlockData(int i)
            {
                if (decoded.TryGetValue(i, out var d)) return d;
                src.Position = fileAt[i];
                var raw = Exactly(src, (int)bundle.Blocks[i].Compressed);
                return decoded[i] = Decode(raw, (int)bundle.Blocks[i].Uncompressed, bundle.Blocks[i].Flags & CompressionMask);
            }
            byte ReadByte(long at)
            {
                int i = Array.BinarySearch(starts, at);
                if (i < 0) i = ~i - 1;
                return BlockData(i)[at - starts[i]];
            }
            void WriteByte(long at, byte v)
            {
                int i = Array.BinarySearch(starts, at);
                if (i < 0) i = ~i - 1;
                BlockData(i)[at - starts[i]] = v;
                changed.Add(i);
            }

            foreach (var node in bundle.Nodes)
            {
                if ((node.Flags & 4) == 0 || node.Size < 64) continue;
                uint version = (uint)(ReadByte(node.Offset + 8) << 24 | ReadByte(node.Offset + 9) << 16 | ReadByte(node.Offset + 10) << 8 | ReadByte(node.Offset + 11));
                bool bigEndian = ReadByte(node.Offset + 16) != 0;
                long at = node.Offset + (version >= 22 ? 48 : 20);
                while (ReadByte(at) != 0) at++;
                at++;
                var bytes = new byte[4];
                for (int k = 0; k < 4; k++) bytes[k] = ReadByte(at + k);
                int current = bigEndian ? BinaryPrimitives.ReadInt32BigEndian(bytes) : BinaryPrimitives.ReadInt32LittleEndian(bytes);
                if (current == target) continue;
                if (bigEndian) BinaryPrimitives.WriteInt32BigEndian(bytes, target);
                else BinaryPrimitives.WriteInt32LittleEndian(bytes, target);
                for (int k = 0; k < 4; k++) WriteByte(at + k, bytes[k]);
            }
            if (changed.Count == 0) return false;

            var replaced = new Dictionary<int, byte[]>();
            foreach (int i in changed)
            {
                var (data, flags) = Encode(decoded[i], bundle.Blocks[i].Flags);
                replaced[i] = data;
                bundle.Blocks[i] = new Block(bundle.Blocks[i].Uncompressed, (uint)data.Length, flags);
            }

            using var dst = File.Create(tempPath);
            var copyBuffer = new byte[1 << 16];
            bundle.Write(dst, (i, output) =>
            {
                if (replaced.TryGetValue(i, out var data))
                {
                    output.Write(data);
                    return;
                }
                src.Position = fileAt[i];
                long left = bundle.Blocks[i].Compressed;
                while (left > 0)
                {
                    int n = src.Read(copyBuffer, 0, (int)Math.Min(copyBuffer.Length, left));
                    if (n <= 0) throw new EndOfStreamException();
                    output.Write(copyBuffer, 0, n);
                    left -= n;
                }
            });
        }
        File.Move(tempPath, path, overwrite: true);
        return true;
    }

    public static void Pack(string uncompressedPath, UnityFsBundle template, string outputPath)
    {
        using var src = File.OpenRead(uncompressedPath);
        var raw = Read(src);
        if (raw.Blocks.Any(bl => (bl.Flags & CompressionMask) != 0)) throw new InvalidDataException("bundle to pack is already compressed");
        long dataSize = raw.Blocks.Sum(bl => (long)bl.Uncompressed);

        var packed = new UnityFsBundle
        {
            Signature = template.Signature, Version = template.Version, Generation = template.Generation, Engine = template.Engine,
            Flags = template.Flags, Hash = template.Hash, Nodes = raw.Nodes,
        };
        ushort blockFlags = template.Blocks.Count > 0 ? template.Blocks[0].Flags : (ushort)3;
        var blocks = new List<byte[]>();
        src.Position = raw.DataOffset;
        for (long left = dataSize; left > 0;)
        {
            var chunk = Exactly(src, (int)Math.Min(BlockSize, left));
            left -= chunk.Length;
            var (data, flags) = Encode(chunk, blockFlags);
            packed.Blocks.Add(new Block((uint)chunk.Length, (uint)data.Length, flags));
            blocks.Add(data);
        }
        using var dst = File.Create(outputPath);
        packed.Write(dst, (i, output) => output.Write(blocks[i]));
    }

    void Write(Stream output, Action<int, Stream> writeBlock)
    {
        var info = new MemoryStream();
        Span<byte> b8 = stackalloc byte[8];
        info.Write(Hash);
        BinaryPrimitives.WriteInt32BigEndian(b8, Blocks.Count);
        info.Write(b8[..4]);
        foreach (var block in Blocks)
        {
            BinaryPrimitives.WriteUInt32BigEndian(b8, block.Uncompressed);
            info.Write(b8[..4]);
            BinaryPrimitives.WriteUInt32BigEndian(b8, block.Compressed);
            info.Write(b8[..4]);
            BinaryPrimitives.WriteUInt16BigEndian(b8, block.Flags);
            info.Write(b8[..2]);
        }
        BinaryPrimitives.WriteInt32BigEndian(b8, Nodes.Count);
        info.Write(b8[..4]);
        foreach (var node in Nodes)
        {
            BinaryPrimitives.WriteInt64BigEndian(b8, node.Offset);
            info.Write(b8);
            BinaryPrimitives.WriteInt64BigEndian(b8, node.Size);
            info.Write(b8);
            BinaryPrimitives.WriteUInt32BigEndian(b8, node.Flags);
            info.Write(b8[..4]);
            info.Write(Encoding.UTF8.GetBytes(node.Path));
            info.WriteByte(0);
        }
        var infoRaw = info.ToArray();
        byte[] infoData = (Flags & CompressionMask) is 2 or 3 ? LZ4ps.LZ4Codec.Encode64(infoRaw, 0, infoRaw.Length) : infoRaw;
        if ((Flags & CompressionMask) is not (0 or 2 or 3)) throw new NotSupportedException("bundle info compression is not LZ4");

        var header = new MemoryStream();
        header.Write(Encoding.ASCII.GetBytes(Signature));
        header.WriteByte(0);
        BinaryPrimitives.WriteUInt32BigEndian(b8, Version);
        header.Write(b8[..4]);
        header.Write(Encoding.ASCII.GetBytes(Generation));
        header.WriteByte(0);
        header.Write(Encoding.ASCII.GetBytes(Engine));
        header.WriteByte(0);
        long headerSize = header.Length + 20;
        long at = Version >= 7 ? (headerSize + 15) & ~15L : headerSize;
        bool atEnd = (Flags & BlocksInfoAtEnd) != 0;
        long data = atEnd ? at : at + infoData.Length;
        if ((Flags & PaddingAtStart) != 0) data = (data + 15) & ~15L;
        long total = data + Blocks.Sum(bl => (long)bl.Compressed) + (atEnd ? infoData.Length : 0);

        BinaryPrimitives.WriteInt64BigEndian(b8, total);
        header.Write(b8);
        BinaryPrimitives.WriteUInt32BigEndian(b8, (uint)infoData.Length);
        header.Write(b8[..4]);
        BinaryPrimitives.WriteUInt32BigEndian(b8, (uint)infoRaw.Length);
        header.Write(b8[..4]);
        BinaryPrimitives.WriteUInt32BigEndian(b8, Flags);
        header.Write(b8[..4]);

        output.Write(header.ToArray());
        while (output.Position < at) output.WriteByte(0);
        if (!atEnd) output.Write(infoData);
        while (output.Position < data) output.WriteByte(0);
        for (int i = 0; i < Blocks.Count; i++)
        {
            long before = output.Position;
            writeBlock(i, output);
            if (output.Position - before != Blocks[i].Compressed) throw new InvalidOperationException($"block {i} wrote {output.Position - before} bytes, expected {Blocks[i].Compressed}");
        }
        if (atEnd) output.Write(infoData);
        if (output.Position != total) throw new InvalidOperationException($"bundle is {output.Position} bytes, expected {total}");
    }

    static (byte[] data, ushort flags) Encode(byte[] raw, ushort flags)
    {
        if ((flags & CompressionMask) is 2 or 3)
        {
            var packed = LZ4ps.LZ4Codec.Encode64(raw, 0, raw.Length);
            if (packed.Length < raw.Length) return (packed, flags);
        }
        return (raw, (ushort)(flags & ~CompressionMask));
    }

    static byte[] Decode(byte[] data, int size, uint compression)
    {
        switch (compression)
        {
            case 0:
                if (data.Length != size) throw new InvalidDataException("uncompressed block has the wrong size");
                return data;
            case 2:
            case 3:
                var result = new byte[size];
                int n = LZ4ps.LZ4Codec.Decode64(data, 0, data.Length, result, 0, size, true);
                if (n != size) throw new InvalidDataException($"LZ4 block decoded to {n} of {size} bytes");
                return result;
            default:
                throw new NotSupportedException($"block compression {compression} is not supported");
        }
    }

    static byte[] Exactly(Stream s, int n)
    {
        var b = new byte[n];
        s.ReadExactly(b);
        return b;
    }

    static string CString(Stream s)
    {
        var bytes = new List<byte>();
        for (int c = s.ReadByte(); c > 0; c = s.ReadByte()) bytes.Add((byte)c);
        return Encoding.ASCII.GetString(bytes.ToArray());
    }
}
