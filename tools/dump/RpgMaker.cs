// RPG Maker MV and MZ games: HTML5 games run by NW.js, with their files loose in the game's folder
// (MV: under www/; MZ: next to the .exe): data/*.json (the database, maps, events), js/ (the engine
// and plugins), img/ and audio/. Images and sounds may be "encrypted": RPG Maker's own header
// ("RPGMV" + version, 16 bytes) in front, and the file's first 16 bytes XORed with the key in
// data/System.json (encryptionKey, 32 hex digits). As Decrypter.decryptArrayBuffer in the engine's
// rpg_core.js (MV) and rmmz_core.js (MZ) undoes it. Extensions: .rpgmvp/.png_ (PNG), .rpgmvo/.ogg_
// (Ogg), .rpgmvm/.m4a_ (M4A).
//
// Every file goes back as it is (put "file"), or encrypted again with the game's key (put
// "rpgmaker").

using System.Text.Json;

namespace MMOD.Dump;

internal sealed class RpgMakerGame : GameFiles
{
    private readonly string game_;  // the game's folder
    private readonly string root_;  // where data/ and js/ are (the game's folder, or its www/)
    private readonly bool mz_;
    private readonly Names names_ = new();

    private RpgMakerGame(string game, string root, bool mz)
    {
        game_ = game;
        root_ = root;
        mz_ = mz;
    }

    public override string Description => mz_ ? "RPG Maker MZ" : "RPG Maker MV";

    // The game in `folder`, or null if it isn't an RPG Maker MV/MZ game.
    public static RpgMakerGame? Find(string folder)
    {
        foreach (var root in new[] { folder, Path.Combine(folder, "www") })
        {
            if (!File.Exists(Path.Combine(root, "data", "System.json"))) continue;
            if (File.Exists(Path.Combine(root, "js", "rmmz_core.js"))) return new RpgMakerGame(folder, root, true);
            if (File.Exists(Path.Combine(root, "js", "rpg_core.js"))) return new RpgMakerGame(folder, root, false);
        }
        return null;
    }

    // The 16-byte header in front of an encrypted file: "RPGMV\0\0\0", version 0.3.1, then zeros.
    public static readonly byte[] Header = Convert.FromHexString("5250474D560000000003010000000000");
    // A PNG's first 16 bytes are always these (signature, then the IHDR chunk's length and name),
    // which gives the key from any encrypted image when System.json doesn't have it.
    private static readonly byte[] PngStart = Convert.FromHexString("89504E470D0A1A0A0000000D49484452");

    private static readonly Dictionary<string, string> Encrypted = new(StringComparer.OrdinalIgnoreCase)
    {
        [".rpgmvp"] = ".png", [".png_"] = ".png",
        [".rpgmvo"] = ".ogg", [".ogg_"] = ".ogg",
        [".rpgmvm"] = ".m4a", [".m4a_"] = ".m4a",
        [".rpgmvw"] = ".wav", [".wav_"] = ".wav",
    };

    private static readonly HashSet<string> Content = new(StringComparer.OrdinalIgnoreCase)
    {
        "data", "js", "img", "audio", "fonts", "movies", "effects", "css", "icon",
    };

    public static bool IsEncrypted(byte[] bytes) => bytes.Length >= 16 && bytes.AsSpan(0, 16).SequenceEqual(Header);

    public static byte[] Decrypt(byte[] bytes, byte[] key)
    {
        var plain = bytes[16..];
        for (var i = 0; i < 16 && i < plain.Length; ++i) plain[i] ^= key[i];
        return plain;
    }

    public static byte[] Encrypt(byte[] plain, byte[] key)
    {
        var bytes = new byte[plain.Length + 16];
        Header.CopyTo(bytes, 0);
        plain.CopyTo(bytes, 16);
        for (var i = 0; i < 16 && i < plain.Length; ++i) bytes[16 + i] ^= key[i];
        return bytes;
    }

