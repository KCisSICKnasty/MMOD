// MMOD-CSharp edit: a Unity (Mono) game's methods, edited as C#, compiled into a small assembly that
// MMOD loads into the game and points the game's methods at (see app/csharp_edit.cpp).
//
//   MMOD-CSharp edit <assembly.dll> <Namespace.Class> <shown.cs> <edited.cs> <out.dll> <name>
//
// shown.cs is the C# MMOD showed (a class, or a method with its overloads), edited.cs the same text
// after the user's changes. Only the code inside methods and properties may change (and the using
// lines): each changed method (or property get / set) becomes a static method of the class <Namespace>.<name> in the assembly <name>,
// taking the object as its first parameter (__this), so it reads the game's own fields. Mono doesn't
// check private access, so the references are made public in memory before compiling.
//
// A field's value (its initializer: `float speed = 5f;`) may change too, for fields of numbers and
// bools; constants can't (the game's code has their value written into it).
//
// Standard output, one line per changed method:
//   edit <method token, hex>\t<replacement method>\t<method name, or "Property (get)" / "(set)">\t<method name in the file>
// one line per changed field value (no assembly is written when only values changed):
//   value\t<field name>\t<static or instance>\t<the new value: a number, true or false>
// and one line per piece of code shown that didn't change:
//   same\t<its name, as above>
//
//   MMOD-CSharp mod <assembly.dll> <Namespace.Class> <shown.cs> <edited.cs> <out.dll> <name> <BepInEx core folder> <title>
//
// The same, made into a BepInEx 5 plugin (a mod that loads each time the game starts): the plugin
// patches each changed method with Harmony (a prefix that runs the edited version instead) and
// sets the changed static values when it loads. Values of objects' fields can't go into it (the
// objects don't exist yet): those are listed as
//   skipped\t<field name>
// On a problem the exit code is 2 and the reason goes to standard error (lines of the edited text
// numbered from 1).

using System.Reflection.Metadata;
using System.Reflection.Metadata.Ecma335;
using System.Text;
using ICSharpCode.Decompiler;
using ICSharpCode.Decompiler.CSharp;
using ICSharpCode.Decompiler.Metadata;
using ICSharpCode.Decompiler.TypeSystem;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using Microsoft.CodeAnalysis.CSharp.Syntax;
using DecompilerTypeKind = ICSharpCode.Decompiler.TypeSystem.TypeKind;
using IMethod = ICSharpCode.Decompiler.TypeSystem.IMethod;
using ITypeDefinition = ICSharpCode.Decompiler.TypeSystem.ITypeDefinition;
using ISymbol = Microsoft.CodeAnalysis.ISymbol;
using ITypeSymbol = Microsoft.CodeAnalysis.ITypeSymbol;
using MetadataReference = Microsoft.CodeAnalysis.MetadataReference;

namespace MMOD.CSharp;

internal sealed class EditFailed(string message) : Exception(message);

// base.X() in an edited method, at this line of the replacement's source.
internal sealed class BaseUsed(int line) : Exception
{
    public int Line { get; } = line;
}

internal static class Edit
{
    private const string Wrapper = "__MMODShown";

    // A BepInEx plugin's: where BepInEx.dll and 0Harmony.dll are, and the mod's title.
    private sealed record ModOptions(string Core, string Title);

    public static int Run(string[] args)
    {
        var mod = args.Length > 0 && args[0] == "mod";
        if (args.Length < (mod ? 9 : 7))
        {
            Console.Error.WriteLine(mod ? "Usage: MMOD-CSharp mod <assembly> <Namespace.Class> <shown.cs> <edited.cs> <out.dll> <name> <BepInEx core folder> <title>"
                                        : "Usage: MMOD-CSharp edit <assembly> <Namespace.Class> <shown.cs> <edited.cs> <out.dll> <name>");
            return 2;
        }
        try
        {
            foreach (var line in Compile(args[1], args[2], File.ReadAllText(args[3]), File.ReadAllText(args[4]), args[5], args[6],
                                         mod ? new ModOptions(args[7], args[8]) : null))
                Console.Out.WriteLine(line);
            return 0;
        }
        catch (EditFailed e)
        {
            Console.Error.WriteLine(e.Message);
            return 2;
        }
    }

