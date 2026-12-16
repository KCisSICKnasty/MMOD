// base.X() in an edited method. The edit runs outside the class, where C# has no `base`, so Edit.cs
// writes it as __Base<TheBaseClass>(__this).X(). Once compiled, each __Base call is taken out (the
// object stays where it was) and the call that uses that object becomes a direct call (not virtual)
// of the nearest base class's own X: what `base.X()` compiles to inside the class.

using Mono.Cecil;
using Mono.Cecil.Cil;

namespace MMOD.CSharp;

internal static class BaseCalls
{
    public const string Marker = "__Base";

    public static byte[] Fix(byte[] image, string gameDir)
    {
        var resolver = new DefaultAssemblyResolver();
        resolver.AddSearchDirectory(gameDir);
        using var assembly = AssemblyDefinition.ReadAssembly(new MemoryStream(image), new ReaderParameters { AssemblyResolver = resolver });
        var module = assembly.MainModule;
        bool changed = false;
        foreach (var type in module.Types)
        {
            foreach (var method in type.Methods.Where(m => m.HasBody && m.Name != Marker))
            {
                var il = method.Body.Instructions;
                for (int i = 0; i < il.Count; i++)
                {
                    if (il[i].OpCode != OpCodes.Call || il[i].Operand is not GenericInstanceMethod g || g.Name != Marker) continue;
                    var parent = g.GenericArguments[0];
                    var call = Consumer(il, i);
                    if (call == null || call.Operand is not MethodReference target)
                        throw new EditFailed("Couldn't work out a base. call in the edit.");
                    var own = Nearest(parent, target, module)
                              ?? throw new EditFailed($"Couldn't find the base class's own {target.Name}.");
                    call.OpCode = OpCodes.Call;
                    call.Operand = own;
                    // the object stays on the stack for the call
                    il[i].OpCode = OpCodes.Nop;
                    il[i].Operand = null;
                    changed = true;
                }
            }
        }
        if (!changed) return image;
        using var output = new MemoryStream();
        assembly.Write(output);
        return output.ToArray();
    }

    // The call that takes the object __Base left on the stack (the first that pops below it).
    private static Instruction? Consumer(IList<Instruction> il, int at)
    {
        int depth = 1;
        for (int i = at + 1; i < il.Count; i++)
        {
            var ins = il[i];
            var pops = Pops(ins);
            if (pops >= depth) return ins.OpCode == OpCodes.Call || ins.OpCode == OpCodes.Callvirt ? ins : null;
            depth += Pushes(ins) - pops;
            if (ins.OpCode.FlowControl is FlowControl.Branch or FlowControl.Cond_Branch or FlowControl.Return or FlowControl.Throw)
                return null;
        }
        return null;
    }

    private static int Pops(Instruction ins)
    {
        var op = ins.OpCode;
        if (op.StackBehaviourPop == StackBehaviour.Varpop)
        {
            if (ins.Operand is not IMethodSignature sig) return 0;
            var n = sig.Parameters.Count;
            if (sig.HasThis && op != OpCodes.Newobj) n++;
            return n;
        }
        return op.StackBehaviourPop switch
        {
            StackBehaviour.Pop0 => 0,
            StackBehaviour.Pop1 or StackBehaviour.Popi or StackBehaviour.Popref => 1,
            StackBehaviour.Pop1_pop1 or StackBehaviour.Popi_pop1 or StackBehaviour.Popi_popi or StackBehaviour.Popi_popi8 or
                StackBehaviour.Popi_popr4 or StackBehaviour.Popi_popr8 or StackBehaviour.Popref_pop1 or StackBehaviour.Popref_popi => 2,
            StackBehaviour.Popi_popi_popi or StackBehaviour.Popref_popi_popi or StackBehaviour.Popref_popi_popi8 or
                StackBehaviour.Popref_popi_popr4 or StackBehaviour.Popref_popi_popr8 or StackBehaviour.Popref_popi_popref => 3,
            _ => 0,
        };
    }

    private static int Pushes(Instruction ins)
    {
        var op = ins.OpCode;
        if (op.StackBehaviourPush == StackBehaviour.Varpush)
        {
            if (op == OpCodes.Newobj) return 1;
            return ins.Operand is IMethodSignature sig && sig.ReturnType.MetadataType != MetadataType.Void ? 1 : 0;
        }
        return op.StackBehaviourPush switch
        {
            StackBehaviour.Push0 => 0,
            StackBehaviour.Push1_push1 => 2,
            _ => 1,
        };
    }

    // The nearest class from `parent` up that has its own code for `target` (same name and parameters).
    private static MethodReference? Nearest(TypeReference parent, MethodReference target, ModuleDefinition module)
    {
        for (var t = parent; t != null;)
        {
            var def = t.Resolve();
            if (def == null) return null;
            var own = def.Methods.FirstOrDefault(m => m.Name == target.Name && !m.IsAbstract && m.HasThis &&
                                                      m.Parameters.Count == target.Parameters.Count &&
                                                      m.Parameters.Select(p => p.ParameterType.FullName)
                                                       .SequenceEqual(target.Parameters.Select(p => p.ParameterType.FullName)));
            if (own != null)
            {
                var reference = new MethodReference(own.Name, own.ReturnType, t)
                {
                    HasThis = own.HasThis, ExplicitThis = own.ExplicitThis, CallingConvention = own.CallingConvention,
                };
                foreach (var p in own.Parameters) reference.Parameters.Add(new ParameterDefinition(p.ParameterType));
                return module.ImportReference(reference);
            }
            t = def.BaseType;
        }
        return null;
    }
}
