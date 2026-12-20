using AssetsTools.NET;
using AssetsTools.NET.Extra;

namespace BundleSurgery;

// Moves streamed texture pixels back into their objects.
//
// A desktop build keeps a texture's pixels in a .resS beside its serialized
// file (a bundle: a .resS node inside the bundle) and the object holds only
// where they are (m_StreamData). Unity's Android players before 2018.3 have no
// pump for the uploads such a texture starts when it is loaded off the main
// thread: AsyncUploadManager::TimeSlicedUpdate is empty in their libunity, so
// a scene or bundle load that meets one waits for it for ever
// (PreloadManager::WaitForAllAsyncOperationsToComplete). Their own builds
// write the pixels inline. This does the same: "image data" gets the bytes,
// m_StreamData is emptied, and nothing is decoded or re-encoded.
//
// Only for the engine lines that need it (core/unity/engines/<line>.json
// "inlineStreamedTextures"); a newer player streams these just fine.
internal static class InlineTextures
{
    // Every texture class of those engines that can stream: Texture2D (and
    // Cubemap, which is one), Texture3D, Texture2DArray, CubemapArray.
    static readonly int[] TextureClasses =
    {
        (int)AssetClassID.Texture2D, (int)AssetClassID.Cubemap, (int)AssetClassID.Texture3D,
        (int)AssetClassID.Texture2DArray, (int)AssetClassID.CubemapArray,
    };

    // Where a streamed texture's bytes are: an open reader and the absolute
    // offset in it. The reader is shared with whatever else reads the source,
    // so its position is put back after every read.
    internal delegate (AssetsFileReader reader, long offset)? StreamSource(string path, ulong offset, uint size);

    // Inlines every streamed texture of one serialized file. The pixels are
    // read only when the file is written, one texture at a time, so a file
    // with hundreds of megabytes of them never holds them all at once.
    // Returns how many were inlined; the names of the streams they came from
    // go into [usedStreams].
    internal static int Inline(AssetsManager manager, AssetsFileInstance afile, StreamSource source, ISet<string> usedStreams)
    {
        int count = 0;
        foreach (var cls in TextureClasses)
        {
            foreach (var info in afile.file.GetAssetsOfType(cls))
            {
                var bf = manager.GetBaseField(afile, info);
                if (bf == null) continue;
                var stream = bf["m_StreamData"];
                var image = bf["image data"];
                if (stream.IsDummy || image.IsDummy) continue;
                string path = stream["path"].AsString;
                ulong offset = AsULong(stream["offset"]);
                uint size = (uint)AsULong(stream["size"]);
                if (string.IsNullOrEmpty(path) || size == 0) continue;

                var at = source(path, offset, size)
                    ?? throw new IOException($"texture {info.PathId}: its stream {path} is not here");
                usedStreams.Add(path);

                stream["path"].AsString = "";
                SetZero(stream["offset"]);
                SetZero(stream["size"]);
                info.Replacer = new InlinedTexture(bf, image, at.reader, at.offset, size);
                count++;
            }
        }
        return count;
    }

    // `inline-textures <serialized-file>...`: a player's own data files, in
    // place. Their streams are files beside them, named by the path the
    // texture records (relative to the data folder, as Unity writes it).
    public static int RunFiles(IEnumerable<string> files)
    {
        int failed = 0;
        foreach (var path in files)
        {
            try
            {
                int n = InlineFile(path);
                Console.Error.WriteLine($"  {Path.GetFileName(path)}: {n} texture(s) inlined");
            }
            catch (Exception e)
            {
                failed++;
                Console.Error.WriteLine($"  ✗ {Path.GetFileName(path)}: {e.Message}");
            }
        }
        return failed > 0 ? 1 : 0;
    }

    static int InlineFile(string path)
    {
        path = Path.GetFullPath(path);
        var dir = Path.GetDirectoryName(path)!;
        var manager = new AssetsManager();
        manager.LoadClassPackage(Surgery.ClassDataPath);
        var afile = manager.LoadAssetsFile(path);
        manager.LoadClassDatabaseFromPackage(afile.file.Metadata.UnityVersion);

        var readers = new Dictionary<string, AssetsFileReader>(StringComparer.Ordinal);
        try
        {
            var used = new HashSet<string>(StringComparer.Ordinal);
            int n = Inline(manager, afile, (streamPath, offset, _) =>
            {
                var file = Path.Combine(dir, streamPath.Replace('\\', '/'));
                if (!File.Exists(file)) return null;
                if (!readers.TryGetValue(file, out var r))
                    readers[file] = r = new AssetsFileReader(File.OpenRead(file));
                return (r, (long)offset);
            }, used);
            if (n == 0) return 0;

            var tmp = path + ".tmp";
            using (var fs = File.Create(tmp))
            using (var writer = new AssetsFileWriter(fs))
                afile.file.Write(writer);
            manager.UnloadAll();
            File.Delete(path);
            File.Move(tmp, path);
            return n;
        }
        finally
        {
            foreach (var r in readers.Values) r.Close();
            manager.UnloadAll();
        }
    }

    // A bundle's streams are its own nodes: "archive:/CAB-x/CAB-x.resS" is
    // the node CAB-x.resS. Returns the reader and offset for [StreamSource].
    internal static StreamSource BundleSource(AssetBundleFile bundle) => (path, offset, size) =>
    {
        int index = bundle.GetFileIndex(path[(path.LastIndexOf('/') + 1)..]);
        if (index < 0) return null;
        bundle.GetFileRange(index, out long start, out long length);
        if ((long)offset + size > length) return null;
        return (bundle.DataReader, start + (long)offset);
    };

    static ulong AsULong(AssetTypeValueField f) => f.Value.ValueType switch
    {
        AssetValueType.UInt64 => f.AsULong,
        AssetValueType.Int64 => (ulong)f.AsLong,
        AssetValueType.Int32 => (ulong)f.AsInt,
        _ => f.AsUInt,
    };

    static void SetZero(AssetTypeValueField f)
    {
        switch (f.Value.ValueType)
        {
            case AssetValueType.UInt64: f.AsULong = 0; break;
            case AssetValueType.Int64: f.AsLong = 0; break;
            case AssetValueType.Int32: f.AsInt = 0; break;
            default: f.AsUInt = 0; break;
        }
    }

    // Writes the texture with its pixels read from the stream at that moment.
    // Serialized on its own (WriteToByteArray), not straight into the file's
    // writer, because a field's alignment is relative to the object's start.
    sealed class InlinedTexture : IContentReplacer
    {
        readonly AssetTypeValueField baseField;
        readonly AssetTypeValueField image;
        readonly AssetsFileReader reader;
        readonly long offset;
        readonly uint size;

        public InlinedTexture(AssetTypeValueField baseField, AssetTypeValueField image, AssetsFileReader reader, long offset, uint size)
        {
            this.baseField = baseField;
            this.image = image;
            this.reader = reader;
            this.offset = offset;
            this.size = size;
        }

        public void Write(AssetsFileWriter writer)
        {
            byte[] pixels;
            lock (reader)
            {
                long was = reader.Position;
                reader.Position = offset;
                pixels = reader.ReadBytes((int)size);
                reader.Position = was;
            }
            if (pixels.Length != size) throw new IOException($"stream ended {size - pixels.Length} bytes early");
            image.AsByteArray = pixels;
            writer.Write(baseField.WriteToByteArray());
            image.AsByteArray = Array.Empty<byte>();
        }

        public bool HasPreview() => false;
        public Stream GetPreviewStream() => throw new NotSupportedException();
        public ContentReplacerType GetReplacerType() => ContentReplacerType.AddOrModify;
    }
}
