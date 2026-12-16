// Copies of a game's own files, kept before MMOD changes them, so they can be put back. They are
// kept outside the game's folder (MMOD_GAME_BACKUP_DIR, or %LOCALAPPDATA%\MMOD\Game backups), one
// folder per game, with backup.json saying for each file its size and SHA-256 as the game had it and
// as MMOD last wrote it. Nothing here knows about engines.
//
// The rules:
// - A game file is copied once, before the first change, and the copy is checked.
// - Changes are always made from that copy (the game's own file), never on top of an earlier change.
// - If a file is neither the game's own nor what MMOD wrote, the game was updated (or something
//   else changed it): it's never overwritten with an old copy.
// - A file is written next to its place first and then moved over it, so it is never half-written.

using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace MMOD.Dump;

internal sealed class GameBackup
{
    public sealed class Entry
    {
        [JsonPropertyName("path")] public string Path { get; set; } = "";  // relative to the game's folder
        [JsonPropertyName("size")] public long Size { get; set; }
        [JsonPropertyName("originalSha256")] public string OriginalSha256 { get; set; } = "";
        [JsonPropertyName("writtenSha256")] public string? WrittenSha256 { get; set; }
        // Being put in place (saved first, so that if MMOD stops halfway the game's file is still known).
        [JsonPropertyName("pendingSha256")] public string? PendingSha256 { get; set; }
        [JsonPropertyName("dump")] public string? Dump { get; set; }  // the folder whose files went in last
        // A file the game didn't have: MMOD put it in (undo deletes it).
        [JsonPropertyName("added")] public bool Added { get; set; }
        // A file the game itself makes from one MMOD put in (Ren'Py compiles an added .rpy into its
        // .rpyc): whatever it holds, undo deletes it (or puts the game's own back).
        [JsonPropertyName("madeByGame")] public bool MadeByGame { get; set; }

        // Whether `sha` is the game's own file or one MMOD wrote.
        public bool Known(string sha) => sha == OriginalSha256 || sha == WrittenSha256 || sha == PendingSha256;
    }

    private sealed class Index
    {
        [JsonPropertyName("game")] public string Game { get; set; } = "";
        [JsonPropertyName("files")] public List<Entry> Files { get; set; } = new();
    }

    public string Game { get; }
    public string Folder { get; }
    private readonly Index index_;

    private GameBackup(string game, string folder, Index index)
    {
        Game = game;
        Folder = folder;
        index_ = index;
    }

    public IReadOnlyList<Entry> Files => index_.Files;

