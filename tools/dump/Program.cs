// MMOD-Dump: copies what's in a game's files out into a folder, readable. MMOD runs it with:
//
//   MMOD-Dump <game folder or .exe> <output folder> [--kinds scripts,textures,models,audio,text,other]
//             [--all-assemblies]
//
// Dumping only reads the game's files (never the running game), and never writes into the game's
// folder. What it wrote is listed in mmod-dump.json in the output folder (Manifest.cs).
//
// Putting edited files back (PutBack.cs) is the one thing that writes into a game's folder, and only
// when asked for by name; the game's own files are backed up first (Backups.cs):
//
//   MMOD-Dump --put-back <dump folder> [--game <game folder>] [--dry-run]
//   MMOD-Dump --restore <game folder>          (puts the game's own files back)
//
// What it does goes to standard output, one line each (UTF-8), for MMOD to show:
//
//   engine <what the game is made with>
//   progress <done> <total> <what>
//   wrote <kind> <file, relative to the output folder>
//   change <file in the dump folder that goes back into the game>    (--put-back)
//   skip <changed file in the dump folder that can't go back yet>    (--put-back)
//   note <something the user should know, e.g. what couldn't be dumped and why>
//   done <files written, put back or restored> <bytes written>
//
// On a problem that stops it, a one-line message goes to standard error and the exit code is 2.
// MMOD cancels it by ending the process.

using System.Text;

namespace MMOD.Dump;

internal static class Program
{
    public static readonly string[] AllKinds = { "scripts", "textures", "models", "audio", "text", "other" };

    private static int Main(string[] args)
    {
        Console.OutputEncoding = new UTF8Encoding(false);
        try
        {
            if (args.Length > 0 && (args[0] == "--put-back" || args[0] == "--restore")) return Change(args);
            var positional = new List<string>();
            var kinds = new HashSet<string>(AllKinds);
            var allAssemblies = false;
            for (var i = 0; i < args.Length; ++i)
            {
                if (args[i] == "--kinds" && i + 1 < args.Length)
                {
                    kinds = new HashSet<string>(args[++i].Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries));
                    var unknown = kinds.Where(k => !AllKinds.Contains(k)).ToList();
                    if (unknown.Count > 0) return Fail($"Unknown kind {unknown[0]} (kinds: {string.Join(", ", AllKinds)}).");
                }
                else if (args[i] == "--all-assemblies") allAssemblies = true;
                else positional.Add(args[i]);
            }
            if (positional.Count != 2)
            {
                return Fail("Usage: MMOD-Dump <game folder or .exe> <output folder> [--kinds " + string.Join(",", AllKinds) +
                            "] [--all-assemblies]");
            }
            var game = Path.GetFullPath(positional[0]);
            if (File.Exists(game)) game = Path.GetDirectoryName(game)!;
            if (!Directory.Exists(game)) return Fail($"The game's folder {game} isn't there.");
            var output = Path.GetFullPath(positional[1]);
            if (IsInside(output, game)) return Fail("Pick an output folder outside the game's folder (the game's files are left as they are).");
            if (IsInside(game, output)) return Fail("The output folder can't contain the game's folder.");
            Directory.CreateDirectory(output);

            var log = new Log(output);
            var found = Games.Detect(game);
            if (found == null)
            {
                return Fail("MMOD doesn't recognise how this game was made (it knows Unity, Unreal Engine, Godot, GameMaker, RPG Maker MV/MZ and Ren'Py games). " +
                            "Pick the folder the game's .exe is in.");
            }
            log.Line($"engine {found.Description}");
            var job = new DumpJob(game, output, kinds, allAssemblies, log);
            job.Manifest.Engine = found.Description;
            job.Manifest.Game = game;
            found.Dump(job);
            job.Manifest.Save(output);
            log.Line($"done {log.Files} {log.Bytes}");
            return 0;
        }
        catch (Exception e)
        {
            return Fail($"The dump stopped: {e.Message}");
        }
    }

    // --put-back and --restore.
    private static int Change(string[] args)
    {
        var positional = new List<string>();
        string? game = null;
        var dryRun = false;
        for (var i = 1; i < args.Length; ++i)
        {
            if (args[i] == "--game" && i + 1 < args.Length) game = args[++i];
            else if (args[i] == "--dry-run") dryRun = true;
            else positional.Add(args[i]);
        }
        if (positional.Count != 1)
        {
            return Fail("Usage: MMOD-Dump --put-back <dump folder> [--game <game folder>] [--dry-run], or MMOD-Dump --restore <game folder>");
        }
        var log = new Log(positional[0]);
        try
        {
            var count = args[0] == "--put-back"
                ? PutBack.Run(Path.GetFullPath(positional[0]), game, dryRun, log)
                : PutBack.Restore(positional[0], log);
            log.Line($"done {count} 0");
            return 0;
        }
        catch (Exception e) when (e is IOException || e is UnauthorizedAccessException || e is InvalidOperationException ||
                                  e is InvalidDataException || e is NotSupportedException || e is KeyNotFoundException)
        {
            return Fail(e.Message);
        }
    }

    private static int Fail(string message)
    {
        Console.Error.WriteLine(message);
        return 2;
    }

    // Whether `path` is `folder` or somewhere in it.
    public static bool IsInside(string path, string folder)
    {
        var p = Path.TrimEndingDirectorySeparator(Path.GetFullPath(path)) + Path.DirectorySeparatorChar;
        var f = Path.TrimEndingDirectorySeparator(Path.GetFullPath(folder)) + Path.DirectorySeparatorChar;
        return p.StartsWith(f, StringComparison.OrdinalIgnoreCase);
    }
}