    // The replacement assembly's lines (see the top), or EditFailed.
    private static List<string> Compile(string assemblyPath, string className, string shown, string edited, string outDll, string name,
                                        ModOptions? mod = null)
    {
        if (!File.Exists(assemblyPath)) throw new EditFailed($"The assembly {assemblyPath} doesn't exist.");
        var shownTree = Parse(shown, out _);
        var editedTree = Parse(edited, out int wrapperLines);
        var parseErrors = editedTree.GetDiagnostics().Where(d => d.Severity == DiagnosticSeverity.Error).ToList();
        if (parseErrors.Count > 0) throw new EditFailed(Describe(parseErrors[0], l => l - wrapperLines));

        // Constructors run once, as the object is made: editing them isn't possible yet.
        var shownCtors = shownTree.GetRoot().DescendantNodes().OfType<ConstructorDeclarationSyntax>().ToList();
        var editedCtors = editedTree.GetRoot().DescendantNodes().OfType<ConstructorDeclarationSyntax>().ToList();
        for (int i = 0; i < Math.Min(shownCtors.Count, editedCtors.Count); i++)
        {
            if (shownCtors[i].NormalizeWhitespace().ToFullString() != editedCtors[i].NormalizeWhitespace().ToFullString())
                throw new EditFailed($"Line {Line(editedCtors[i]) - wrapperLines}: constructors (where {editedCtors[i].Identifier.Text} objects are made) can't be edited, only methods and properties.");
        }
        // Only method bodies and fields' values may change: the rest (names, types, parameters) must stay as shown.
        var a = Skeleton(shownTree);
        var b = Skeleton(editedTree);
        if (a != b) throw new EditFailed("Only the code inside methods and properties, and the values of fields, can be changed, not names, " +
                                         "types, parameters or new methods. " + FirstDifference(a, b));
        var simple = className[(className.LastIndexOfAny(['.', '+']) + 1)..];
        var values = Values(shownTree, editedTree, simple, wrapperLines);
        var shownCode = CodeOf(shownTree, simple);
        var editedCode = CodeOf(editedTree, simple);
        var changed = new List<(Code shown, Code edited)>();
        for (int i = 0; i < shownCode.Count && i < editedCode.Count; i++)
        {
            if (Text(shownCode[i].Body) != Text(editedCode[i].Body)) changed.Add((shownCode[i], editedCode[i]));
        }
        if (changed.Count == 0 && values.Count > 0 && mod == null) return values;
        if (mod != null)
        {
            if (changed.Count == 0 && values.All(v => v.Split('\t')[2] != "static"))
            {
                throw new EditFailed("Only objects' values changed, and those can't go into a mod (the objects don't exist yet " +
                                     "when it loads). Apply them to the game instead.");
            }
            var readOnly = Fields(editedTree, simple).Where(f => f.Field.Modifiers.Any(SyntaxKind.StaticKeyword) &&
                                                                 f.Field.Modifiers.Any(SyntaxKind.ReadOnlyKeyword))
                                                     .Select(f => f.Variable.Identifier.Text).ToHashSet();
            var bad = values.Select(v => v.Split('\t')[1]).FirstOrDefault(readOnly.Contains);
            if (bad != null)
            {
                throw new EditFailed($"{bad} is static readonly: Mono builds its value into the game's code as it compiles it, so " +
                                     "a mod can't reliably change it. Change the number in the methods that use it.");
            }
        }
        if (changed.Count == 0 && values.Count == 0)
        {
            // Changed code of a class inside it: that class is edited from its own C# source.
            var inner = Changed(shownTree, editedTree, simple);
            throw new EditFailed(inner != null
                ? $"{inner} is a class of its own inside {simple}: show {inner}'s C# source to edit its code."
                : "Nothing changed in the methods of " + simple + ".");
        }

        var dir = Path.GetDirectoryName(Path.GetFullPath(assemblyPath))!;
        var module = new PEFile(assemblyPath);
        var resolver = new UniversalAssemblyResolver(assemblyPath, false, module.DetectTargetFrameworkId());
        resolver.AddSearchDirectory(dir);
        var decompiler = new CSharpDecompiler(assemblyPath, resolver, new DecompilerSettings { ThrowOnAssemblyResolveErrors = false });
        var type = decompiler.TypeSystem.MainModule.GetTypeDefinition(new FullTypeName(className))
                   ?? throw new EditFailed($"There's no class {className} in {Path.GetFileName(assemblyPath)}.");
        if (type.TypeParameterCount > 0) throw new EditFailed($"{simple} is a generic class: its methods can't be edited.");

        var methods = changed.Select(c => Plan(decompiler, type, c.shown, c.edited)).ToList();

        var references = References(assemblyPath, dir);
        if (mod != null)
        {
            foreach (var file in new[] { "BepInEx.dll", "0Harmony.dll" })
            {
                var path = Path.Combine(mod.Core, file);
                if (!File.Exists(path)) throw new EditFailed($"BepInEx's {file} isn't in {mod.Core}: install BepInEx 5 in the game first.");
                references.Add(MetadataReference.CreateFromFile(path));
            }
        }
        var options = new CSharpCompilationOptions(OutputKind.DynamicallyLinkedLibrary, allowUnsafe: true,
                                                   optimizationLevel: OptimizationLevel.Release);
        var compilation = CSharpCompilation.Create(name, null, references, options);
        var source = Source(editedTree, type, methods, name);
        SyntaxTree tree;
        try
        {
            tree = Rewrite(compilation, source, type, methods);
        }
        catch (BaseUsed used)
        {
            var at = EditedLine(CSharpSyntaxTree.ParseText(source), editedTree, methods, used.Line, wrapperLines);
            throw new EditFailed((at > 0 ? $"Line {at}: " : "") +
                                 "base. (the parent class's own version) can't be used here: only in methods of classes, not structs or static methods.");
        }
        var final = compilation.AddSyntaxTrees(tree);
        SyntaxTree? plugin = null;
        if (mod != null)
        {
            plugin = CSharpSyntaxTree.ParseText(PluginSource(editedTree, type, methods, values, name, mod.Title));
            final = final.AddSyntaxTrees(plugin);
        }
        using var stream = new MemoryStream();
        var result = final.Emit(stream);
        if (!result.Success)
        {
            var errors = result.Diagnostics.Where(d => d.Severity == DiagnosticSeverity.Error).ToList();
            var first = errors.Where(d => d.Location.SourceTree == tree).OrderBy(d => d.Location.SourceSpan.Start).FirstOrDefault();
            if (first == null) throw new EditFailed("The mod's own code didn't compile (a problem in MMOD): " + errors[0].GetMessage());
            throw new EditFailed(Describe(first, line => EditedLine(tree, editedTree, methods, line, wrapperLines)));
        }
        var bytes = stream.ToArray();
        if (tree.GetRoot().ToFullString().Contains(BaseCalls.Marker + "<")) bytes = BaseCalls.Fix(bytes, dir);
        File.WriteAllBytes(outDll, bytes);
        var lines = methods.Select(x => $"edit {MetadataTokens.GetToken(x.Method.MetadataToken):X8}\t{x.PatchName}\t{x.Label}\t{x.Method.Name}").ToList();
        lines.AddRange(mod == null ? values : values.Where(v => v.Split('\t')[2] != "static").Select(v => "skipped\t" + v.Split('\t')[1]));
        // What was shown and stays as it was (so an earlier edit of it can be taken back).
        for (int i = 0; i < shownCode.Count && i < editedCode.Count; i++)
        {
            if (Text(shownCode[i].Body) == Text(editedCode[i].Body)) lines.Add("same\t" + Label(shownCode[i]));
        }
        return lines;
    }