    // The key from data/System.json, or worked out from an encrypted PNG; null if neither.
    private byte[]? Key(Log log)
    {
        try
        {
            using var doc = JsonDocument.Parse(File.ReadAllBytes(Path.Combine(root_, "data", "System.json")));
            if (doc.RootElement.TryGetProperty("encryptionKey", out var k) && k.ValueKind == JsonValueKind.String &&
                k.GetString() is { Length: 32 } hex && hex.All(Uri.IsHexDigit))
            {
                return Convert.FromHexString(hex);
            }
        }
        catch (Exception e) when (e is JsonException || e is IOException)
        {
            log.Note($"data/System.json couldn't be read ({e.Message}).");
        }
        foreach (var file in Directory.EnumerateFiles(Path.Combine(root_, "img"), "*", SearchOption.AllDirectories))
        {
            var ext = Path.GetExtension(file);
            if (!ext.Equals(".rpgmvp", StringComparison.OrdinalIgnoreCase) && !ext.Equals(".png_", StringComparison.OrdinalIgnoreCase)) continue;
            var bytes = new byte[32];
            using (var s = File.OpenRead(file))
            {
                if (s.Read(bytes, 0, 32) < 32) continue;
            }
            if (!IsEncrypted(bytes)) continue;
            var key = new byte[16];
            for (var i = 0; i < 16; ++i) key[i] = (byte)(bytes[16 + i] ^ PngStart[i]);
            return key;
        }
        return null;
    }

    public override void Dump(DumpJob job)
    {
        var key = Key(job.Log);
        if (key != null) job.Manifest.Key = Convert.ToHexString(key);
        // The game's own content only: not its saves (save/) or, for MZ (whose content is next to the
        // .exe), NW.js and its files.
        var files = Directory.EnumerateFiles(root_, "*", SearchOption.AllDirectories)
                             .Where(f => !Path.GetFileName(f).EndsWith(".mmod-new", StringComparison.OrdinalIgnoreCase))
                             .Where(f =>
                             {
                                 var relative = Path.GetRelativePath(root_, f).Replace('\\', '/');
                                 var slash = relative.IndexOf('/');
                                 return slash < 0 ? relative.Equals("index.html", StringComparison.OrdinalIgnoreCase)
                                                  : Content.Contains(relative[..slash]);
                             })
                             .ToList();
        var noKey = 0;
        var done = 0;
        foreach (var file in files)
        {
            if (++done % 50 == 0) job.Log.Progress(done, files.Count, "Files");
            var relative = Path.GetRelativePath(root_, file).Replace('\\', '/');
            var inGame = Path.GetRelativePath(game_, file).Replace('\\', '/');
            var ext = Path.GetExtension(file);
            var top = relative.Split('/')[0].ToLowerInvariant();
            string kind, folder;
            if (Encrypted.TryGetValue(ext, out var plainExt))
            {
                kind = plainExt == ".png" ? "textures" : "audio";
                folder = kind == "textures" ? "Textures" : "Audio";
                if (!job.Wants(kind)) continue;
                var bytes = File.ReadAllBytes(file);
                if (!IsEncrypted(bytes))
                {
                    Write(job, kind, "Files", relative, Path.GetExtension(relative), bytes, DumpManifest.Put.File, inGame);
                    continue;
                }
                if (key == null)
                {
                    ++noKey;
                    continue;
                }
                var name = relative[..^ext.Length] + plainExt;
                Write(job, kind, folder, name, plainExt, Decrypt(bytes, key), DumpManifest.Put.RpgMaker, inGame);
                continue;
            }
            (kind, folder) = (top, ext.ToLowerInvariant()) switch
            {
                ("data", ".json") => ("text", "Text"),
                ("js", ".js") => ("scripts", "Scripts"),
                ("img", _) => ("textures", "Textures"),
                ("audio", _) => ("audio", "Audio"),
                ("movies", _) => ("other", "Files"),
                _ => ("other", "Files"),
            };
            if (!job.Wants(kind)) continue;
            Write(job, kind, folder, relative, ext, File.ReadAllBytes(file), DumpManifest.Put.File, inGame);
        }
        job.Log.Progress(files.Count, files.Count, "Files");
        if (noKey > 0)
        {
            job.Log.Note($"{noKey} encrypted images and sounds were left out: the game's key isn't in data/System.json and no " +
                         "encrypted image gave it.");
        }
        if (!File.Exists(Path.Combine(root_, "data", "Actors.json")))
        {
            job.Log.Note("The game's database (data/Actors.json and the rest) isn't there as files: some games keep it packed " +
                         "inside their .exe, which MMOD can't read.");
        }
        job.Log.Note("RPG Maker saves (save/*.rpgsave, *.rmmzsave) open in Tools > Edit a save file.");
    }

    private void Write(DumpJob job, string kind, string folder, string relative, string extension, byte[] bytes, string put,
                       string inGame)
    {
        var path = names_.Take(Path.Combine(job.Output, folder), relative, extension);
        File.WriteAllBytes(path, bytes);
        job.Log.Wrote(kind, path);
        job.Manifest.AddSource(inGame, DumpManifest.Sha256Of(Path.Combine(game_, inGame)));
        job.Manifest.Add(job.Output, path, kind, put, new[] { inGame });
    }
}