// What's said to MMOD, and what was written.
internal sealed class Log
{
    private readonly string output_;
    private readonly object lock_ = new();
    public long Files { get; private set; }
    public long Bytes { get; private set; }

    public Log(string output) => output_ = output;

    public void Line(string text)
    {
        lock (lock_)
        {
            Console.Out.WriteLine(text.Replace('\r', ' ').Replace('\n', ' '));
            Console.Out.Flush();
        }
    }

    public void Progress(int done, int total, string what) => Line($"progress {done} {total} {what}");
    public void Note(string text) => Line($"note {text}");

    // A file written: counted and said.
    public void Wrote(string kind, string file)
    {
        long size = 0;
        try { size = new FileInfo(file).Length; } catch (IOException) { }
        lock (lock_)
        {
            ++Files;
            Bytes += size;
        }
        Line($"wrote {kind} {Path.GetRelativePath(output_, file)}");
    }

    // Every file in a folder written by something else (e.g. a decompiled project).
    public void WroteFolder(string kind, string folder)
    {
        foreach (var file in Directory.EnumerateFiles(folder, "*", SearchOption.AllDirectories)) Wrote(kind, file);
    }
}

internal sealed record DumpJob(string Game, string Output, HashSet<string> Kinds, bool AllAssemblies, Log Log)
{
    public DumpManifest Manifest { get; } = new();
    public bool Wants(string kind) => Kinds.Contains(kind);
}

internal abstract class GameFiles
{
    public abstract string Description { get; }
    public abstract void Dump(DumpJob job);
}

internal static class Games
{
    public static GameFiles? Detect(string folder)
    {
        // Unity: <Name>_Data next to <Name>.exe, with the game's data files in it.
        foreach (var data in Directory.EnumerateDirectories(folder, "*_Data"))
        {
            if (!File.Exists(Path.Combine(data, "globalgamemanagers")) && !File.Exists(Path.Combine(data, "data.unity3d")) &&
                !Directory.Exists(Path.Combine(data, "Managed")) && !Directory.Exists(Path.Combine(data, "il2cpp_data")) &&
                !Directory.EnumerateFiles(data, "*.assets").Any())
            {
                continue;
            }
            return new UnityGame(folder, data);
        }
        // Godot: a .pck next to the .exe, or the pack inside the .exe (at its end).
        foreach (var file in Directory.EnumerateFiles(folder, "*.pck").Concat(Directory.EnumerateFiles(folder, "*.exe")))
        {
            GodotPack? pack;
            try
            {
                pack = GodotPack.Open(file);
            }
            catch (IOException)
            {
                continue;
            }
            if (pack != null) return new GodotGame(pack);
        }
        // Unreal Engine: <Game>/Content/Paks with .pak or .utoc containers in it.
        if (UnrealGame.Find(folder) is { } unreal) return unreal;
        // RPG Maker MV/MZ: data/System.json and the engine's js/ (in www/ for MV).
        if (RpgMakerGame.Find(folder) is { } rpgMaker) return rpgMaker;
        // Ren'Py: game/ (with .rpa archives or scripts) next to renpy/.
        if (RenPyGame.Find(folder) is { } renPy) return renPy;
        // GameMaker: data.win next to the .exe.
        return GameMakerGame.Find(folder);
    }
}