    // ILSpy writes a lone method at the top level; it's read inside a class (wrapperLines: the lines
    // that adds before the method, for error line numbers).
    private static SyntaxTree Parse(string text, out int wrapperLines)
    {
        wrapperLines = 0;
        var tree = CSharpSyntaxTree.ParseText(text);
        var root = tree.GetCompilationUnitRoot();
        if (root.Members.All(m => m is BaseNamespaceDeclarationSyntax or BaseTypeDeclarationSyntax or DelegateDeclarationSyntax)) return tree;
        var end = root.Usings.Count > 0 ? root.Usings.Last().FullSpan.End : 0;
        wrapperLines = 1;
        return CSharpSyntaxTree.ParseText(text[..end] + "class " + Wrapper + " {\n" + text[end..] + "\n}");
    }

    // The tree without using lines, with the code of every method and property emptied and fields'
    // values left out, laid out the same way (properties written `=> x` as `{ get {} }`).
    private static string Skeleton(SyntaxTree tree)
    {
        var root = tree.GetCompilationUnitRoot();
        root = root.WithUsings(default);
        root = root.ReplaceNodes(root.DescendantNodes().Where(n => n is MethodDeclarationSyntax or AccessorDeclarationSyntax or PropertyDeclarationSyntax ||
                                                                   (n is VariableDeclaratorSyntax && n.Parent?.Parent is FieldDeclarationSyntax)),
            (_, n) => n switch
            {
                VariableDeclaratorSyntax v => v.WithInitializer(null),
                MethodDeclarationSyntax m => m.WithBody(SyntaxFactory.Block()).WithExpressionBody(null).WithSemicolonToken(default),
                AccessorDeclarationSyntax a when a.Body != null || a.ExpressionBody != null =>
                    a.WithBody(SyntaxFactory.Block()).WithExpressionBody(null).WithSemicolonToken(default),
                PropertyDeclarationSyntax p when p.ExpressionBody != null =>
                    p.WithExpressionBody(null).WithSemicolonToken(default).WithAccessorList(SyntaxFactory.AccessorList(
                        SyntaxFactory.SingletonList(SyntaxFactory.AccessorDeclaration(SyntaxKind.GetAccessorDeclaration, SyntaxFactory.Block())))),
                _ => n,
            });
        return root.NormalizeWhitespace().ToFullString();
    }

    // The fields of the shown class (not of classes inside it), in order.
    private static List<(FieldDeclarationSyntax Field, VariableDeclaratorSyntax Variable)> Fields(SyntaxTree tree, string simple) =>
        tree.GetCompilationUnitRoot().DescendantNodes().OfType<TypeDeclarationSyntax>()
            .Where(t => t.Identifier.Text == simple || t.Identifier.Text == Wrapper)
            .SelectMany(t => t.Members.OfType<FieldDeclarationSyntax>())
            .SelectMany(f => f.Declaration.Variables.Select(v => (f, v)))
            .ToList();

