// Ren'Py games: a game/ folder (next to renpy/, the engine) with the game's files, loose or packed
// in .rpa archives. As renpy/loader.py reads them: "RPA-3.0 <index offset, 16 hex digits> <key, 8 hex
// digits>\n" (RPA-2.0: no key), and at the index offset a zlib-compressed pickle: {name: [(offset ^
// key, length ^ key[, prefix]), ...]}, a file being its prefix bytes, then its parts. The pickle is
// read as data only (Pickle.cs).
//
// Ren'Py looks for each file loose in game/ before it looks in the archives, so an edited file goes
// back as a loose file in game/ (PutBack.cs), and the archives stay as they are, except that a
// script's compiled .rpyc is taken out of its archive's index when its .rpy goes in loose (Ren'Py
// would load both). Compiled scripts (.rpyc) can't be turned back into text yet: dumped as they are.

using System.Numerics;
using System.Text;

namespace MMOD.Dump;

internal sealed class RpaArchive
{
    public sealed record Part(byte[]? Prefix, long Offset, long Length);

    public string File { get; }
    public int Version { get; private set; }
    public long Key { get; private set; }
    public long IndexOffset { get; private set; }
    public bool Python3 { get; private set; }  // the index uses Python 3's bytes
    public Dictionary<string, List<Part>> Entries { get; } = new(StringComparer.Ordinal);
    // Names kept as bytes (Python 2's str) in the index: written back as those bytes.
    private readonly Dictionary<string, byte[]> bytesNames_ = new(StringComparer.Ordinal);

    private RpaArchive(string file) => File = file;

    // The archive in `file`, or null if it isn't one (throws if it's damaged).
    public static RpaArchive? Open(string file)
    {
        using var s = System.IO.File.OpenRead(file);
        var head = new byte[40];
        var n = s.Read(head, 0, head.Length);
        var text = Encoding.ASCII.GetString(head, 0, n);
        var rpa = new RpaArchive(file);
        if (text.StartsWith("RPA-3.0 ") && n >= 33)
        {
            rpa.Version = 3;
            rpa.IndexOffset = Convert.ToInt64(text.Substring(8, 16), 16);
            rpa.Key = Convert.ToInt64(text.Substring(25, 8), 16);
        }
        else if (text.StartsWith("RPA-2.0 ") && n >= 24)
        {
            rpa.Version = 2;
            rpa.IndexOffset = Convert.ToInt64(text.Substring(8, 16), 16);
        }
        else
        {
            return null;
        }
        if (rpa.IndexOffset <= 0 || rpa.IndexOffset >= s.Length) throw new InvalidDataException($"{Path.GetFileName(file)}'s index isn't where its header says.");
        s.Position = rpa.IndexOffset;
        using var z = new System.IO.Compression.ZLibStream(s, System.IO.Compression.CompressionMode.Decompress);
        using var m = new MemoryStream();
        z.CopyTo(m);
        var bytes = m.ToArray();
        rpa.Python3 = bytes.Length >= 2 && bytes[0] == 0x80 && bytes[1] >= 3;
        if (Pickle.Read(bytes, rpa.bytesNames_) is not Dictionary<object, object?> index) throw new InvalidDataException($"{Path.GetFileName(file)}'s index isn't a list of files.");
        foreach (var (k, v) in index)
        {
            if (k is not string name || v is not List<object?> parts) continue;
            var list = new List<Part>();
            foreach (var p in parts)
            {
                if (p is not object?[] t || t.Length < 2 || t[0] is not BigInteger o || t[1] is not BigInteger l) continue;
                var prefix = t.Length >= 3 ? t[2] switch
                {
                    byte[] b => b,
                    string str => Encoding.Latin1.GetBytes(str),
                    _ => null,
                } : null;
                list.Add(new Part(prefix is { Length: > 0 } ? prefix : null, (long)(o ^ rpa.Key), (long)(l ^ rpa.Key)));
            }
            rpa.Entries[name] = list;
        }
        return rpa;
    }

    public byte[] Read(string name)
    {
        using var s = System.IO.File.OpenRead(File);
        using var m = new MemoryStream();
        foreach (var part in Entries[name])
        {
            if (part.Prefix != null) m.Write(part.Prefix);
            if (part.Offset < 0 || part.Length < 0 || part.Offset + part.Length > s.Length)
            {
                throw new InvalidDataException($"{name} isn't where the archive's index says.");
            }
            s.Position = part.Offset;
            var buffer = new byte[part.Length];
            s.ReadExactly(buffer);
            m.Write(buffer);
        }
        return m.ToArray();
    }