    public static string Root()
    {
        var env = Environment.GetEnvironmentVariable("MMOD_GAME_BACKUP_DIR");
        if (!string.IsNullOrEmpty(env)) return env;
        return System.IO.Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "MMOD", "Game backups");
    }

    // The backups of the game in `game` (its folder), made if there are none yet.
    public static GameBackup For(string game)
    {
        game = System.IO.Path.TrimEndingDirectorySeparator(System.IO.Path.GetFullPath(game));
        var hash = Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(game.ToLowerInvariant())))[..8];
        var name = Names.Clean(System.IO.Path.GetFileName(game));
        var folder = System.IO.Path.Combine(Root(), $"{(name.Length > 0 ? name : "game")}-{hash}");
        var file = System.IO.Path.Combine(folder, "backup.json");
        var index = File.Exists(file)
            ? JsonSerializer.Deserialize<Index>(File.ReadAllText(file)) ?? new Index()
            : new Index();
        index.Game = game;
        return new GameBackup(game, folder, index);
    }

    private string CopyOf(string relative) => System.IO.Path.Combine(Folder, "files", relative);

    public Entry? Find(string relative) =>
        index_.Files.FirstOrDefault(e => string.Equals(e.Path, relative, StringComparison.OrdinalIgnoreCase));

    // The SHA-256 of the game's own `relative`, given the SHA-256 it has now (`current`): MMOD's
    // backup's if the file is one MMOD knows, else `current` (the game was updated, or it's new).
    public string OriginalSha256(string relative, string current)
    {
        var entry = Find(relative);
        return entry != null && entry.Known(current) ? entry.OriginalSha256 : current;
    }

    private void Save()
    {
        Directory.CreateDirectory(Folder);
        var file = System.IO.Path.Combine(Folder, "backup.json");
        var temp = file + ".new";
        File.WriteAllText(temp, JsonSerializer.Serialize(index_, new JsonSerializerOptions { WriteIndented = true }));
        File.Move(temp, file, true);
    }

    // The game's own copy of `relative` (a path in the game's folder), backed up first if it isn't
    // yet, and its SHA-256. `current`: the SHA-256 the file has now. `note` hears about anything the
    // user should know.
    public (string Copy, string Sha256) Original(string relative, string current, Action<string> note)
    {
        var path = System.IO.Path.Combine(Game, relative);
        var entry = Find(relative);
        if (entry != null)
        {
            if (entry.Known(current))
            {
                if (File.Exists(CopyOf(relative)) && DumpManifest.Sha256Of(CopyOf(relative)) == entry.OriginalSha256)
                {
                    return (CopyOf(relative), entry.OriginalSha256);
                }
                throw new IOException($"MMOD's copy of {relative} is missing or damaged, so it can't be changed safely. Have the game's files checked (verified) by its launcher, then try again.");
            }
            // The game was updated since: its new file is the one to keep.
            note($"{relative} changed since MMOD last saw it (the game was probably updated): MMOD keeps the new one as the game's own.");
            index_.Files.Remove(entry);
        }
        var length = new FileInfo(path).Length;
        EnsureSpace(Folder, length, "the backup");
        var copy = CopyOf(relative);
        Directory.CreateDirectory(System.IO.Path.GetDirectoryName(copy)!);
        var temp = copy + ".new";
        File.Copy(path, temp, true);
        if (DumpManifest.Sha256Of(temp) != current)
        {
            File.Delete(temp);
            throw new IOException($"Backing up {relative} didn't work (the copy isn't the same as the game's file).");
        }
        File.Move(temp, copy, true);
        index_.Files.Add(new Entry { Path = relative, Size = length, OriginalSha256 = current });
        Save();
        return (copy, current);
    }

    // MMOD's copy of the game's own `relative`, if it changed that file (null if it didn't).
    public string? KeptCopy(string relative) =>
        Find(relative) is { Added: false } && File.Exists(CopyOf(relative)) ? CopyOf(relative) : null;

    // Notes `relative` (a path in the game's folder that the game doesn't have) as one MMOD adds, so
    // undo deletes it. `madeByGame`: the game makes it, from a file MMOD adds.
    public void AddNew(string relative, bool madeByGame = false)
    {
        var entry = Find(relative);
        if (entry != null)
        {
            if (!entry.Added) throw new InvalidOperationException($"{relative} is one of the game's own files.");
            entry.MadeByGame |= madeByGame;
        }
        else
        {
            index_.Files.Add(new Entry { Path = relative, Added = true, MadeByGame = madeByGame });
        }
        Save();
    }

    // Marks the game's own `relative` (backed up with Original first) as one the game will rewrite.
    public void MarkMadeByGame(string relative)
    {
        var entry = Find(relative) ?? throw new InvalidOperationException($"{relative} wasn't backed up first.");
        entry.MadeByGame = true;
        Save();
    }

    // Where to write a new version of `relative`: next to it, on the same drive, so it can be moved
    // into place.
    public string TempFor(string relative) => System.IO.Path.Combine(Game, relative) + ".mmod-new";

    // Puts the new version (written to TempFor(relative)) in place of the game's file; `dump`: the
    // folder its changes came from.
    public void Replace(string relative, string dump)
    {
        var entry = Find(relative) ?? throw new InvalidOperationException($"{relative} wasn't backed up first.");
        var temp = TempFor(relative);
        // Saved before moving: whether MMOD stops before, during or after the move, the game's file
        // is one MMOD knows (its own, the last one written, or this one).
        entry.PendingSha256 = DumpManifest.Sha256Of(temp);
        Save();
        try
        {
            File.Move(temp, System.IO.Path.Combine(Game, relative), true);
        }
        catch
        {
            entry.PendingSha256 = null;
            Save();
            throw;
        }
        entry.WrittenSha256 = entry.PendingSha256;
        entry.PendingSha256 = null;
        entry.Dump = dump;
        Save();
    }

    // Puts the game's own files back. Returns how many were put back; files changed since MMOD wrote
    // them are left alone and said in `note`.
    public int Restore(Action<string> note)
    {
        var restored = 0;
        foreach (var entry in index_.Files.ToList())
        {
            if (RestoreOne(entry, note)) ++restored;
        }
        if (index_.Files.Count == 0)
        {
            // Nothing of this game's is kept any more.
            try { Directory.Delete(Folder, true); } catch (IOException) { }
        }
        return restored;
    }

    // Puts back the game's own `relative` (or takes out a file MMOD added). Whether it changed anything.
    public bool RestoreOne(string relative, Action<string> note)
    {
        var entry = Find(relative);
        return entry != null && RestoreOne(entry, note);
    }

    private bool RestoreOne(Entry entry, Action<string> note)
    {
        {
            var path = System.IO.Path.Combine(Game, entry.Path);
            if (entry.Added)
            {
                var gone = false;
                if (File.Exists(path))
                {
                    if (!entry.MadeByGame && !entry.Known(DumpManifest.Sha256Of(path)))
                    {
                        note($"{entry.Path} changed since MMOD put it in, so it was left there.");
                        return false;
                    }
                    File.Delete(path);
                    gone = true;
                    // Folders left empty by it go too (not the game's own folder).
                    for (var dir = System.IO.Path.GetDirectoryName(path);
                         dir != null && Program.IsInside(dir, Game) && !string.Equals(System.IO.Path.TrimEndingDirectorySeparator(dir),
                             System.IO.Path.TrimEndingDirectorySeparator(Game), StringComparison.OrdinalIgnoreCase) &&
                         !Directory.EnumerateFileSystemEntries(dir).Any();
                         dir = System.IO.Path.GetDirectoryName(dir))
                    {
                        Directory.Delete(dir);
                    }
                }
                index_.Files.Remove(entry);
                Save();
                return gone;
            }
            if (!File.Exists(path))
            {
                note($"{entry.Path} isn't in the game's folder any more; left as it is.");
                return false;
            }
            var current = DumpManifest.Sha256Of(path);
            var restored = false;
            if (current != entry.OriginalSha256)
            {
                if (!entry.Known(current) && !entry.MadeByGame)
                {
                    note($"{entry.Path} changed since MMOD wrote it (the game was probably updated), so the old copy wasn't put back.");
                    return false;
                }
                var copy = CopyOf(entry.Path);
                if (!File.Exists(copy) || DumpManifest.Sha256Of(copy) != entry.OriginalSha256)
                {
                    note($"MMOD's copy of {entry.Path} is missing or damaged; have the game's files checked (verified) by its launcher instead.");
                    return false;
                }
                var temp = path + ".mmod-new";
                File.Copy(copy, temp, true);
                if (DumpManifest.Sha256Of(temp) != entry.OriginalSha256)
                {
                    File.Delete(temp);
                    note($"Putting back {entry.Path} didn't work (the copy didn't come out the same); try again.");
                    return false;
                }
                File.Move(temp, path, true);
                restored = true;
            }
            // The game's own file is in place: the copy isn't needed any more.
            index_.Files.Remove(entry);
            Save();
            try { File.Delete(CopyOf(entry.Path)); } catch (IOException) { }
            return restored;
        }
    }

    // ---- Safety checks ------------------------------------------------------------------------

    public static void EnsureSpace(string folder, long bytes, string what)
    {
        Directory.CreateDirectory(folder);
        var root = System.IO.Path.GetPathRoot(System.IO.Path.GetFullPath(folder));
        if (string.IsNullOrEmpty(root)) return;
        var free = new DriveInfo(root).AvailableFreeSpace;
        var needed = bytes + 64L * 1024 * 1024;
        if (free < needed)
        {
            throw new IOException($"There isn't enough free space on {root} for {what} ({needed / (1024 * 1024)} MB needed, {free / (1024 * 1024)} MB free).");
        }
    }

    // Throws if a program from the game's folder is running, or if `file` is open in one.
    public static void EnsureGameClosed(string game, string? file = null)
    {
        var folder = System.IO.Path.TrimEndingDirectorySeparator(System.IO.Path.GetFullPath(game)) + System.IO.Path.DirectorySeparatorChar;
        foreach (var process in System.Diagnostics.Process.GetProcesses())
        {
            using (process)
            {
                var exe = ImagePath(process.Id);
                if (exe != null && exe.StartsWith(folder, StringComparison.OrdinalIgnoreCase))
                {
                    throw new IOException($"The game is running ({System.IO.Path.GetFileName(exe)}): close it first.");
                }
            }
        }
        if (file == null) return;
        try
        {
            using var s = new FileStream(file, FileMode.Open, FileAccess.ReadWrite, FileShare.None);
        }
        catch (IOException)
        {
            throw new IOException($"{System.IO.Path.GetFileName(file)} is in use by another program (is the game, or its launcher, running?): close it first.");
        }
        catch (UnauthorizedAccessException)
        {
            throw new IOException($"{System.IO.Path.GetFileName(file)} can't be changed (it's read-only, or MMOD isn't allowed to write in the game's folder).");
        }
    }

    private static string? ImagePath(int pid)
    {
        const uint QueryLimitedInformation = 0x1000;
        var handle = OpenProcess(QueryLimitedInformation, false, pid);
        if (handle == IntPtr.Zero) return null;
        try
        {
            var buffer = new StringBuilder(1024);
            var size = buffer.Capacity;
            return QueryFullProcessImageNameW(handle, 0, buffer, ref size) ? buffer.ToString(0, size) : null;
        }
        finally
        {
            CloseHandle(handle);
        }
    }

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr OpenProcess(uint access, bool inherit, int pid);

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern bool QueryFullProcessImageNameW(IntPtr process, uint flags, StringBuilder name, ref int size);

    [DllImport("kernel32.dll")]
    private static extern bool CloseHandle(IntPtr handle);
}