    // The fields of the shown class whose value changed: "value" lines (see the top). Refuses
    // constants and anything but a number or true/false.
    private static List<string> Values(SyntaxTree shown, SyntaxTree edited, string simple, int wrapperLines)
    {
        // A class inside the shown one is edited from its own C# source.
        var innerBefore = shown.GetCompilationUnitRoot().DescendantNodes().OfType<TypeDeclarationSyntax>()
                               .Where(t => t.Identifier.Text != simple && t.Identifier.Text != Wrapper).ToList();
        var innerAfter = edited.GetCompilationUnitRoot().DescendantNodes().OfType<TypeDeclarationSyntax>()
                               .Where(t => t.Identifier.Text != simple && t.Identifier.Text != Wrapper).ToList();
        for (int i = 0; i < innerBefore.Count && i < innerAfter.Count; i++)
        {
            static IEnumerable<string?> Inits(TypeDeclarationSyntax t) =>
                t.Members.OfType<FieldDeclarationSyntax>().SelectMany(f => f.Declaration.Variables)
                 .Select(v => v.Initializer?.Value.NormalizeWhitespace().ToFullString());
            if (!Inits(innerBefore[i]).SequenceEqual(Inits(innerAfter[i])))
            {
                throw new EditFailed($"{innerAfter[i].Identifier.Text} is a class of its own inside {simple}: show " +
                                     $"{innerAfter[i].Identifier.Text}'s C# source to change its values.");
            }
        }
        var before = Fields(shown, simple);
        var after = Fields(edited, simple);
        var lines = new List<string>();
        for (int i = 0; i < before.Count && i < after.Count; i++)
        {
            var (field, variable) = after[i];
            var was = before[i].Variable.Initializer?.Value.NormalizeWhitespace().ToFullString();
            var now = variable.Initializer?.Value.NormalizeWhitespace().ToFullString();
            if (was == now) continue;
            var name = variable.Identifier.Text;
            var line = Line(variable) - wrapperLines;
            if (field.Modifiers.Any(SyntaxKind.ConstKeyword))
            {
                throw new EditFailed($"Line {line}: {name} is a constant: the game's code has its value ({was}) written into each method " +
                                     "that uses it. Change that number in those methods instead.");
            }
            if (now == null) throw new EditFailed($"Line {line}: give {name} a value (or put back the one it had).");
            var value = Literal(variable.Initializer!.Value, field.Declaration.Type.ToString())
                        ?? throw new EditFailed($"Line {line}: {name}'s new value has to be a number{(field.Declaration.Type.ToString() == "bool" ? " or true/false" : "")} " +
                                                "written out (like 5, 2.5f or -1), not a calculation or a name.");
            var isStatic = field.Modifiers.Any(SyntaxKind.StaticKeyword);
            lines.Add($"value\t{name}\t{(isStatic ? "static" : "instance")}\t{value}");
        }
        return lines;
    }

    // A number or true/false written out (with a sign and C#'s suffixes), as plain text; null if
    // it's anything else or doesn't fit `type`.
    private static string? Literal(ExpressionSyntax expression, string type)
    {
        var negative = false;
        while (expression is PrefixUnaryExpressionSyntax u && (u.IsKind(SyntaxKind.UnaryMinusExpression) || u.IsKind(SyntaxKind.UnaryPlusExpression)))
        {
            negative ^= u.IsKind(SyntaxKind.UnaryMinusExpression);
            expression = u.Operand;
        }
        while (expression is ParenthesizedExpressionSyntax p) expression = p.Expression;
        while (expression is CastExpressionSyntax c) expression = c.Expression;
        if (expression is not LiteralExpressionSyntax literal) return null;
        var value = literal.Token.Value;
        var numeric = type is "float" or "double" or "int" or "uint" or "long" or "ulong" or "short" or "ushort" or "byte" or "sbyte"
                      or "Single" or "Double" or "Int32" or "UInt32" or "Int64" or "UInt64" or "Int16" or "UInt16" or "Byte" or "SByte";
        switch (value)
        {
            case bool b when !negative && type is "bool" or "Boolean":
                return b ? "true" : "false";
            case float or double or decimal when type is "float" or "double" or "Single" or "Double":
            {
                var d = Convert.ToDouble(value, System.Globalization.CultureInfo.InvariantCulture);
                return (negative ? -d : d).ToString("R", System.Globalization.CultureInfo.InvariantCulture);
            }
            case int or uint or long or ulong when numeric:
            {
                var n = new System.Numerics.BigInteger(Convert.ToDecimal(value));
                if (negative) n = -n;
                if (type is "float" or "double" or "Single" or "Double") return ((double)n).ToString("R", System.Globalization.CultureInfo.InvariantCulture);
                return n.ToString();
            }
            default:
                return null;
        }
    }

    private static string FirstDifference(string a, string b)
    {
        var x = a.Split('\n');
        var y = b.Split('\n');
        for (int i = 0; i < Math.Max(x.Length, y.Length); i++)
        {
            var l = i < x.Length ? x[i].Trim() : "";
            var r = i < y.Length ? y[i].Trim() : "";
            if (l != r) return $"It was: {Shorten(l)}  Now: {Shorten(r)}";
        }
        return "";
    }

    private static string Shorten(string s) => s.Length > 100 ? s[..100] + "…" : (s.Length == 0 ? "(nothing)" : s);

    // A piece of code that can be edited: a method's, or a property's get or set ("method", "get", "set").
    // Body is a block or `=> expression`.
    private sealed record Code(string Name, string Part, SyntaxNode Member, SyntaxNode Body);

    // A changed one: the game's method it is, and its replacement's name and signature.
    private sealed record Planned(IMethod Method, Code Edited, string PatchName, string ReturnType, List<string> Parameters,
                                  string Modifiers, string Label);

    // The code of the shown class itself (not of its nested classes), in order.
    private static List<Code> CodeOf(SyntaxTree tree, string simple)
    {
        var out_ = new List<Code>();
        foreach (var t in tree.GetCompilationUnitRoot().DescendantNodes().OfType<TypeDeclarationSyntax>()
                     .Where(t => t.Identifier.Text == simple || t.Identifier.Text == Wrapper))
        {
            foreach (var member in t.Members)
            {
                if (member is MethodDeclarationSyntax m && ((SyntaxNode?)m.Body ?? m.ExpressionBody) is { } body)
                    out_.Add(new Code(m.Identifier.Text, "method", m, body));
                if (member is not PropertyDeclarationSyntax p) continue;
                if (p.ExpressionBody != null)
                {
                    out_.Add(new Code(p.Identifier.Text, "get", p, p.ExpressionBody));
                    continue;
                }
                foreach (var a in p.AccessorList?.Accessors ?? default)
                {
                    var part = a.Keyword.Text;
                    if ((part == "get" || part == "set") && ((SyntaxNode?)a.Body ?? a.ExpressionBody) is { } code)
                        out_.Add(new Code(p.Identifier.Text, part, p, code));
                }
            }
        }
        return out_;
    }

