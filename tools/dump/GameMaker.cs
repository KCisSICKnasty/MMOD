// GameMaker games (GameMaker Studio 1 and 2, and GameMaker since 2022): their data.win next to the
// .exe, an IFF-style file: "FORM", its size, then chunks (four letters, a size, the data). Things
// in it point at each other by their position in the file; a string is pointed at by where its text
// starts, with its length in the 4 bytes before it. What MMOD reads:
//   GEN8  the game's name (and the format version, in its second byte)
//   STRG  every string the game has (names, and the text written in its code)
//   SPRT, SOND, OBJT, ROOM, SCPT, FONT, BGND, SHDR, CODE: lists of things, each starting with its name
//   TXTR  the texture pages: PNG, or GameMaker's own QOI (an early version of the QOI format, "fioq";
//         "2zoq" is that compressed with bzip2, which MMOD can't undo yet)
//   AUDO  the sounds kept in the file (each its length, then a WAV or OGG file); SOND says which is
//         which, and in which file (sounds in audio groups are in audiogroup<N>.dat, made the same way)
// Code: GML compiled to the game's own bytecode (CODE) isn't turned back into GML yet, and games
// built with YYC have none (it's machine code in the .exe). Nothing goes back into data.win yet; the
// game's loose files (included files such as text and language files) go back as they are.

using System.Buffers.Binary;
using System.Text;

namespace MMOD.Dump;

internal sealed class GameMakerData
{
    public readonly byte[] Bytes;
    public readonly Dictionary<string, (int Start, int Length)> Chunks = new();

    private GameMakerData(byte[] bytes) => Bytes = bytes;

    // The data in `file`, or null if it isn't a GameMaker data file.
    public static GameMakerData? Open(string file)
    {
        var info = new FileInfo(file);
        if (!info.Exists || info.Length < 16) return null;
        if (info.Length > int.MaxValue) throw new InvalidDataException($"{info.Name} is over 2 GB; MMOD can't read one that big yet.");
        var bytes = File.ReadAllBytes(file);
        if (bytes[0] != 'F' || bytes[1] != 'O' || bytes[2] != 'R' || bytes[3] != 'M') return null;
        var data = new GameMakerData(bytes);
        var end = (int)Math.Min(bytes.Length, 8L + BinaryPrimitives.ReadUInt32LittleEndian(bytes.AsSpan(4)));
        for (var at = 8; at + 8 <= end;)
        {
            var name = Encoding.ASCII.GetString(bytes, at, 4);
            var length = BinaryPrimitives.ReadUInt32LittleEndian(bytes.AsSpan(at + 4));
            if (length > end - at - 8) break;
            data.Chunks[name] = (at + 8, (int)length);
            at += 8 + (int)length;
        }
        return data.Chunks.Count > 0 ? data : null;
    }

    public uint U32(long at) => at >= 0 && at + 4 <= Bytes.Length ? BinaryPrimitives.ReadUInt32LittleEndian(Bytes.AsSpan((int)at)) : 0;
    public int I32(long at) => (int)U32(at);

    // The string whose text starts at `at` (as things point at strings), or null.
    public string? Str(uint at)
    {
        if (at < 4 || at >= Bytes.Length) return null;
        var length = U32(at - 4);
        if (length > Bytes.Length - at) return null;
        return Encoding.UTF8.GetString(Bytes, (int)at, (int)length);
    }

    // A chunk that's a list: its count, then where each item is.
    public List<uint> List(string chunk)
    {
        var list = new List<uint>();
        if (!Chunks.TryGetValue(chunk, out var c) || c.Length < 4) return list;
        var count = U32(c.Start);
        if (count > (c.Length - 4) / 4) return list;
        for (var i = 0; i < count; ++i) list.Add(U32(c.Start + 4 + 4 * i));
        return list;
    }

    public bool Inside(long at, string chunk) => Chunks.TryGetValue(chunk, out var c) && at >= c.Start && at < c.Start + c.Length;
}

internal sealed class GameMakerGame : GameFiles
{
    private readonly string game_;
    private readonly string dataFile_;
    private readonly Names names_ = new();

    private GameMakerGame(string game, string dataFile)
    {
        game_ = game;
        dataFile_ = dataFile;
    }

    public override string Description => "GameMaker";

    public static GameMakerGame? Find(string folder)
    {
        var file = Path.Combine(folder, "data.win");
        if (!File.Exists(file)) return null;
        using (var s = File.OpenRead(file))
        {
            var magic = new byte[4];
            if (s.Read(magic, 0, 4) != 4 || Encoding.ASCII.GetString(magic) != "FORM") return null;
        }
        return new GameMakerGame(folder, file);
    }

