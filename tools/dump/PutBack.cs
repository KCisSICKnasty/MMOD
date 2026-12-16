// Putting edited files back into a game: the files in a dump folder that were changed since the dump
// (by their SHA-256 in mmod-dump.json) go back into the game file they came from, and an undo that
// puts the game's own files back. Godot 4 games' packs so far: files as they were in the pack (text,
// data, scripts the game kept as text, and every file under Files), textures (a PNG or WebP made into
// the game's texture again) and decompiled scripts (the text goes in place of the compiled script).
// The game's own pack is backed up first (Backups.cs) and the new one is always made from it.

using System.Buffers.Binary;

namespace MMOD.Dump;

internal static class PutBack
{
    // Puts the dump's changed files back into the game; with `dryRun`, only says which ones would go
    // back. Returns how many went back.
    public static int Run(string dump, string? gameFolder, bool dryRun, Log log)
    {
        var manifest = DumpManifest.Load(dump);
        var game = Path.GetFullPath(gameFolder ?? manifest.Game);
        if (!Directory.Exists(game)) throw new DirectoryNotFoundException($"The game isn't in {game} any more: say where it is now.");
        var godot = manifest.Pack != null && manifest.PackSha256 != null;
        if (!godot && manifest.Sources.Count == 0)
        {
            throw new NotSupportedException($"MMOD can't put files back into this game yet ({manifest.Engine}); it can into Godot 4 " +
                                            "games, RPG Maker MV/MZ and Ren'Py games and Unity games' text assets and textures.");
        }
        // mmod-dump.json is only a file: what it names has to stay in the game's and the dump's folders.
        bool InGame(string relative) => !Path.IsPathRooted(relative) && Program.IsInside(Path.Combine(game, relative), game);
        if ((godot && !InGame(manifest.Pack!)) || manifest.Sources.Keys.Any(f => !InGame(f)) ||
            manifest.Files.Any(i => Path.IsPathRooted(i.File) || !Program.IsInside(Path.Combine(dump, i.File), dump)))
        {
            throw new InvalidDataException("mmod-dump.json names files outside the game's or the dump's folder; dump the game again.");
        }

        // What was changed since the dump.
        var changed = new List<DumpManifest.Item>();
        var missing = 0;
        foreach (var item in manifest.Files)
        {
            var path = Path.Combine(dump, item.File);
            if (!File.Exists(path))
            {
                ++missing;
                continue;
            }
            if (DumpManifest.Sha256Of(path) != item.Sha256) changed.Add(item);
        }
        if (missing > 0) log.Note($"{missing} dumped files aren't in the folder any more; the game's own are kept for those.");
        var cant = changed.Where(i => i.Put == DumpManifest.Put.None).ToList();
        if (cant.Count > 0)
        {
            log.Note($"{cant.Count} changed files can't be put back yet (converted sounds and 3D models), e.g. {cant[0].File}.");
            foreach (var item in cant) log.Line($"skip {item.File}");
        }
        changed = changed.Where(i => i.Put != DumpManifest.Put.None).ToList();
        // One game file from two dumped files (e.g. under Text and under Files): which one is meant?
        // (A script's compiled file counts too: it is in Files as it is.)
        var targets = new Dictionary<string, string>();
        foreach (var item in changed)
        {
            foreach (var entry in item.Entries.Append(item.Put == DumpManifest.Put.Script ? item.Source ?? "" : "").Where(e => e != ""))
            {
                if (targets.TryGetValue(entry, out var other))
                {
                    throw new InvalidOperationException($"{other} and {item.File} are both the game's {entry}: change only one of them (put the other back as it was).");
                }
                targets[entry] = item.File;
            }
        }
        foreach (var item in changed) log.Line($"change {item.File}");
        if (changed.Count == 0)
        {
            log.Note("None of the dumped files were changed, so there's nothing to put back (to take changes put in " +
                     "before out of the game, use Undo).");
            return 0;
        }
        if (dryRun) return changed.Count;
        if (manifest.Engine == "Ren'Py") return RenPy(manifest, changed, game, dump, log);
        if (!godot) return Unity(manifest, changed, game, dump, log);
        var pack = manifest.Pack!;

        var packFile = Path.Combine(game, pack);
        if (!File.Exists(packFile)) throw new FileNotFoundException($"The game's {pack} isn't there any more.");
        GameBackup.EnsureGameClosed(game, packFile);
        _ = new GodotPackWriter(packFile);  // says now (before anything is copied) if it can't be written
        var backup = GameBackup.For(game);
        // The dump has to be of the game's own pack (checked before anything is copied).
        var current = DumpManifest.Sha256Of(packFile);
        if (!string.Equals(backup.OriginalSha256(pack, current), manifest.PackSha256, StringComparison.OrdinalIgnoreCase))
        {
            throw new InvalidOperationException(
                "This dump was made from a different version of the game's files (the game was updated since, or it was dumped with " +
                "MMOD's changes in it). Undo MMOD's changes to the game, dump it again, and make your changes in the new dump.");
        }
        var last = backup.Find(pack)?.Dump;
        if (last != null && !string.Equals(Path.TrimEndingDirectorySeparator(last), Path.TrimEndingDirectorySeparator(dump),
                                           StringComparison.OrdinalIgnoreCase) &&
            backup.Find(pack)!.WrittenSha256 == current)
        {
            log.Note($"The changes put in from {last} are replaced by this folder's (each time, the game gets its own pack with " +
                     "one dump folder's changes).");
        }
        var (original, _) = backup.Original(pack, current, log.Note);

        log.Progress(0, changed.Count, "Putting files back");
        var writer = new GodotPackWriter(original);
        long added = 0;
        foreach (var item in changed)
        {
            var bytes = File.ReadAllBytes(Path.Combine(dump, item.File));
            added += bytes.Length;
            switch (item.Put)
            {
                case DumpManifest.Put.Raw:
                    foreach (var entry in item.Entries) writer.Replace(entry, bytes);
                    break;
                case DumpManifest.Put.Texture:
                    foreach (var entry in item.Entries) writer.Replace(entry, GodotTexture(writer.Read(entry), bytes, item.File));
                    break;
                case DumpManifest.Put.Script:
                {
                    var source = item.Source ?? throw new InvalidDataException($"mmod-dump.json doesn't say where {item.File} goes.");
                    if (!writer.Has(source + ".remap")) throw new InvalidDataException($"The game's pack has no {source}.remap, so {item.File} can't go back.");
                    // Godot loads res://x.gd through x.gd.remap (to the compiled x.gdc): without it, the text.
                    writer.Add(source, bytes);
                    writer.Remove(source + ".remap");
                    foreach (var entry in item.Entries) writer.Remove(entry);  // the compiled script, now unused
                    break;
                }
                default:
                    throw new InvalidDataException($"mmod-dump.json says {item.File} goes back as \"{item.Put}\", which MMOD doesn't know.");
            }
        }
        GameBackup.EnsureSpace(game, new FileInfo(original).Length + added, "the game's new pack");
        var temp = backup.TempFor(pack);
        try
        {
            writer.Write(temp);
            writer.Check(temp);
            backup.Replace(pack, dump);
        }
        finally
        {
            if (File.Exists(temp)) File.Delete(temp);
        }
        log.Progress(changed.Count, changed.Count, "Putting files back");
        return changed.Count;
    }