    private static string Text(SyntaxNode body) => body.NormalizeWhitespace().ToFullString();

    // How a piece of code is named to the user: "TakeDamage", or "Health (get)".
    private static string Label(Code c) => c.Part == "method" ? c.Name : $"{c.Name} ({c.Part})";

    // The first class (other than `simple`) whose code differs between the two trees, or null.
    private static string? Changed(SyntaxTree a, SyntaxTree b, string simple)
    {
        var x = a.GetRoot().DescendantNodes().OfType<TypeDeclarationSyntax>().Where(t => t.Identifier.Text != simple).ToList();
        var y = b.GetRoot().DescendantNodes().OfType<TypeDeclarationSyntax>().Where(t => t.Identifier.Text != simple).ToList();
        for (int i = 0; i < Math.Min(x.Count, y.Count); i++)
        {
            var codeX = CodeOf(x[i].SyntaxTree, x[i].Identifier.Text).Select(c => Text(c.Body));
            var codeY = CodeOf(y[i].SyntaxTree, y[i].Identifier.Text).Select(c => Text(c.Body));
            if (!codeX.SequenceEqual(codeY)) return y[i].Identifier.Text;
        }
        return null;
    }

    // The game's method a changed piece of code is, and how its replacement is declared.
    private static Planned Plan(CSharpDecompiler decompiler, ITypeDefinition type, Code shown, Code edited)
    {
        IMethod m;
        string returns, label;
        var parameters = new List<string>();
        var mods = "";
        if (edited.Member is MethodDeclarationSyntax decl)
        {
            m = Find(decompiler, type, (MethodDeclarationSyntax)shown.Member);
            returns = decl.ReturnType.ToString();
            parameters.AddRange(decl.ParameterList.Parameters.Select(p => p.WithAttributeLists(default).ToString()));
            mods = string.Join(" ", decl.Modifiers.Where(t => t.IsKind(SyntaxKind.UnsafeKeyword) || t.IsKind(SyntaxKind.AsyncKeyword))
                                                  .Select(t => t.Text));
            label = m.Name;
        }
        else
        {
            var property = (PropertyDeclarationSyntax)edited.Member;
            var p = type.Properties.FirstOrDefault(x => x.Name == edited.Name && !x.IsIndexer)
                    ?? throw new EditFailed($"Couldn't find the property {edited.Name} of {type.Name}.");
            m = (edited.Part == "get" ? p.Getter : p.Setter) ?? throw new EditFailed($"{edited.Name} has no {edited.Part} in the game.");
            returns = edited.Part == "get" ? property.Type.ToString() : "void";
            if (edited.Part == "set") parameters.Add(property.Type + " value");
            label = Label(edited);
        }
        if (m.TypeParameters.Count > 0) throw new EditFailed($"{label} is a generic method: it can't be edited.");
        if (m.IsAbstract || !m.HasBody) throw new EditFailed($"{label} has no code of its own to change.");
        return new Planned(m, edited, $"__Edited_{MetadataTokens.GetToken(m.MetadataToken):X8}", returns, parameters, mods, label);
    }

    // The game's method a shown method is (overloads told apart by their parameters, as ILSpy wrote them).
    private static IMethod Find(CSharpDecompiler decompiler, ITypeDefinition type, MethodDeclarationSyntax shown)
    {
        var name = shown.Identifier.Text;
        var count = shown.ParameterList.Parameters.Count;
        var candidates = type.Methods.Where(m => m.Name == name && m.Parameters.Count == count && !m.IsAccessor).ToList();
        if (candidates.Count == 1) return candidates[0];
        var wanted = shown.ParameterList.NormalizeWhitespace().ToFullString();
        foreach (var m in candidates)
        {
            var text = decompiler.DecompileAsString(m.MetadataToken);
            var decl = CodeOf(Parse(text, out _), Wrapper).Select(c => c.Member).OfType<MethodDeclarationSyntax>().FirstOrDefault();
            if (decl != null && decl.ParameterList.NormalizeWhitespace().ToFullString() == wanted) return m;
        }
        throw new EditFailed($"Couldn't tell which {name} of {type.Name} this is.");
    }