    private static readonly (string Chunk, string File)[] NameLists =
    {
        ("SPRT", "Sprites"), ("SOND", "Sounds"), ("OBJT", "Objects"), ("ROOM", "Rooms"), ("SCPT", "Scripts"),
        ("FONT", "Fonts"), ("BGND", "Backgrounds"), ("SHDR", "Shaders"), ("CODE", "Code"),
    };

    public override void Dump(DumpJob job)
    {
        var data = GameMakerData.Open(dataFile_) ?? throw new InvalidDataException("data.win isn't a GameMaker data file.");
        if (data.Chunks.TryGetValue("GEN8", out var gen) && gen.Length > 44 && data.Str(data.U32(gen.Start + 40)) is { Length: > 0 } title)
        {
            job.Log.Note($"The game's own name for itself: {title}.");
        }
        if (job.Wants("text")) Texts(job, data);
        if (job.Wants("textures")) Textures(job, data);
        if (job.Wants("audio")) Sounds(job, data);
        Loose(job);
        if (!data.Chunks.TryGetValue("CODE", out var code) || code.Length <= 4)
        {
            job.Log.Note("This game was built with YYC (its code is machine code in the .exe), so there's no GML in its files.");
        }
        else
        {
            job.Log.Note("The game's code is in data.win as GameMaker's bytecode: MMOD lists its parts by name (Text/names/Code.txt) " +
                         "but can't turn it back into GML yet.");
        }
        job.Log.Note("What comes out of data.win can't go back into it yet; the game's loose files (under Files, Text and so on, " +
                     "where they came from the game's folder) can.");
    }

    private void Texts(DumpJob job, GameMakerData data)
    {
        var strings = data.List("STRG");
        if (strings.Count > 0)
        {
            var sb = new StringBuilder();
            foreach (var at in strings)
            {
                var s = data.Str(at + 4);
                if (s == null) continue;
                sb.Append(s.Replace("\\", "\\\\").Replace("\r", "\\r").Replace("\n", "\\n")).Append('\n');
            }
            WriteData(job, "text", "Text", "strings.txt", Encoding.UTF8.GetBytes(sb.ToString()));
        }
        foreach (var (chunk, file) in NameLists)
        {
            var names = data.List(chunk).Select(at => data.Str(data.U32(at))).Where(n => !string.IsNullOrEmpty(n)).ToList();
            if (names.Count == 0) continue;
            WriteData(job, "text", "Text", $"names/{file}.txt", Encoding.UTF8.GetBytes(string.Join('\n', names) + "\n"));
        }
    }

    // ---- Textures ---------------------------------------------------------------------------------

    private void Textures(DumpJob job, GameMakerData data)
    {
        var entries = data.List("TXTR");
        int compressed = 0, external = 0, failed = 0;
        string? firstError = null;
        for (var i = 0; i < entries.Count; ++i)
        {
            var image = ImageOf(data, entries[i]);
            if (image == null)
            {
                ++external;  // kept outside data.win (texture groups loaded from files), or not found
                continue;
            }
            var at = image.Value;
            try
            {
                var b = data.Bytes;
                if (b[at] == 0x89 && b[at + 1] == 'P' && b[at + 2] == 'N' && b[at + 3] == 'G')
                {
                    WriteData(job, "textures", "Textures", $"texture_{i}.png", b.AsSpan(at, PngLength(b, at)).ToArray());
                }
                else if (Magic(b, at, "fioq"))
                {
                    var (w, h, rgba) = Qoi(b, at);
                    var path = names_.Take(Path.Combine(job.Output, "Textures"), $"texture_{i}.png", ".png");
                    Png.Write(path, rgba, w, h);
                    job.Log.Wrote("textures", path);
                    job.Manifest.Add(job.Output, path, "textures", DumpManifest.Put.None, Array.Empty<string>());
                }
                else
                {
                    ++compressed;
                }
            }
            catch (Exception e) when (e is InvalidDataException || e is IndexOutOfRangeException || e is ArgumentException)
            {
                ++failed;
                firstError ??= $"texture {i}: {e.Message}";
            }
        }
        if (compressed > 0) job.Log.Note($"{compressed} texture pages are compressed with bzip2 (\"2zoq\"), which MMOD can't undo yet.");
        if (external > 0) job.Log.Note($"{external} texture pages aren't kept in data.win (the game loads them from files of its own).");
        if (failed > 0) job.Log.Note($"{failed} texture pages couldn't be read (the first: {firstError}).");
    }

    private static bool Magic(byte[] b, int at, string magic) =>
        at + 4 <= b.Length && b[at] == magic[0] && b[at + 1] == magic[1] && b[at + 2] == magic[2] && b[at + 3] == magic[3];

