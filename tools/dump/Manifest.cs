// What a dump wrote, saved next to it as mmod-dump.json: for each file, where in the game it came
// from, how it can be put back (if it can) and its SHA-256 as written, so that putting edited files
// back into the game (PutBack.cs) knows which ones were changed. The game file the dump read from is
// kept with its size and SHA-256 too: edited files are only put back into that same version of it.

using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace MMOD.Dump;

internal sealed class DumpManifest
{
    public const string FileName = "mmod-dump.json";

    // How a dumped file goes back into the game.
    public static class Put
    {
        public const string None = "none";        // converted (a sound, a model): not put back yet
        public const string Raw = "raw";          // the file as it is in the pack
        public const string Texture = "texture";  // a PNG/WebP, made into the game's texture again
        public const string Script = "script";    // a decompiled script: the text goes in its place
        public const string UnityText = "unity-text";        // a Unity text asset's text
        public const string UnityTexture = "unity-texture";  // a PNG, made into the Unity texture again
        public const string File = "file";                   // a loose game file, as it is (RPG Maker)
        public const string RpgMaker = "rpgmaker";           // an RPG Maker image or sound, encrypted again with the key
        public const string RenPy = "renpy";                 // a file from a Ren'Py archive: goes in loose, in game/
    }

    public sealed class Item
    {
        [JsonPropertyName("file")] public string File { get; set; } = "";       // relative to the dump, with /
        [JsonPropertyName("kind")] public string Kind { get; set; } = "";
        [JsonPropertyName("put")] public string Put { get; set; } = DumpManifest.Put.None;
        // Where it came from: the pack's files (Godot), or "<file in the game's folder>|<path ID>" (Unity).
        [JsonPropertyName("entries")] public List<string> Entries { get; set; } = new();
        [JsonPropertyName("source")] public string? Source { get; set; }       // the game's own path (scripts: player.gd)
        [JsonPropertyName("sha256")] public string Sha256 { get; set; } = "";
    }

    [JsonPropertyName("format")] public int Format { get; set; } = 1;
    [JsonPropertyName("engine")] public string Engine { get; set; } = "";
    [JsonPropertyName("game")] public string Game { get; set; } = "";
    [JsonPropertyName("pack")] public string? Pack { get; set; }  // relative to the game's folder
    [JsonPropertyName("packSize")] public long PackSize { get; set; }
    [JsonPropertyName("packSha256")] public string? PackSha256 { get; set; }
    // Unity and RPG Maker: each game file things came from (relative to the game's folder), with its SHA-256.
    [JsonPropertyName("sources")] public Dictionary<string, string> Sources { get; set; } = new();
    [JsonPropertyName("files")] public List<Item> Files { get; set; } = new();
    // RPG Maker: the key its images and sounds are encrypted with (hex), to encrypt edited ones again.
    [JsonPropertyName("key")] public string? Key { get; set; }

    private readonly object lock_ = new();

    // A file just written to `path` (in the dump folder `output`).
    public void Add(string output, string path, string kind, string put, IEnumerable<string> entries, string? source = null)
    {
        var item = new Item
        {
            File = Path.GetRelativePath(output, path).Replace('\\', '/'),
            Kind = kind,
            Put = put,
            Entries = entries.ToList(),
            Source = source,
            Sha256 = Sha256Of(path),
        };
        lock (lock_) Files.Add(item);
    }

    public void AddSource(string relative, string sha256)
    {
        lock (lock_) Sources[relative] = sha256;
    }

    public void Save(string output)
    {
        lock (lock_)
        {
            Files.Sort((a, b) => string.CompareOrdinal(a.File, b.File));
            File.WriteAllText(Path.Combine(output, FileName), JsonSerializer.Serialize(this, Options));
        }
    }

    public static DumpManifest Load(string output)
    {
        var path = Path.Combine(output, FileName);
        if (!File.Exists(path))
        {
            throw new FileNotFoundException(
                "This folder has no mmod-dump.json in it: pick a folder MMOD dumped a game's files into (dumps from before MMOD could put files back don't have one; dump the game again).");
        }
        return JsonSerializer.Deserialize<DumpManifest>(File.ReadAllText(path), Options)
               ?? throw new InvalidDataException("mmod-dump.json is empty.");
    }

    private static readonly JsonSerializerOptions Options = new() { WriteIndented = true };

    public static string Sha256Of(string path)
    {
        using var s = File.OpenRead(path);
        return Convert.ToHexString(SHA256.HashData(s));
    }
}