    // The game's assembly and what it uses (from its folder), made public in memory.
    private static List<MetadataReference> References(string assemblyPath, string dir)
    {
        var refs = new List<MetadataReference>();
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        var queue = new Queue<string>();
        queue.Enqueue(Path.GetFullPath(assemblyPath));
        foreach (var core in new[] { "mscorlib.dll", "netstandard.dll" })
            if (File.Exists(Path.Combine(dir, core))) queue.Enqueue(Path.Combine(dir, core));
        while (queue.Count > 0)
        {
            var file = queue.Dequeue();
            if (!seen.Add(Path.GetFileName(file))) continue;
            try
            {
                var (image, uses) = Publicize.Read(file, dir);
                refs.Add(MetadataReference.CreateFromImage(image));
                foreach (var u in uses)
                {
                    var next = Path.Combine(dir, u + ".dll");
                    if (File.Exists(next)) queue.Enqueue(next);
                }
            }
            catch (Exception)
            {
                // an assembly that can't be read: its types just aren't known
            }
        }
        // No core library next to the game's assembly (MMOD's tests): this runtime's.
        if (!seen.Contains("mscorlib.dll") && !seen.Contains("netstandard.dll"))
        {
            var runtime = Path.GetDirectoryName(typeof(object).Assembly.Location)!;
            foreach (var f in new[] { "System.Private.CoreLib.dll", "System.Runtime.dll", "netstandard.dll" })
                refs.Add(MetadataReference.CreateFromFile(Path.Combine(runtime, f)));
        }
        return refs;
    }