    // Where a texture page's image is. A page's entry grew over the versions (a flag, then mipmaps,
    // the image's size in bytes, its width, height and index), always ending with where the image
    // is: each possible length is tried, and the one that leads to an image in TXTR is it.
    private static int? ImageOf(GameMakerData data, uint entry)
    {
        foreach (var size in new[] { 8, 12, 16, 28 })
        {
            var at = data.U32(entry + size - 4);
            if (at == 0 || !data.Inside(at, "TXTR") || at + 8 > data.Bytes.Length) continue;
            var b = data.Bytes;
            if ((b[at] == 0x89 && b[at + 1] == 'P' && b[at + 2] == 'N' && b[at + 3] == 'G') || Magic(b, (int)at, "fioq") ||
                Magic(b, (int)at, "2zoq"))
            {
                return (int)at;
            }
        }
        return null;
    }

    // A PNG's length: chunk by chunk to IEND.
    private static int PngLength(byte[] b, int at)
    {
        var p = at + 8;
        while (p + 12 <= b.Length)
        {
            var length = (int)BinaryPrimitives.ReadUInt32BigEndian(b.AsSpan(p));
            if (length < 0 || p + 12L + length > b.Length) break;
            var type = Encoding.ASCII.GetString(b, p + 4, 4);
            p += 12 + length;
            if (type == "IEND") return p - at;
        }
        throw new InvalidDataException("the PNG has no end");
    }

    // GameMaker's QOI: "fioq", width and height (16 bits each), the data's length (32 bits), then
    // pixels as in QOI's early draft: an index of 64 colours by (r^g^b^a)&63, runs (1-32, or 33 and up
    // with a second byte), differences from the last pixel in 1, 2 or 3 bytes (two's complement fields
    // of 2, 4/5 and 5 bits), or new values for the channels flagged in the low four bits.
    public static (int Width, int Height, byte[] Rgba) Qoi(byte[] b, int at)
    {
        int width = BinaryPrimitives.ReadUInt16LittleEndian(b.AsSpan(at + 4));
        int height = BinaryPrimitives.ReadUInt16LittleEndian(b.AsSpan(at + 6));
        var length = (int)BinaryPrimitives.ReadUInt32LittleEndian(b.AsSpan(at + 8));
        if (width <= 0 || height <= 0 || width > 16384 || height > 16384) throw new InvalidDataException($"a {width}x{height} image");
        var pos = at + 12;
        var end = Math.Min(b.Length, pos + length);
        var rgba = new byte[width * height * 4];
        var index = new byte[64 * 4];
        byte r = 0, g = 0, bl = 0, a = 255;
        var run = 0;
        static int Signed(int value, int bits) => (value << (32 - bits)) >> (32 - bits);
        for (var o = 0; o < rgba.Length; o += 4)
        {
            if (run > 0)
            {
                --run;
            }
            else if (pos < end)
            {
                int b1 = b[pos++];
                if ((b1 & 0xC0) == 0x00)
                {
                    var i = (b1 & 0x3F) * 4;
                    (r, g, bl, a) = (index[i], index[i + 1], index[i + 2], index[i + 3]);
                }
                else if ((b1 & 0xE0) == 0x40)
                {
                    run = b1 & 0x1F;
                }
                else if ((b1 & 0xE0) == 0x60)
                {
                    run = (((b1 & 0x1F) << 8) | b[pos++]) + 32;
                }
                else if ((b1 & 0xC0) == 0x80)
                {
                    r += (byte)Signed((b1 >> 4) & 3, 2);
                    g += (byte)Signed((b1 >> 2) & 3, 2);
                    bl += (byte)Signed(b1 & 3, 2);
                }
                else if ((b1 & 0xE0) == 0xC0)
                {
                    var m = (b1 << 8) | b[pos++];
                    r += (byte)Signed((m >> 8) & 0x1F, 5);
                    g += (byte)Signed((m >> 4) & 0xF, 4);
                    bl += (byte)Signed(m & 0xF, 4);
                }
                else if ((b1 & 0xF0) == 0xE0)
                {
                    var m = (b1 << 16) | (b[pos] << 8) | b[pos + 1];
                    pos += 2;
                    r += (byte)Signed((m >> 15) & 0x1F, 5);
                    g += (byte)Signed((m >> 10) & 0x1F, 5);
                    bl += (byte)Signed((m >> 5) & 0x1F, 5);
                    a += (byte)Signed(m & 0x1F, 5);
                }
                else
                {
                    if ((b1 & 8) != 0) r = b[pos++];
                    if ((b1 & 4) != 0) g = b[pos++];
                    if ((b1 & 2) != 0) bl = b[pos++];
                    if ((b1 & 1) != 0) a = b[pos++];
                }
                var h = ((r ^ g ^ bl ^ a) & 63) * 4;
                (index[h], index[h + 1], index[h + 2], index[h + 3]) = (r, g, bl, a);
            }
            (rgba[o], rgba[o + 1], rgba[o + 2], rgba[o + 3]) = (r, g, bl, a);
        }
        return (width, height, rgba);
    }