    // Writes `original` (a copy of this archive) to `target` without the files in `without`: the
    // files' data stays where it is, and a new index without them goes at the end.
    public void WriteWithout(string original, string target, IReadOnlySet<string> without)
    {
        using (var input = System.IO.File.OpenRead(original))
        using (var output = new FileStream(target, FileMode.Create, FileAccess.Write))
        {
            var buffer = new byte[1 << 20];
            long left = IndexOffset;
            while (left > 0)
            {
                var n = input.Read(buffer, 0, (int)Math.Min(buffer.Length, left));
                if (n <= 0) throw new EndOfStreamException();
                output.Write(buffer, 0, n);
                left -= n;
            }
            var w = new Pickle.Writer();
            w.EmptyDict();
            w.Mark();
            foreach (var (name, parts) in Entries)
            {
                if (without.Contains(name)) continue;
                if (bytesNames_.TryGetValue(name, out var raw)) w.Bytes(raw, Python3);
                else w.Text(name);
                w.EmptyList();
                w.Mark();
                foreach (var part in parts)
                {
                    w.Mark();
                    w.Integer(new BigInteger(part.Offset) ^ Key);
                    w.Integer(new BigInteger(part.Length) ^ Key);
                    if (Version >= 3) w.Bytes(part.Prefix ?? Array.Empty<byte>(), Python3);
                    w.Tuple();
                }
                w.Appends();
            }
            w.SetItems();
            var index = w.Finish();
            var newOffset = output.Position;
            using (var z = new System.IO.Compression.ZLibStream(output, System.IO.Compression.CompressionLevel.Optimal, leaveOpen: true))
            {
                z.Write(index);
            }
            output.Position = 0;
            var header = Version >= 3 ? $"RPA-3.0 {newOffset:x16} {Key:x8}\n" : $"RPA-2.0 {newOffset:x16}\n";
            output.Write(Encoding.ASCII.GetBytes(header));
        }
        // Read back: every file kept is still there.
        var check = Open(target) ?? throw new InvalidDataException("The new archive can't be read.");
        foreach (var name in Entries.Keys.Where(k => !without.Contains(k)))
        {
            if (!check.Entries.TryGetValue(name, out var parts) || parts.Count != Entries[name].Count)
            {
                throw new InvalidDataException($"The new archive lost {name}.");
            }
        }
    }
}

internal sealed class RenPyGame : GameFiles
{
    private readonly string game_;  // the game's folder
    private readonly Names names_ = new();

    private RenPyGame(string game) => game_ = game;

    public override string Description => "Ren'Py";

    public static RenPyGame? Find(string folder)
    {
        var dir = Path.Combine(folder, "game");
        if (!Directory.Exists(dir) || !Directory.Exists(Path.Combine(folder, "renpy"))) return null;
        var any = Directory.EnumerateFiles(dir, "*", SearchOption.AllDirectories)
                           .Any(f => f.EndsWith(".rpa", StringComparison.OrdinalIgnoreCase) ||
                                     f.EndsWith(".rpyc", StringComparison.OrdinalIgnoreCase) ||
                                     f.EndsWith(".rpy", StringComparison.OrdinalIgnoreCase));
        return any ? new RenPyGame(folder) : null;
    }

    private static readonly HashSet<string> Images = new(StringComparer.OrdinalIgnoreCase) { ".png", ".jpg", ".jpeg", ".webp", ".avif", ".bmp", ".gif", ".svg" };
    private static readonly HashSet<string> Sounds = new(StringComparer.OrdinalIgnoreCase) { ".ogg", ".opus", ".mp3", ".wav", ".flac", ".m4a" };
    private static readonly HashSet<string> Scripts = new(StringComparer.OrdinalIgnoreCase) { ".rpy", ".rpym", ".py" };
    private static readonly HashSet<string> Texts = new(StringComparer.OrdinalIgnoreCase) { ".json", ".txt", ".csv", ".xml", ".yaml", ".yml", ".ini" };

    private static (string Kind, string Folder) Classify(string name)
    {
        var ext = Path.GetExtension(name);
        if (Scripts.Contains(ext) || name.EndsWith("_ren.py", StringComparison.OrdinalIgnoreCase)) return ("scripts", "Scripts");
        if (Images.Contains(ext)) return ("textures", "Textures");
        if (Sounds.Contains(ext)) return ("audio", "Audio");
        if (Texts.Contains(ext)) return ("text", "Text");
        return ("other", "Files");
    }