    // The replacement class, before names of the game's class are made explicit (Rewrite).
    // The plugin: patches (Harmony prefixes) that run each edited method in place of the game's, and the
    // changed static values set as it loads.
    private static string PluginSource(SyntaxTree edited, ITypeDefinition type, List<Planned> methods, List<string> values, string name,
                                       string title)
    {
        var sb = new StringBuilder(Usings(edited, type));
        var ns = type.Namespace;
        var orig = "global::" + type.FullName.Replace('+', '.');
        var edits = "global::" + (ns.Length > 0 ? ns + "." : "") + name;
        var isStruct = type.Kind == DecompilerTypeKind.Struct;
        static string Quote(string s) => SymbolDisplay.FormatLiteral(s, true);
        if (ns.Length > 0) sb.AppendLine($"namespace {ns} {{");
        sb.AppendLine($"[global::BepInEx.BepInPlugin({Quote("mmod." + name)}, {Quote(title)}, \"1.0.0\")]");
        sb.AppendLine($"public sealed class {name}_Plugin : global::BepInEx.BaseUnityPlugin {{");
        sb.AppendLine("private void Awake() {");
        sb.AppendLine($"var harmony = new global::HarmonyLib.Harmony({Quote("mmod." + name)});");
        sb.AppendLine($"var module = typeof({orig}).Module;");
        sb.AppendLine("var changed = 0;");
        // Each method found by its token, and checked to be the one it was (a game update moves
        // tokens): one that isn't is left alone and said in BepInEx's log.
        for (int i = 0; i < methods.Count; i++)
        {
            var x = methods[i];
            var types = x.Parameters.Select(p =>
            {
                var parameter = SyntaxFactory.ParseParameterList("(" + p + ")").Parameters[0];
                var byRef = parameter.Modifiers.Any(SyntaxKind.RefKeyword) || parameter.Modifiers.Any(SyntaxKind.OutKeyword) ||
                            parameter.Modifiers.Any(SyntaxKind.InKeyword);
                return $"typeof({parameter.Type})" + (byRef ? ".MakeByRefType()" : "");
            });
            sb.AppendLine("try {");
            sb.AppendLine($"var m = module.ResolveMethod(0x{MetadataTokens.GetToken(x.Method.MetadataToken):X8});");
            sb.AppendLine($"var expected = new global::System.Type[] {{ {string.Join(", ", types)} }};");
            sb.AppendLine($"if (!Same(m, typeof({orig}), {Quote(x.Method.Name)}, expected)) " +
                          $"Logger.LogWarning({Quote($"{x.Label} isn't where it was (the game was updated?): left as the game has it.")});");
            sb.AppendLine($"else {{ harmony.Patch(m, new global::HarmonyLib.HarmonyMethod(typeof({name}_Patches).GetMethod(\"P{i}\"))); changed++; }}");
            sb.AppendLine($"}} catch (global::System.Exception e) {{ Logger.LogError({Quote(x.Label + ": ")} + e.Message); }}");
        }
        foreach (var v in values)
        {
            var cols = v.Split('\t');
            if (cols[2] != "static") continue;
            sb.AppendLine($"try {{ var f = typeof({orig}).GetField({Quote(cols[1])}, (global::System.Reflection.BindingFlags)60); " +
                          $"f.SetValue(null, global::System.Convert.ChangeType({Quote(cols[3])}, f.FieldType, " +
                          "global::System.Globalization.CultureInfo.InvariantCulture)); changed++; } " +
                          $"catch (global::System.Exception e) {{ Logger.LogError({Quote(cols[1] + ": ")} + e.Message); }}");
        }
        sb.AppendLine($"Logger.LogInfo({Quote(title + ": ")} + changed + {Quote($" of {methods.Count + values.Count(v => v.Split('\t')[2] == "static")} change(s) made")});");
        sb.AppendLine("}");
        sb.AppendLine("private static bool Same(global::System.Reflection.MethodBase m, global::System.Type type, string name, global::System.Type[] parameters) {");
        sb.AppendLine("if (m == null || m.DeclaringType != type || m.Name != name) return false;");
        sb.AppendLine("var have = m.GetParameters();");
        sb.AppendLine("if (have.Length != parameters.Length) return false;");
        sb.AppendLine("for (int i = 0; i < have.Length; i++) if (have[i].ParameterType != parameters[i]) return false;");
        sb.AppendLine("return true;");
        sb.AppendLine("}");
        sb.AppendLine("}");
        sb.AppendLine($"public static class {name}_Patches {{");
        for (int i = 0; i < methods.Count; i++)
        {
            var x = methods[i];
            var ps = new List<string>();
            var args = new List<string>();
            if (!x.Method.IsStatic)
            {
                ps.Add((isStruct ? "ref " : "") + orig + " __instance");
                args.Add((isStruct ? "ref " : "") + "__instance");
            }
            for (int j = 0; j < x.Parameters.Count; j++)
            {
                var p = SyntaxFactory.ParseParameterList("(" + x.Parameters[j] + ")").Parameters[0];
                var how = p.Modifiers.Any(SyntaxKind.OutKeyword) ? "out " : p.Modifiers.Any(SyntaxKind.RefKeyword) ? "ref "
                    : p.Modifiers.Any(SyntaxKind.InKeyword) ? "in " : "";
                ps.Add((how == "" ? "" : "ref ") + p.Type + " __" + j);
                args.Add(how + "__" + j);
            }
            var returns = x.ReturnType != "void";
            if (returns) ps.Add("ref " + x.ReturnType + " __result");
            sb.AppendLine($"public static bool P{i}({string.Join(", ", ps)}) {{ {(returns ? "__result = " : "")}{edits}.{x.PatchName}({string.Join(", ", args)}); return false; }}");
        }
        sb.AppendLine("}");
        if (ns.Length > 0) sb.AppendLine("}");
        return sb.ToString();
    }

    // The edited text's using lines, and the class's nested types (and those of the classes around
    // it and of its base classes) by their short names, as inside the class.
    private static string Usings(SyntaxTree edited, ITypeDefinition type)
    {
        var root = edited.GetCompilationUnitRoot();
        var sb = new StringBuilder();
        foreach (var u in root.Usings) sb.AppendLine(u.ToString());
        var aliases = new HashSet<string>();
        for (var outer = type; outer != null; outer = outer.DeclaringTypeDefinition)
        {
            for (var t = outer; t != null && t.ParentModule == type.ParentModule;
                 t = t.DirectBaseTypes.FirstOrDefault(x => x.Kind != DecompilerTypeKind.Interface)?.GetDefinition())
            {
                foreach (var n in t.NestedTypes.Where(n => n.TypeParameterCount == t.TypeParameterCount && !n.Name.Contains('<')))
                {
                    if (aliases.Add(n.Name)) sb.AppendLine($"using {n.Name} = global::{n.FullName.Replace('+', '.')};");
                }
            }
        }
        return sb.ToString();
    }

    private static string Source(SyntaxTree edited, ITypeDefinition type, List<Planned> methods, string name)
    {
        var root = edited.GetCompilationUnitRoot();
        var sb = new StringBuilder();
        foreach (var u in root.Usings) sb.AppendLine(u.ToString());
        // The class's nested types (and those of the classes around it and of its base classes), by
        // their short names, as inside the class.
        var aliases = new HashSet<string>();
        for (var outer = type; outer != null; outer = outer.DeclaringTypeDefinition)
        {
            for (var t = outer; t != null && t.ParentModule == type.ParentModule;
                 t = t.DirectBaseTypes.FirstOrDefault(x => x.Kind != DecompilerTypeKind.Interface)?.GetDefinition())
            {
                foreach (var n in t.NestedTypes.Where(n => n.TypeParameterCount == t.TypeParameterCount && !n.Name.Contains('<')))
                {
                    if (aliases.Add(n.Name)) sb.AppendLine($"using {n.Name} = global::{n.FullName.Replace('+', '.')};");
                }
            }
        }
        var ns = type.Namespace;
        if (ns.Length > 0) sb.AppendLine($"namespace {ns} {{");
        sb.AppendLine($"public static class {name} {{");
        var orig = "global::" + type.FullName.Replace('+', '.');
        foreach (var x in methods)
        {
            var ps = new List<string>();
            if (!x.Method.IsStatic) ps.Add((type.Kind == DecompilerTypeKind.Struct ? "ref " : "") + orig + " __this");
            ps.AddRange(x.Parameters);
            sb.AppendLine($"public static {x.Modifiers} {x.ReturnType} {x.PatchName}({string.Join(", ", ps)})");
            // the body keeps its lines, so errors can be found in the edited text again
            sb.AppendLine(x.Edited.Body is ArrowExpressionClauseSyntax arrow
                              ? "=> " + arrow.Expression.ToFullString() + ";"
                              : x.Edited.Body.ToFullString());
        }
        // base.X() becomes __Base<TheBaseClass>(__this).X(), and BaseCalls makes that call the base
        // class's own X (not the override) once compiled.
        sb.AppendLine($"public static T {BaseCalls.Marker}<T>(object self) => (T)self;");
        sb.AppendLine("}");
        if (ns.Length > 0) sb.AppendLine("}");
        return sb.ToString();
    }

    // In the class, `this` and its members' bare names mean the object's: here they become __this.X
    // (or Class.X for static ones). Names that don't bind are looked up in the class, until none are left.
    private static SyntaxTree Rewrite(CSharpCompilation compilation, string source, ITypeDefinition type, List<Planned> methods)
    {
        var orig = "global::" + type.FullName.Replace('+', '.');
        var tree = CSharpSyntaxTree.ParseText(source);
        for (int pass = 0; pass < 6; pass++)
        {
            var comp = compilation.AddSyntaxTrees(tree);
            var model = comp.GetSemanticModel(tree);
            var origSymbol = comp.GetTypeByMetadataName(type.ReflectionName);
            if (origSymbol == null) return tree;
            var edits = new Dictionary<SyntaxNode, SyntaxNode>();
            foreach (var method in tree.GetRoot().DescendantNodes().OfType<MethodDeclarationSyntax>())
            {
                var planned = methods.FirstOrDefault(x => x.PatchName == method.Identifier.Text);
                if (planned == null) continue;
                var isStatic = planned.Method.IsStatic;
                foreach (var node in ((SyntaxNode?)method.Body ?? method.ExpressionBody)!.DescendantNodes())
                {
                    if (node is ThisExpressionSyntax)
                    {
                        edits[node] = SyntaxFactory.IdentifierName("__this").WithTriviaFrom(node);
                        continue;
                    }
                    if (node is BaseExpressionSyntax)
                    {
                        if (isStatic || type.Kind == DecompilerTypeKind.Struct || origSymbol.BaseType == null) throw new BaseUsed(Line(node));
                        var parent = origSymbol.BaseType.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat);
                        edits[node] = SyntaxFactory.ParseExpression($"{BaseCalls.Marker}<{parent}>(__this)").WithTriviaFrom(node);
                        continue;
                    }
                    if (node is not SimpleNameSyntax name) continue;
                    if (node.Parent is MemberAccessExpressionSyntax ma && ma.Name == node) continue;
                    if (node.Parent is QualifiedNameSyntax or MemberBindingExpressionSyntax or NameColonSyntax or NameEqualsSyntax) continue;
                    if (node.Parent is AssignmentExpressionSyntax asg && asg.Left == node && asg.Parent is InitializerExpressionSyntax) continue;
                    if (SyntaxFacts.IsInTypeOnlyContext(name)) continue;
                    var info = model.GetSymbolInfo(name);
                    var bound = info.Symbol ?? info.CandidateSymbols.FirstOrDefault();
                    if (bound is ILocalSymbol or IParameterSymbol or IRangeVariableSymbol or ILabelSymbol) continue;
                    // In the class its own member comes before a type of the same name.
                    if (bound != null && bound is not ITypeSymbol && bound is not INamespaceSymbol) continue;
                    var member = Lookup(origSymbol, name.Identifier.Text);
                    if (member == null || (!member.IsStatic && isStatic)) continue;
                    edits[node] = SyntaxFactory.MemberAccessExpression(SyntaxKind.SimpleMemberAccessExpression,
                        SyntaxFactory.ParseExpression(member.IsStatic ? orig : "__this"), name.WithoutTrivia()).WithTriviaFrom(node);
                }
            }
            if (edits.Count == 0)
            {
                // A static method reached through __this (it shares its name with an instance one): through the class.
                foreach (var d in comp.GetDiagnostics().Where(d => d.Id == "CS0176"))
                {
                    var at = tree.GetRoot().FindNode(d.Location.SourceSpan);
                    var access = at.AncestorsAndSelf().OfType<MemberAccessExpressionSyntax>()
                                   .FirstOrDefault(m => m.Expression is IdentifierNameSyntax { Identifier.Text: "__this" });
                    if (access != null) edits[access.Expression] = SyntaxFactory.ParseExpression(orig).WithTriviaFrom(access.Expression);
                }
                if (edits.Count == 0) return tree;
            }
            tree = CSharpSyntaxTree.ParseText(tree.GetRoot().ReplaceNodes(edits.Keys, (o, _) => edits[o]).ToFullString());
        }
        return tree;
    }

