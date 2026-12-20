using AssetsTools.NET;
using AssetsTools.NET.Extra;
using System.Text;

namespace BundleSurgery;

// What every command that opens a Unity file shares.
internal static class Surgery
{
    // classdata.tpk sits next to the assembly, so resolve it from there rather
    // than from the working directory. Callers run this tool from wherever the
    // content happens to be -- on the device it is driven from the app's data
    // directory -- and a bare relative path silently turns every bundle into a
    // "could not find file" failure.
    public static string ClassDataPath { get; } = Path.Combine(
        AppContext.BaseDirectory, "classdata.tpk");

    public const int AndroidBuildTarget = 13;

    public static AssetsManager NewManager()
    {
        var manager = new AssetsManager();
        manager.LoadClassPackage(ClassDataPath);
        return manager;
    }

    // Don't infer the container type from the extension: a player image has
    // SerializedFiles named `globalgamemanagers` and `level0` with no
    // extension at all. UnityFS bundles are identified by their magic.
    public static bool IsBundle(string path)
    {
        using var probe = File.OpenRead(path);
        var magic = new byte[7];
        return probe.Read(magic, 0, 7) == 7 && Encoding.ASCII.GetString(magic) == "UnityFS";
    }

    public static void Replace(string tempPath, string path)
    {
        if (File.Exists(path)) File.Delete(path);
        File.Move(tempPath, path);
    }

    public static (AssetsManager manager, AssetsFileInstance afile, AssetFileInfo info) LoadAsset(string path, int classId)
    {
        var manager = NewManager();
        var afile = manager.LoadAssetsFile(path);
        manager.LoadClassDatabaseFromPackage(afile.file.Metadata.UnityVersion);
        var info = afile.file.GetAssetsOfType((AssetClassID)classId).FirstOrDefault()
            ?? throw new InvalidOperationException($"no asset with classId {classId} in {path}");
        return (manager, afile, info);
    }

    public static void WriteInPlace(AssetsManager manager, AssetsFileInstance afile, string path)
    {
        var tempPath = path + ".tmp";
        using (var fs = File.Create(tempPath))
        using (var writer = new AssetsFileWriter(fs))
            afile.file.Write(writer);
        manager.UnloadAll();
        Replace(tempPath, path);
    }
}
