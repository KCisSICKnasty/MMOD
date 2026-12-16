// MMOD-CSharp: a Unity (Mono) game's C# code as C#, from its assembly files (Assembly-CSharp.dll
// in <Game>_Data\Managed). MMOD runs it with:
//
//   MMOD-CSharp type   <assembly.dll> <Namespace.Class>             the whole class
//   MMOD-CSharp method <assembly.dll> <Namespace.Class> <Method>    one method (all its overloads)
//   MMOD-CSharp edit ...                                             edited methods, compiled (Edit.cs)
//   MMOD-CSharp mod ...                                              the same as a BepInEx 5 plugin (Edit.cs)
//
// Nested classes are written Outer+Inner. The C# goes to standard output (UTF-8); on a problem,
// a one-line message goes to standard error and the exit code is 2. Other assemblies the code uses
// are looked for next to the given one.

using System.Text;
using ICSharpCode.Decompiler;
using ICSharpCode.Decompiler.CSharp;
using ICSharpCode.Decompiler.Metadata;
using ICSharpCode.Decompiler.TypeSystem;

namespace MMOD.CSharp;

internal static class Program
{
    private static int Main(string[] args)
    {
        Console.OutputEncoding = new UTF8Encoding(false);
        if (args.Length > 0 && (args[0] == "edit" || args[0] == "mod")) return Edit.Run(args);
        try
        {
            if (args.Length < 3 || (args[0] != "type" && args[0] != "method") || (args[0] == "method" && args.Length < 4))
            {
                Console.Error.WriteLine("Usage: MMOD-CSharp type <assembly> <Namespace.Class> | method <assembly> <Namespace.Class> <Method>");
                return 2;
            }
            var path = args[1];
            if (!File.Exists(path))
            {
                Console.Error.WriteLine($"The assembly {path} doesn't exist.");
                return 2;
            }
            var module = new PEFile(path);
            var resolver = new UniversalAssemblyResolver(path, false, module.DetectTargetFrameworkId());
            resolver.AddSearchDirectory(Path.GetDirectoryName(Path.GetFullPath(path))!);
            var settings = new DecompilerSettings { ThrowOnAssemblyResolveErrors = false };
            var decompiler = new CSharpDecompiler(path, resolver, settings);

            var type = decompiler.TypeSystem.MainModule.GetTypeDefinition(new FullTypeName(args[2]));
            if (type == null)
            {
                Console.Error.WriteLine($"There's no class {args[2]} in {Path.GetFileName(path)}.");
                return 2;
            }
            if (args[0] == "type")
            {
                Console.Out.Write(decompiler.DecompileTypeAsString(type.FullTypeName));
                return 0;
            }
            var methods = type.Methods.Where(m => m.Name == args[3]).Select(m => m.MetadataToken).ToList();
            // A property's code: get_Name / set_Name.
            methods.AddRange(type.Properties.Where(p => p.Name == args[3])
                                 .SelectMany(p => new[] { p.Getter, p.Setter })
                                 .Where(m => m != null)
                                 .Select(m => m!.MetadataToken));
            if (methods.Count == 0)
            {
                Console.Error.WriteLine($"{args[2]} has no method {args[3]}.");
                return 2;
            }
            Console.Out.Write(decompiler.DecompileAsString(methods));
            return 0;
        }
        catch (Exception e)
        {
            Console.Error.WriteLine($"Couldn't decompile it: {e.Message}");
            return 2;
        }
    }
}