    // Unity: the changed text assets and textures into the .assets files they came from. RPG Maker:
    // each changed file in place of the game's own (images and sounds encrypted again if the game's
    // were). A file whose edits were all undone in the dump since the last time gets the game's own
    // again.
    private static int Unity(DumpManifest manifest, List<DumpManifest.Item> changed, string game, string dump, Log log)
    {
        var byFile = new Dictionary<string, Dictionary<long, UnityPutBack.Change>>(StringComparer.OrdinalIgnoreCase);
        var loose = new Dictionary<string, byte[]>(StringComparer.OrdinalIgnoreCase);
        foreach (var item in changed)
        {
            var bytes = File.ReadAllBytes(Path.Combine(dump, item.File));
            foreach (var entry in item.Entries)
            {
                if (item.Put == DumpManifest.Put.File || item.Put == DumpManifest.Put.RpgMaker)
                {
                    if (!manifest.Sources.ContainsKey(entry)) throw new InvalidDataException($"mmod-dump.json doesn't say where {item.File} goes; dump the game again.");
                    if (item.Put == DumpManifest.Put.RpgMaker)
                    {
                        if (manifest.Key is not { Length: 32 } hex) throw new InvalidDataException("mmod-dump.json doesn't have the game's key; dump the game again.");
                        bytes = RpgMakerGame.Encrypt(bytes, Convert.FromHexString(hex));
                    }
                    loose[entry] = bytes;
                    continue;
                }
                var bar = entry.LastIndexOf('|');
                if (bar < 0 || !long.TryParse(entry[(bar + 1)..], out var pathId) || !manifest.Sources.ContainsKey(entry[..bar]))
                {
                    throw new InvalidDataException($"mmod-dump.json doesn't say where {item.File} goes; dump the game again.");
                }
                var file = entry[..bar];
                if (!byFile.TryGetValue(file, out var changes)) byFile[file] = changes = new();
                changes[pathId] = new UnityPutBack.Change(item.File, item.Put, bytes);
            }
        }
        GameBackup.EnsureGameClosed(game);
        var backup = GameBackup.For(game);
        // Each file that gets written has to be the game's own, as dumped (checked before anything is
        // copied); the game's other files may have changed since (saves, settings) or gone.
        var current = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        foreach (var file in byFile.Keys.Concat(loose.Keys)) current[file] = CheckSource(manifest, backup, game, file);
        // Files changed before but not now: back to the game's own.
        foreach (var file in manifest.Sources.Keys.Where(f => !current.ContainsKey(f) && backup.Find(f) != null))
        {
            var path = Path.Combine(game, file);
            if (File.Exists(path)) current[file] = DumpManifest.Sha256Of(path);
        }
        var reset = manifest.Sources.Keys
                                    .Where(f => !byFile.ContainsKey(f) && !loose.ContainsKey(f) && backup.Find(f) is { } e &&
                                                current.TryGetValue(f, out var sha) && sha != e.OriginalSha256)
                                    .ToList();
        var files = byFile.Keys.Concat(loose.Keys).Concat(reset).ToList();
        foreach (var file in files) GameBackup.EnsureGameClosed(game, Path.Combine(game, file));
        var done = 0;
        foreach (var file in files)
        {
            log.Progress(done, files.Count, $"Putting files back: {file}");
            var (original, _) = backup.Original(file, current[file], log.Note);
            GameBackup.EnsureSpace(game, new FileInfo(original).Length * 2, $"the game's new {Path.GetFileName(file)}");
            var temp = backup.TempFor(file);
            try
            {
                if (byFile.TryGetValue(file, out var changes)) UnityPutBack.Write(game, original, temp, changes);
                else if (loose.TryGetValue(file, out var bytes)) File.WriteAllBytes(temp, bytes);
                else File.Copy(original, temp, true);
                backup.Replace(file, dump);
            }
            finally
            {
                if (File.Exists(temp)) File.Delete(temp);
            }
            ++done;
        }
        log.Progress(done, done, "Putting files back");
        return changed.Count;
    }