    private static int Line(SyntaxNode node) => node.GetLocation().GetLineSpan().StartLinePosition.Line + 1;

    private static ISymbol? Lookup(INamedTypeSymbol type, string name)
    {
        for (var t = type; t != null; t = t.BaseType)
        {
            var m = t.GetMembers(name).FirstOrDefault(x => x is not ITypeSymbol);
            if (m != null) return m;
        }
        return null;
    }

    // A line of the replacement's source as a line of the edited text (bodies keep their lines).
    private static int EditedLine(SyntaxTree tree, SyntaxTree edited, List<Planned> methods, int line, int wrapperLines)
    {
        foreach (var decl in tree.GetRoot().DescendantNodes().OfType<MethodDeclarationSyntax>())
        {
            var body = (SyntaxNode?)decl.Body ?? decl.ExpressionBody!;
            var span = body.GetLocation().GetLineSpan();
            if (line < span.StartLinePosition.Line + 1 || line > span.EndLinePosition.Line + 1) continue;
            var original = methods.FirstOrDefault(x => x.PatchName == decl.Identifier.Text)?.Edited.Body;
            if (original == null) continue;
            var start = original.GetLocation().GetLineSpan().StartLinePosition.Line + 1;
            return start + (line - (span.StartLinePosition.Line + 1)) - wrapperLines;
        }
        return 0;
    }

    private static string Describe(Diagnostic d, Func<int, int> toEdited)
    {
        var line = toEdited(d.Location.GetLineSpan().StartLinePosition.Line + 1);
        return (line > 0 ? $"Line {line}: " : "") + d.GetMessage().Replace("__this.", "").Replace("__this", "this");
    }
}