    // ---- Sounds -----------------------------------------------------------------------------------

    private void Sounds(DumpJob job, GameMakerData data)
    {
        // Which sound is which: (group, index in that group's AUDO) -> name.
        var names = new Dictionary<(int, int), string>();
        var version = data.Chunks.TryGetValue("GEN8", out var gen) && gen.Length > 1 ? data.Bytes[gen.Start + 1] : 0;
        foreach (var at in data.List("SOND"))
        {
            var name = data.Str(data.U32(at));
            var flags = data.U32(at + 4);
            var regular = (flags & 0x64) == 0x64 && version >= 14;
            var group = regular ? data.I32(at + 28) : 0;
            var id = data.I32(at + 32);
            if (name != null && id >= 0) names.TryAdd((group, id), name);
        }
        var count = Audio(job, data, 0, names);
        foreach (var file in Directory.EnumerateFiles(game_, "audiogroup*.dat"))
        {
            if (!int.TryParse(Path.GetFileNameWithoutExtension(file)["audiogroup".Length..], out var group)) continue;
            var groupData = GameMakerData.Open(file);
            if (groupData != null) count += Audio(job, groupData, group, names);
        }
        if (count == 0 && names.Count > 0) job.Log.Note("The game's sounds aren't kept in its data files (they're loose files next to it).");
    }

    private int Audio(DumpJob job, GameMakerData data, int group, Dictionary<(int, int), string> names)
    {
        var list = data.List("AUDO");
        for (var i = 0; i < list.Count; ++i)
        {
            var at = list[i];
            var length = data.U32(at);
            if (length == 0 || at + 4L + length > data.Bytes.Length) continue;
            var bytes = data.Bytes.AsSpan((int)at + 4, (int)length).ToArray();
            var ext = Magic(bytes, 0, "RIFF") ? ".wav" : Magic(bytes, 0, "OggS") ? ".ogg" : bytes.Length > 2 && bytes[0] == 0xFF ? ".mp3" : ".bin";
            var name = names.TryGetValue((group, i), out var n) ? n : group == 0 ? $"sound_{i}" : $"group{group}_sound_{i}";
            WriteData(job, "audio", "Audio", name + ext, bytes);
        }
        return list.Count;
    }

    // ---- The game's other files -------------------------------------------------------------------

    private static readonly HashSet<string> Skip = new(StringComparer.OrdinalIgnoreCase) { ".exe", ".dll", ".pdb", ".dat", ".win" };

    private void Loose(DumpJob job)
    {
        foreach (var file in Directory.EnumerateFiles(game_, "*", SearchOption.AllDirectories))
        {
            var ext = Path.GetExtension(file).ToLowerInvariant();
            if (Skip.Contains(ext) || file.EndsWith(".mmod-new", StringComparison.OrdinalIgnoreCase)) continue;
            var relative = Path.GetRelativePath(game_, file).Replace('\\', '/');
            var (kind, folder) = ext switch
            {
                ".png" or ".jpg" or ".jpeg" or ".gif" or ".bmp" => ("textures", "Textures"),
                ".ogg" or ".wav" or ".mp3" or ".flac" => ("audio", "Audio"),
                ".json" or ".txt" or ".csv" or ".ini" or ".xml" or ".yaml" or ".yml" => ("text", "Text"),
                _ => ("other", "Files"),
            };
            if (!job.Wants(kind)) continue;
            var path = names_.Take(Path.Combine(job.Output, folder, "Game folder"), relative, Path.GetExtension(relative));
            File.Copy(file, path, true);
            job.Log.Wrote(kind, path);
            job.Manifest.AddSource(relative, DumpManifest.Sha256Of(file));
            job.Manifest.Add(job.Output, path, kind, DumpManifest.Put.File, new[] { relative });
        }
    }

    private void WriteData(DumpJob job, string kind, string folder, string name, byte[] bytes)
    {
        var path = names_.Take(Path.Combine(job.Output, folder), name, Path.GetExtension(name));
        File.WriteAllBytes(path, bytes);
        job.Log.Wrote(kind, path);
        job.Manifest.Add(job.Output, path, kind, DumpManifest.Put.None, Array.Empty<string>());
    }
}