    // The SHA-256 the game's `file` has now; throws unless it's (or MMOD's backup of it is) the file
    // the dump was made from.
    private static string CheckSource(DumpManifest manifest, GameBackup backup, string game, string file)
    {
        var path = Path.Combine(game, file);
        if (!File.Exists(path)) throw new FileNotFoundException($"The game's {file} isn't there any more.");
        var current = DumpManifest.Sha256Of(path);
        if (!manifest.Sources.TryGetValue(file, out var sha) ||
            !string.Equals(backup.OriginalSha256(file, current), sha, StringComparison.OrdinalIgnoreCase))
        {
            throw new InvalidOperationException(
                $"The game's {file} isn't the one this dump was made from (the game was updated since, or it was dumped with MMOD's " +
                "changes in it). Undo MMOD's changes to the game, dump it again, and make your changes in the new dump.");
        }
        return current;
    }

    // Ren'Py: each changed file goes in loose, in the game's game/ folder (Ren'Py reads loose files
    // before its archives); a changed script (.rpy) also has its compiled .rpyc taken out of the
    // archive it's in (Ren'Py would load both), and the .rpyc Ren'Py makes from it is noted so undo
    // takes it out. Each time, the game gets this dump's changes only: what an earlier put back
    // changed and this one doesn't goes back to the game's own.
    private static int RenPy(DumpManifest manifest, List<DumpManifest.Item> changed, string game, string dump, Log log)
    {
        var gameDir = Path.Combine(game, "game");
        var loose = new Dictionary<string, byte[]>(StringComparer.OrdinalIgnoreCase);  // game-relative path -> bytes
        var from = new HashSet<string>(StringComparer.OrdinalIgnoreCase);              // the game files they came from
        foreach (var item in changed)
        {
            var bytes = File.ReadAllBytes(Path.Combine(dump, item.File));
            foreach (var entry in item.Entries)
            {
                string target;
                if (item.Put == DumpManifest.Put.File)
                {
                    target = entry;
                    from.Add(entry);
                }
                else if (item.Put == DumpManifest.Put.RenPy && entry.LastIndexOf('|') is var bar and > 0)
                {
                    target = "game/" + entry[(bar + 1)..];
                    from.Add(entry[..bar]);
                }
                else
                {
                    throw new InvalidDataException($"mmod-dump.json doesn't say where {item.File} goes; dump the game again.");
                }
                if (!Program.IsInside(Path.Combine(game, target), gameDir)) throw new InvalidDataException($"{item.File} would go outside the game's game folder.");
                loose[target.Replace('\\', '/')] = bytes;
            }
        }
        GameBackup.EnsureGameClosed(game);
        var backup = GameBackup.For(game);
        // The archives and loose files the changed ones came from have to be the game's own, as dumped
        // (the game's other files may have changed since: saves, settings).
        var current = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        foreach (var file in from) current[file] = CheckSource(manifest, backup, game, file);
        // Scripts: their compiled .rpyc, in an archive (taken out of it) and loose (Ren'Py makes it).
        // The archives' lists of files, as the game has them (MMOD's copy where it changed one).
        var originals = new Dictionary<string, RpaArchive>(StringComparer.OrdinalIgnoreCase);
        foreach (var archive in manifest.Sources.Keys.Where(f => f.EndsWith(".rpa", StringComparison.OrdinalIgnoreCase)))
        {
            var path = backup.KeptCopy(archive) ?? Path.Combine(game, archive);
            if (!File.Exists(path)) continue;
            if (RpaArchive.Open(path) is { } rpa) originals[archive] = rpa;
        }
        var hide = new Dictionary<string, HashSet<string>>(StringComparer.OrdinalIgnoreCase);
        var compiled = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var target in loose.Keys)
        {
            string? rpyc = target.EndsWith(".rpy", StringComparison.OrdinalIgnoreCase) ? target + "c"
                : target.EndsWith("_ren.py", StringComparison.OrdinalIgnoreCase) ? target[..^7] + ".rpyc" : null;
            if (rpyc == null) continue;
            compiled.Add(rpyc);
            var inside = rpyc["game/".Length..];
            foreach (var (archive, rpa) in originals)
            {
                if (!rpa.Entries.ContainsKey(inside)) continue;
                if (!hide.TryGetValue(archive, out var set)) hide[archive] = set = new HashSet<string>(StringComparer.Ordinal);
                set.Add(inside);
            }
        }
        compiled.ExceptWith(loose.Keys);
        foreach (var archive in hide.Keys.Where(a => !current.ContainsKey(a))) current[archive] = CheckSource(manifest, backup, game, archive);

