using System.Text;

namespace BundleSurgery;

internal static class CatalogPath
{
    // Repoints an Addressables catalog's content root.
    //
    // A shipped catalog does not store absolute paths. Bundle locations are
    // written as a token plus a relative path,
    //
    //   {UnityEngine.AddressableAssets.Addressables.RuntimePath}/<platform>/x.bundle
    //
    // and the token is resolved at load time. The token is stored once and
    // referenced by every location, so replacing that single string moves the
    // whole content set at once.
    //
    // Strings in the binary catalog are length-prefixed rather than
    // terminated:
    //
    //   11 00 00 00  "StandaloneLinux64"   38 00 00 00  "{UnityEngine...}"
    //
    // so a replacement of exactly the same byte length keeps the prefix valid
    // and leaves every subsequent offset untouched — no re-serialization, and
    // nothing else in the file has to be understood.
    //
    // The path is padded to length with trailing slashes, which POSIX
    // collapses, so "/data/.../aa///////" + "/x.bundle" opens the same file as
    // "/data/.../aa/x.bundle".
    public static int Patch(string inPath, string outPath, string newRoot)
    {
        const string Token = "{UnityEngine.AddressableAssets.Addressables.RuntimePath}";

        var bytes = File.ReadAllBytes(inPath);
        var tokenBytes = Encoding.ASCII.GetBytes(Token);

        var hits = new List<int>();
        for (int i = 0; i + tokenBytes.Length <= bytes.Length; i++)
        {
            bool match = true;
            for (int j = 0; j < tokenBytes.Length; j++)
                if (bytes[i + j] != tokenBytes[j]) { match = false; break; }
            if (match) hits.Add(i);
        }

        if (hits.Count == 0)
        {
            Console.Error.WriteLine($"  ✗ token not found in {inPath}");
            Console.Error.WriteLine("    (already patched, or not an Addressables binary catalog)");
            return 1;
        }

        newRoot = newRoot.TrimEnd('/');
        var rootBytes = Encoding.ASCII.GetBytes(newRoot);
        if (rootBytes.Length > tokenBytes.Length)
        {
            Console.Error.WriteLine($"  ✗ path is {rootBytes.Length} bytes, only {tokenBytes.Length} available");
            Console.Error.WriteLine("    a longer path would shift every following offset and require a full rewrite");
            return 1;
        }

        // Pad with '/' rather than spaces or NULs: the padding sits between
        // the root and the catalog's own "/<platform>/x.bundle" suffix, where
        // extra separators are simply collapsed.
        var replacement = new byte[tokenBytes.Length];
        Array.Copy(rootBytes, replacement, rootBytes.Length);
        for (int i = rootBytes.Length; i < replacement.Length; i++)
            replacement[i] = (byte)'/';

        foreach (var at in hits)
        {
            // The four bytes before the string are its length. Verifying it
            // matches turns a silent corruption into a loud failure if the
            // catalog format ever changes.
            if (at >= 4)
            {
                int declared = BitConverter.ToInt32(bytes, at - 4);
                if (declared != tokenBytes.Length)
                {
                    Console.Error.WriteLine($"  ✗ at 0x{at:x}: length prefix is {declared}, expected {tokenBytes.Length}");
                    Console.Error.WriteLine("    the catalog string encoding is not what this command assumes");
                    return 1;
                }
            }
            Array.Copy(replacement, 0, bytes, at, replacement.Length);
        }

        File.WriteAllBytes(outPath, bytes);
        Console.Error.WriteLine($"  ✓ content root → {newRoot}");
        Console.Error.WriteLine($"    {hits.Count} occurrence(s), {rootBytes.Length} bytes + {tokenBytes.Length - rootBytes.Length} padding, file size unchanged ({bytes.Length} bytes)");
        return 0;
    }
}
