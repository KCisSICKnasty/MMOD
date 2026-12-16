// Stand-ins for BepInEx 5's names that MMOD's plugins use (tests only).
namespace BepInEx
{
    [System.AttributeUsage(System.AttributeTargets.Class)]
    public sealed class BepInPlugin : System.Attribute
    {
        public BepInPlugin(string guid, string name, string version) { }
    }

    public abstract class BaseUnityPlugin
    {
        protected Logging.ManualLogSource Logger { get; } = new Logging.ManualLogSource();
    }
}

namespace BepInEx.Logging
{
    public sealed class ManualLogSource
    {
        public void LogInfo(object data) => System.Console.WriteLine("[Info] " + data);
        public void LogWarning(object data) => System.Console.WriteLine("[Warning] " + data);
        public void LogError(object data) => System.Console.WriteLine("[Error] " + data);
    }
}