        // What an earlier put back changed that this one doesn't: back to the game's own.
        var wanted = new HashSet<string>(loose.Keys.Concat(hide.Keys).Concat(compiled), StringComparer.OrdinalIgnoreCase);
        foreach (var entry in backup.Files.ToList())
        {
            if (wanted.Contains(entry.Path)) continue;
            var path = Path.Combine(game, entry.Path);
            if (File.Exists(path)) GameBackup.EnsureGameClosed(game, path);
            backup.RestoreOne(entry.Path, log.Note);
        }

        var done = 0;
        var total = loose.Count + hide.Count;
        foreach (var (target, bytes) in loose)
        {
            log.Progress(done++, total, $"Putting files back: {target}");
            var path = Path.Combine(game, target);
            var entry = backup.Find(target);
            if (File.Exists(path))
            {
                GameBackup.EnsureGameClosed(game, path);
                var sha = DumpManifest.Sha256Of(path);
                if (entry == null || !entry.Added) backup.Original(target, sha, log.Note);
                else if (!entry.Known(sha)) throw new IOException($"{target} changed since MMOD put it in: take it out (or undo MMOD's changes) first.");
            }
            else
            {
                Directory.CreateDirectory(Path.GetDirectoryName(path)!);
                backup.AddNew(target);
            }
            File.WriteAllBytes(backup.TempFor(target), bytes);
            backup.Replace(target, dump);
        }
        foreach (var (archive, names) in hide)
        {
            log.Progress(done++, total, $"Putting files back: {archive}");
            GameBackup.EnsureGameClosed(game, Path.Combine(game, archive));
            var (copy, _) = backup.Original(archive, current[archive], log.Note);
            GameBackup.EnsureSpace(game, new FileInfo(copy).Length, $"the game's new {Path.GetFileName(archive)}");
            var temp = backup.TempFor(archive);
            try
            {
                originals[archive].WriteWithout(copy, temp, names);
                backup.Replace(archive, dump);
            }
            finally
            {
                if (File.Exists(temp)) File.Delete(temp);
            }
        }
        foreach (var rpyc in compiled)
        {
            var path = Path.Combine(game, rpyc);
            if (backup.Find(rpyc) is { } e)
            {
                if (!e.MadeByGame) backup.MarkMadeByGame(rpyc);
            }
            else if (File.Exists(path))
            {
                backup.Original(rpyc, DumpManifest.Sha256Of(path), log.Note);
                backup.MarkMadeByGame(rpyc);
            }
            else
            {
                backup.AddNew(rpyc, madeByGame: true);
            }
        }
        log.Progress(total, total, "Putting files back");
        return changed.Count;
    }

    // Puts the game's own files back (undoes everything MMOD put in). Returns how many files.
    public static int Restore(string game, Log log)
    {
        game = Path.GetFullPath(game);
        var backup = GameBackup.For(game);
        if (backup.Files.Count == 0)
        {
            log.Note("MMOD hasn't changed this game's files (or they were already put back).");
            return 0;
        }
        GameBackup.EnsureGameClosed(game);
        foreach (var entry in backup.Files)
        {
            var path = Path.Combine(game, entry.Path);
            if (File.Exists(path)) GameBackup.EnsureGameClosed(game, path);
        }
        return backup.Restore(log.Note);
    }

    // ---- Godot textures --------------------------------------------------------------------------

    private const uint StreamBit = 1u << 22, MipmapsBit = 1u << 23;

    // A Godot 4 texture (.ctex) with `image` (a PNG or WebP file) in it, keeping the rest of `old`'s
    // header. As ResourceImporterTexture::save_to_ctex_format writes lossless ones (and
    // CompressedTexture2D::load_image_from_file reads them): data format, width and height (16 bits
    // each), mipmap count, image format, then each level's size and data. A PNG's data starts with
    // Godot's own "PNG " (Image::png_packer); a WebP's is the file as it is.
    public static byte[] GodotTexture(byte[] old, byte[] image, string name)
    {
        if (old.Length < 52 || old[0] != 'G' || old[1] != 'S' || old[2] != 'T' || old[3] != '2')
        {
            throw new InvalidDataException($"The game's texture for {name} isn't a Godot 4 texture.");
        }
        var (format, width, height) = ImageSize(image) ??
            throw new InvalidDataException($"{name} isn't a PNG or WebP image (save it as PNG).");
        if (width > ushort.MaxValue || height > ushort.MaxValue) throw new InvalidDataException($"{name} is too big for a Godot texture.");
        using var m = new MemoryStream();
        using var w = new BinaryWriter(m);
        w.Write(old, 0, 8);  // "GST2", version
        w.Write(width);
        w.Write(height);
        var flags = BinaryPrimitives.ReadUInt32LittleEndian(old.AsSpan(16));
        w.Write(flags & ~(StreamBit | MipmapsBit));
        w.Write(old, 20, 16);  // mipmap limit, reserved
        w.Write(format);       // 1 PNG, 2 WebP
        w.Write((ushort)width);
        w.Write((ushort)height);
        w.Write(0u);           // no smaller versions (mipmaps)
        w.Write(5u);           // Image::FORMAT_RGBA8 (Godot takes the image's own)
        if (format == 1)
        {
            w.Write((uint)image.Length + 4);
            w.Write("PNG "u8);
        }
        else
        {
            w.Write((uint)image.Length);
        }
        w.Write(image);
        return m.ToArray();
    }

    // (1 for PNG or 2 for WebP, width, height), or null if it's neither.
    private static (uint, uint, uint)? ImageSize(byte[] b)
    {
        if (b.Length >= 24 && b[0] == 0x89 && b[1] == 'P' && b[2] == 'N' && b[3] == 'G')
        {
            return (1, BinaryPrimitives.ReadUInt32BigEndian(b.AsSpan(16)), BinaryPrimitives.ReadUInt32BigEndian(b.AsSpan(20)));
        }
        if (b.Length >= 30 && b[0] == 'R' && b[1] == 'I' && b[2] == 'F' && b[3] == 'F' && b[8] == 'W' && b[9] == 'E' && b[10] == 'B' && b[11] == 'P')
        {
            var chunk = System.Text.Encoding.ASCII.GetString(b, 12, 4);
            switch (chunk)
            {
                case "VP8X":
                    return (2, (uint)(b[24] | b[25] << 8 | b[26] << 16) + 1, (uint)(b[27] | b[28] << 8 | b[29] << 16) + 1);
                case "VP8L":
                {
                    var bits = BinaryPrimitives.ReadUInt32LittleEndian(b.AsSpan(21));
                    return (2, (bits & 0x3FFF) + 1, ((bits >> 14) & 0x3FFF) + 1);
                }
                case "VP8 ":
                    return (2, BinaryPrimitives.ReadUInt16LittleEndian(b.AsSpan(26)) & 0x3FFFu,
                            BinaryPrimitives.ReadUInt16LittleEndian(b.AsSpan(28)) & 0x3FFFu);
            }
        }
        return null;
    }
}
