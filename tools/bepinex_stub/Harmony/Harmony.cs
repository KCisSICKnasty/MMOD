// Stand-ins for HarmonyX's names that MMOD's plugins use (tests only).
namespace HarmonyLib
{
    public class HarmonyMethod
    {
        public HarmonyMethod(System.Reflection.MethodInfo method) { }
    }

    public class Harmony
    {
        public Harmony(string id) { }

        public System.Reflection.MethodInfo Patch(System.Reflection.MethodBase original, HarmonyMethod prefix = null,
                                                  HarmonyMethod postfix = null, HarmonyMethod transpiler = null,
                                                  HarmonyMethod finalizer = null) => null;
    }
}
