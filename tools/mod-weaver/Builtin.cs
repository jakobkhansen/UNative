using Mono.Cecil;

namespace ModWeaver;

/// <summary>
/// A game's own weaves: patches that are part of the port's build of that game
/// rather than part of somebody's mod folder.
///
/// They are not part of this tool's source. Each game keeps them in
/// games/&lt;name&gt;/mod-weaves/*.cs, the csproj compiles them in, and they
/// register themselves by implementing this interface -- so the rest of the
/// tool names no game. Silksong's aspect-range gate is the worked example.
/// </summary>
internal interface IBuiltinWeaves
{
    /// <summary>The game's id, as in its game.json.</summary>
    string GameId { get; }

    /// <summary>
    /// Applies the game's weaves to the staged assembly set, one note per
    /// weave for the build log. May throw; <see cref="Builtin.Apply"/> turns
    /// that into a note.
    /// </summary>
    void Apply(string assemblies, List<string> notes);
}

/// <summary>
/// `ModWeaver builtin --game &lt;id&gt;`: the registered game's weaves.
///
/// ── why they are woven rather than patched at runtime ──────────────────────
///
/// What they change is baked into IL (Silksong's aspect clamp, for example, is
/// a pair of constants), and by the time the game runs there is no IL left --
/// il2cpp has turned it into C++ and then into a .so. The only moment it can
/// be changed is the one this tool already owns: after the depot's assemblies
/// are staged and before il2cpp is handed them.
///
/// ── how they fail ──────────────────────────────────────────────────────────
///
/// Into stock behaviour. A weave whose anchor is not found -- because the game
/// was updated and the method moved -- writes nothing and the build continues.
/// A missing frill must never cost somebody a game that boots, so nothing here
/// throws.
/// </summary>
internal static class Builtin
{
    public static IReadOnlyDictionary<string, IBuiltinWeaves> Registered { get; } =
        typeof(IBuiltinWeaves).Assembly.GetTypes()
            .Where(t => t.IsClass && !t.IsAbstract && typeof(IBuiltinWeaves).IsAssignableFrom(t))
            .Select(t => (IBuiltinWeaves)Activator.CreateInstance(t)!)
            .ToDictionary(w => w.GameId, StringComparer.Ordinal);

    /// <summary>
    /// Applies <paramref name="gameId"/>'s weaves to the staged assembly set.
    /// Returns what happened, one line per weave, for the build log. Never
    /// throws: see the class comment.
    /// </summary>
    public static List<string> Apply(string gameId, string assemblies)
    {
        var notes = new List<string>();
        if (!Registered.TryGetValue(gameId, out var weaves))
        {
            notes.Add($"no built-in weaves for game \"{gameId}\"");
            return notes;
        }
        try
        {
            weaves.Apply(assemblies, notes);
        }
        catch (Exception e)
        {
            notes.Add($"{gameId}: not applied ({e.GetType().Name}: {e.Message})");
        }
        return notes;
    }

    /// <summary>
    /// Reads <paramref name="file"/> from the staged set, runs
    /// <paramref name="weave"/> on it and writes it back if the weave says it
    /// changed something. Every failure is a note prefixed with
    /// <paramref name="label"/>, never an exception.
    /// </summary>
    public static void Rewrite(
        string assemblies, string file, string label,
        Func<AssemblyDefinition, List<string>, bool> weave, List<string> notes)
    {
        var path = Path.Combine(assemblies, file);
        if (!File.Exists(path))
        {
            notes.Add($"{label}: no {file} in the staged set; skipped");
            return;
        }

        var resolver = new StagedResolver(assemblies);
        AssemblyDefinition assembly;
        try
        {
            assembly = AssemblyDefinition.ReadAssembly(path, new ReaderParameters
            {
                // In memory, so the file can be written back to the same path.
                InMemory = true,
                AssemblyResolver = resolver,
            });
        }
        catch (Exception e)
        {
            notes.Add($"{label}: cannot read {file} ({e.GetType().Name}); skipped");
            return;
        }

        bool changed;
        try
        {
            changed = weave(assembly, notes);
        }
        catch (Exception e)
        {
            notes.Add($"{label}: not applied ({e.GetType().Name}: {e.Message})");
            return;
        }

        if (!changed) return;

        try
        {
            assembly.Write(path);
            notes.Add($"{label}: {file} rewritten");
        }
        catch (Exception e)
        {
            notes.Add($"{label}: could not write {file} ({e.GetType().Name}: {e.Message})");
        }
    }
}
