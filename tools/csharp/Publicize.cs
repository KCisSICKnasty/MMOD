// The game's assemblies with everything made public (in memory, for compiling edited methods): the
// edited code runs outside its class, and Mono doesn't check private access when it runs.

using Mono.Cecil;

namespace MMOD.CSharp;

internal static class Publicize
{
    // The assembly's bytes, public, and the names of the assemblies it uses.
    public static (byte[] image, List<string> uses) Read(string file, string dir)
    {
        var resolver = new DefaultAssemblyResolver();
        resolver.AddSearchDirectory(dir);
        using var assembly = AssemblyDefinition.ReadAssembly(file, new ReaderParameters
        {
            ReadingMode = ReadingMode.Immediate, InMemory = true, AssemblyResolver = resolver
        });
        foreach (var type in assembly.MainModule.GetTypes())
        {
            if (type.IsNested) type.IsNestedPublic = true;
            else type.IsPublic = true;
            // A field-like event's field has the event's name: left as it is, or the two would clash.
            var events = new HashSet<string>(type.Events.Select(e => e.Name));
            foreach (var m in type.Methods) m.IsPublic = true;
            foreach (var f in type.Fields)
            {
                if (!events.Contains(f.Name)) f.IsPublic = true;
            }
        }
        using var stream = new MemoryStream();
        assembly.Write(stream);
        return (stream.ToArray(), assembly.MainModule.AssemblyReferences.Select(r => r.Name).ToList());
    }
}