    public override void Dump(DumpJob job)
    {
        var dir = Path.Combine(game_, "game");
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);  // as Ren'Py: loose files first
        var compiledOnly = 0;
        var failed = 0;
        string? firstError = null;
        var loose = Directory.EnumerateFiles(dir, "*", SearchOption.AllDirectories)
                             .Where(f => !f.EndsWith(".rpa", StringComparison.OrdinalIgnoreCase) &&
                                         !f.EndsWith(".mmod-new", StringComparison.OrdinalIgnoreCase) &&
                                         !Path.GetRelativePath(dir, f).StartsWith("saves", StringComparison.OrdinalIgnoreCase) &&
                                         !Path.GetRelativePath(dir, f).StartsWith("cache", StringComparison.OrdinalIgnoreCase))
                             .ToList();
        var names = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var file in loose)
        {
            var name = Path.GetRelativePath(dir, file).Replace('\\', '/');
            names.Add(name);
            seen.Add(name);
            var (kind, folder) = Classify(name);
            if (!job.Wants(kind)) continue;
            var inGame = Path.GetRelativePath(game_, file).Replace('\\', '/');
            Write(job, kind, folder, name, File.ReadAllBytes(file), DumpManifest.Put.File, inGame, inGame, DumpManifest.Sha256Of(file));
        }
        var archives = Directory.EnumerateFiles(dir, "*.rpa", SearchOption.AllDirectories)
                                .OrderBy(f => f, StringComparer.OrdinalIgnoreCase)
                                .ToList();
        foreach (var file in archives)
        {
            RpaArchive? rpa;
            try
            {
                rpa = RpaArchive.Open(file);
            }
            catch (Exception e) when (e is InvalidDataException || e is IOException || e is FormatException || e is OverflowException)
            {
                job.Log.Note($"{Path.GetFileName(file)} couldn't be read: {e.Message}");
                continue;
            }
            if (rpa == null)
            {
                job.Log.Note($"{Path.GetFileName(file)} isn't an archive MMOD knows (RPA-2.0 or RPA-3.0); some games use their own.");
                continue;
            }
            var archive = Path.GetRelativePath(game_, file).Replace('\\', '/');
            var archiveSha = DumpManifest.Sha256Of(file);
            var done = 0;
            foreach (var name in rpa.Entries.Keys.OrderBy(k => k, StringComparer.Ordinal))
            {
                if (++done % 50 == 0) job.Log.Progress(done, rpa.Entries.Count, Path.GetFileName(file));
                names.Add(name);
                if (!seen.Add(name)) continue;  // a loose file (or an earlier archive) has it: that one is used
                var (kind, folder) = Classify(name);
                if (!job.Wants(kind)) continue;
                try
                {
                    Write(job, kind, folder, name, rpa.Read(name), DumpManifest.Put.RenPy, $"{archive}|{name}", archive, archiveSha);
                }
                catch (Exception e) when (e is InvalidDataException || e is IOException)
                {
                    ++failed;
                    firstError ??= $"{name}: {e.Message}";
                }
            }
            job.Log.Progress(rpa.Entries.Count, rpa.Entries.Count, Path.GetFileName(file));
        }
        foreach (var name in names.Where(n => n.EndsWith(".rpyc", StringComparison.OrdinalIgnoreCase)))
        {
            if (!names.Contains(name[..^1]) && !names.Contains(name[..^5] + "_ren.py")) ++compiledOnly;
        }
        if (compiledOnly > 0)
        {
            job.Log.Note($"{compiledOnly} scripts are only there compiled (.rpyc): MMOD can't turn those back into text yet, so " +
                         "they're under Files as they are.");
        }
        if (failed > 0) job.Log.Note($"{failed} files couldn't be read out of the archives (the first: {firstError}).");
        job.Log.Note("Edited files go back as loose files in the game's game folder, which Ren'Py reads before its archives.");
    }

    private void Write(DumpJob job, string kind, string folder, string name, byte[] bytes, string put, string entry, string source,
                       string sourceSha256)
    {
        var path = names_.Take(Path.Combine(job.Output, folder), name, Path.GetExtension(name));
        File.WriteAllBytes(path, bytes);
        job.Log.Wrote(kind, path);
        job.Manifest.AddSource(source, sourceSha256);
        job.Manifest.Add(job.Output, path, kind, put, new[] { entry });
    }
}
