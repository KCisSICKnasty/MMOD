// A tiny stand-in for a Unity game's Mono runtime (mono-2.0-bdwgc.dll), for MMOD's tests: it
// exports the Mono embedding functions MMOD's helper calls, answering from a small made-up game
// (Assembly-CSharp with Game.PlayerStats, Game.Inventory, Game.GameManager, an enum and a nested
// class) whose objects are laid out in memory the way Mono lays them out (vtable, sync, fields).
// MMOD-TestTarget.exe loads it when started with --mono. Game.GameManager also has static methods
// MMOD can call (mono_runtime_invoke): ThreadId(), AddGold(int), Heal(PlayerStats, single),
// Greet(string), Fail().

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <list>
#include <string>
#include <vector>

#define EXPORT extern "C" __declspec(dllexport)

namespace {

using U32 = std::uint32_t;
struct Class;
struct Image;

struct Type {
    int code = 0;        // MONO_TYPE_*
    const char* name = "";
    Class* klass = nullptr;
};

struct Field {
    const char* name;
    Type* type;
    U32 offset;
    U32 flags;
};

struct Method {
    const char* name;
    const char* signature;  // e.g. "single"
    const char* param_name;  // the one parameter's name, if any
    U32 flags;
    U32 params;
    Type* returns;
    Class* klass;
    void* code;
    // Static methods MMOD may call: their parameters' types and what runs (params as Mono passes
    // them; *exception set to throw). Null: not callable here.
    std::vector<Type*> param_types{};
    void* (*invoke)(void* self, void** params, void** exception) = nullptr;
    U32 token = 0;  // its MethodDef token (mono_get_method), where the tests need one
};

struct VTable {
    Class* klass;
    void* statics;
};

struct Class {
    const char* ns;
    const char* name;
    Image* image;
    U32 token;
    Class* parent;
    Class* outer;
    std::int32_t size;
    bool value_type;
    Type* enum_base;
    std::vector<Field> fields;
    std::vector<Method> methods;
    VTable vtable{};
    Type type{};
    alignas(8) unsigned char statics[64]{};
    U32 flags = 0x100001;  // public, before-field-init
};

struct Table {
    Image* image;
    int id;
};

struct Image {
    const char* name;
    const char* file;
    std::vector<Class*> classes;  // in TypeDef order, from row 2 (row 1 is <Module>)
    std::vector<std::string> strings;
    Table typedefs{this, 0x02};
    Table methoddefs{this, 0x06};
    Table nested{this, 0x29};
    // What this assembly refers to elsewhere: assemblies by name, and types in them (each with the
    // AssemblyRef row it's in and the class Mono resolves it to).
    std::vector<const char*> assemblyRefs;
    std::vector<std::pair<U32, Class*>> typeRefs;
    Table typerefs{this, 0x01};
    Table asmrefs{this, 0x23};
    U32 string(const char* s) {
        strings.emplace_back(s);
        return static_cast<U32>(strings.size());
    }
};

struct Assembly {
    Image* image;
};

// A struct with methods (Game.Vec2 {float x, y}): called with its data, not a box. GameManager.spawn
// is one, a static field.
__declspec(noinline) void vec2_scale(float* v, float factor) {
    v[0] *= factor;
    v[1] *= factor;
}
void* callVec2Scale(void* self, void** params, void**) {
    vec2_scale(static_cast<float*>(self), *static_cast<float*>(params[0]));
    return nullptr;
}
void* callVec2Sum(void* self, void**, void**);
// ---- A tiny Unity scene (as in fake_il2cpp): GameObjects, Transforms, the scene view's methods ----

struct MonoTransform;
struct MonoGameObject {
    void* vtable;
    void* sync;
    std::int32_t id;
    const wchar_t* name;
    std::uint8_t active;
    MonoTransform* transform;
};
struct MonoTransform {
    void* vtable;
    void* sync;
    MonoGameObject* owner;
    std::vector<MonoTransform*>* children;
    float position[3];
    float scale[3];
};
struct MonoArray {  // {vtable, sync, bounds, max_length, items...}
    void* vtable;
    void* sync;
    void* bounds;
    std::uintptr_t length;
    void* items[16];
};
struct MonoVector3 {
    void* vtable;
    void* sync;
    float v[3];
};
void* mSceneCount(void*, void**, void**);
void* mSceneAt(void*, void** params, void**);
void* mSceneName(void* self, void**, void**);
void* mSceneRoots(void* self, void**, void**);
void* mFromId(void*, void** params, void**);
void* mId(void* self, void**, void**);
void* mName(void* self, void**, void**);
void* mTransform(void* self, void**, void**);
void* mActive(void* self, void**, void**);
void* mSetActive(void* self, void** params, void**);
void* mChildCount(void* self, void**, void**);
void* mChild(void* self, void** params, void** exception);
void* mOwner(void* self, void**, void**);
void* mSelf(void* self, void**, void**);
void* mFindAll(void*, void** params, void**);
void* mPosition(void* self, void**, void**);
void* mSetPosition(void* self, void** params, void**);

// ---- The made-up game's objects ---------------------------------------------------------------

struct StringObject {
    void* vtable;
    void* sync;
    std::int32_t length;  // 0x10
    wchar_t chars[128];   // 0x14
};
struct InventoryObject {
    void* vtable;
    void* sync;
    std::int32_t coins;  // 0x10
    std::int32_t items;  // 0x14
};
struct PlayerObject {
    void* vtable;
    void* sync;
    float health;                // 0x10
    std::int32_t gold;           // 0x14
    double speed;                // 0x18
    StringObject* name;          // 0x20
    InventoryObject* inventory;  // 0x28
    std::uint8_t alive;          // 0x30
};
struct ManagerObject {
    void* vtable;
    void* sync;
    PlayerObject* player;  // 0x10
    std::int32_t level;    // 0x18
};
// An obfuscated class (names in Malayalam letters, as some obfuscators make them).
struct ObfObject {
    void* vtable;
    void* sync;
    float value;        // 0x10
    std::int32_t prop;  // 0x14: a property's backing field
    ObfObject* self;    // 0x18
};
#define OBF_NS "\xE0\xB4\xA0\xE0\xB4\xA1"
#define OBF_CLASS "\xE0\xB4\xA2\xE0\xB4\xA3"
#define OBF_VALUE "\xE0\xB4\xA4"
#define OBF_INSTANCE "\xE0\xB4\xA5"
#define OBF_METHOD "\xE0\xB4\xA6"
#define OBF_PROP "\xE0\xB4\xA7"
struct ManagerStatics {
    ManagerObject* instance;  // 0
    std::int32_t difficulty;  // 8
};
// Objects' layouts: offsets and sizes follow the build (the 32-bit one, for 32-bit games' tests,
// has 4-byte pointers and an 8-byte object header).
constexpr std::uint32_t kHeader = 2 * sizeof(void*);
#define O(type, field) static_cast<std::uint32_t>(offsetof(type, field))

// The game's "JIT-compiled" methods: real code, so the address MMOD gets is runnable.
__declspec(noinline) void take_damage(PlayerObject* self, float amount) {
    self->health = self->health - amount;
}
// Editing C#: what the "compiled" edit of TakeDamage runs (see mono_domain_assembly_open).
__declspec(noinline) void edited_take_damage(PlayerObject* self, float) {
    self->health = 777.0f;
}
__declspec(noinline) float get_health(PlayerObject* self) {
    return self->health;
}
__declspec(noinline) void manager_update(ManagerObject* self) {
    take_damage(self->player, 0.0f);
}
__declspec(noinline) float obf_value(ObfObject* self) {
    return self->value * 2.0f;  // unlike get_health, so no linker merges the two
}
constexpr int kCodeSize = 16;

// Static methods MMOD can call (see "Calls" below).
void* callThreadId(void*, void**, void**);
void* callAddGold(void*, void** params, void**);
void* callHeal(void*, void** params, void** exception);
void* callGreet(void*, void** params, void**);
void* callGetLevel(void*, void**, void**);
void* callSetLevel(void*, void** params, void**);
void* callPlayer(void*, void**, void**);
void* callFail(void*, void**, void** exception);
void* callTakeDamage(void* self, void** params, void**);

struct World {
    Image corlib{"mscorlib", "C:\\FakeGame\\Game_Data\\Managed\\mscorlib.dll"};
    Image game{"Assembly-CSharp", "C:\\FakeGame\\Game_Data\\Managed\\Assembly-CSharp.dll"};
    // A second assembly of the same name, listed first, that the game doesn't use (as when a mod
    // loader loads its patched copy of Unity's and the file's is loaded too): its GameObject isn't
    // the game objects' class. The game's code refers to the real one (Assembly-CSharp's TypeRef).
    Image unused{"mscorlib", "C:\\FakeGame\\Game_Data\\Managed\\unused\\mscorlib.dll"};
    std::deque<Assembly> assemblies{{&unused}, {&corlib}, {&game}};  // a deque: loading more keeps these where they are
    // Assemblies MMOD loaded (its compiled C# edits), with their one class each.
    std::list<Image> loaded;
    std::list<Class> loadedClasses;
    std::list<std::string> loadedNames;
    Class object{"System", "Object", &corlib, 0x02000002, nullptr, nullptr, kHeader, false, nullptr, {}, {}};
    Class string{"System", "String", &corlib, 0x02000003, &object, nullptr, kHeader + 4, false, nullptr, {}, {}};
    Class player{"Game", "PlayerStats", &game, 0x02000002, &object, nullptr, sizeof(PlayerObject), false, nullptr, {}, {}};
    Class inventory{"Game", "Inventory", &game, 0x02000003, &object, nullptr, sizeof(InventoryObject), false, nullptr, {}, {}};
    Class manager{"Game", "GameManager", &game, 0x02000004, &object, nullptr, sizeof(ManagerObject), false, nullptr, {}, {}};
    Class difficulty{"Game", "Difficulty", &game, 0x02000005, nullptr, nullptr, kHeader + 4, true, nullptr, {}, {}};
    Class settings{"", "Settings", &game, 0x02000006, &object, &manager, kHeader + 8, false, nullptr, {}, {}};
    Class obf{OBF_NS, OBF_CLASS, &game, 0x02000007, &object, nullptr, sizeof(ObfObject), false, nullptr, {}, {}};
    Class int32_box{"System", "Int32", &corlib, 0x02000004, &object, nullptr, kHeader + 4, true, nullptr, {}, {}};
    Class vec2{"Game", "Vec2", &game, 0x02000008, nullptr, nullptr, kHeader + 8, true, nullptr, {}, {}};
    // Unity (kept with mscorlib, so the game's own assembly stays as the tests know it).
    Class uobject{"UnityEngine", "Object", &corlib, 0x02000005, &object, nullptr, kHeader + 8, false, nullptr, {}, {}};
    Class gameObject{"UnityEngine", "GameObject", &corlib, 0x02000006, &uobject, nullptr, sizeof(MonoGameObject), false, nullptr, {}, {}};
    Class component{"UnityEngine", "Component", &corlib, 0x02000007, &uobject, nullptr, kHeader + 8, false, nullptr, {}, {}};
    Class transform{"UnityEngine", "Transform", &corlib, 0x02000008, &component, nullptr, sizeof(MonoTransform), false, nullptr, {}, {}};
    Class vector3{"UnityEngine", "Vector3", &corlib, 0x02000009, nullptr, nullptr, kHeader + 12, true, nullptr, {}, {}};
    Class sceneStruct{"UnityEngine.SceneManagement", "Scene", &corlib, 0x0200000A, nullptr, nullptr, kHeader + 4, true, nullptr, {}, {}};
    Class sceneManager{"UnityEngine.SceneManagement", "SceneManager", &corlib, 0x0200000B, &object, nullptr, kHeader, false, nullptr, {}, {}};
    Class array{"System", "Array", &corlib, 0x0200000C, &object, nullptr, kHeader, false, nullptr, {}, {}};
    Class resources{"UnityEngine", "Resources", &corlib, 0x0200000D, &object, nullptr, kHeader, false, nullptr, {}, {}};
    Class unusedGameObject{"UnityEngine", "GameObject", &unused, 0x02000002, &object, nullptr, sizeof(MonoGameObject), false, nullptr, {}, {}};
    std::vector<MonoGameObject*> sceneObjects;
    std::vector<MonoTransform*> sceneRoots;
    Type single{0x0C, "System.Single"};
    Type int32{0x08, "System.Int32"};
    Type float64{0x0D, "System.Double"};
    Type boolean{0x02, "System.Boolean"};
    Type text{0x0E, "System.String"};
    Type nothing{0x01, "System.Void"};
    PlayerObject* the_player = nullptr;
    PlayerObject* spare_player = nullptr;  // a second PlayerStats nothing points to
    ManagerObject* the_manager = nullptr;
    PlayerObject* stray = nullptr;
    ObfObject* the_obf = nullptr;

    std::string gameFile;  // the sample game's real C# assembly, next to this DLL (when built)

    World() {
        // Assembly-CSharp's file: tools/csharp_sample, built next to this DLL, so the game's
        // C# source can be shown (MMOD-CSharp reads it from disk).
        char self[MAX_PATH] = {};
        HMODULE module = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(&take_damage), &module);
        GetModuleFileNameA(module, self, MAX_PATH);
        gameFile = self;
        gameFile = gameFile.substr(0, gameFile.find_last_of('\\') + 1) + "Assembly-CSharp.dll";
        game.file = gameFile.c_str();
        for (Class* c : {&object, &string, &player, &inventory, &manager, &difficulty, &settings, &obf, &int32_box, &vec2,
                         &uobject, &gameObject, &component, &transform, &vector3, &sceneStruct, &sceneManager, &array, &resources,
                         &unusedGameObject}) {
            c->vtable = {c, c->statics};
            c->type = {c->value_type ? 0x11 : 0x12, nullptr, c};
        }
        int32_box.type.code = 0x08;  // System.Int32's own type is I4, as in Mono
        unusedGameObject.type.name = "UnityEngine.GameObject";
        unused.classes = {&unusedGameObject};
        game.assemblyRefs = {"mscorlib"};
        game.typeRefs = {{1, &object}, {1, &gameObject}};
        player.type.name = "Game.PlayerStats";
        inventory.type.name = "Game.Inventory";
        manager.type.name = "Game.GameManager";
        difficulty.type.name = "Game.Difficulty";
        settings.type.name = "Game.GameManager/Settings";
        obf.type.name = OBF_NS "." OBF_CLASS;
        object.type.name = "System.Object";
        difficulty.enum_base = &int32;
        difficulty.flags = 0x101;  // public sealed
        settings.flags = 0x100002;  // nested public
        string.type.name = "System.String";
        corlib.classes = {&object, &string, &int32_box};
        {
            for (Class* c : {&uobject, &gameObject, &component, &transform, &vector3, &sceneStruct, &sceneManager, &array, &resources}) {
                corlib.classes.push_back(c);
            }
            uobject.type.name = "UnityEngine.Object";
            gameObject.type.name = "UnityEngine.GameObject";
            transform.type.name = "UnityEngine.Transform";
            vector3.type.name = "UnityEngine.Vector3";
            sceneStruct.type.name = "UnityEngine.SceneManagement.Scene";
            array.type.name = "UnityEngine.GameObject[]";
            auto m = [](Class& c, const char* n, const char* sig, U32 flags, std::vector<Type*> params, Type* returns, auto* fn) {
                const U32 count = static_cast<U32>(params.size());
                c.methods.push_back({n, sig, nullptr, flags, count, returns, &c, reinterpret_cast<void*>(fn), std::move(params), fn});
            };
            m(sceneManager, "get_sceneCount", "", 0x96, {}, &int32, &mSceneCount);
            m(sceneManager, "GetSceneAt", "int", 0x96, {&int32}, &sceneStruct.type, &mSceneAt);
            m(sceneStruct, "get_name", "", 0x86, {}, &text, &mSceneName);
            m(sceneStruct, "GetRootGameObjects", "", 0x86, {}, &array.type, &mSceneRoots);
            m(uobject, "FindObjectFromInstanceID", "int", 0x96, {&int32}, &uobject.type, &mFromId);
            m(uobject, "GetInstanceID", "", 0x86, {}, &int32, &mId);
            m(uobject, "get_name", "", 0x86, {}, &text, &mName);
            m(gameObject, "get_transform", "", 0x86, {}, &transform.type, &mTransform);
            m(gameObject, "get_gameObject", "", 0x86, {}, &gameObject.type, &mSelf);
            m(resources, "FindObjectsOfTypeAll", "System.Type", 0x96, {&uobject.type}, &array.type, &mFindAll);
            m(gameObject, "get_activeSelf", "", 0x86, {}, &boolean, &mActive);
            m(gameObject, "SetActive", "bool", 0x86, {&boolean}, &nothing, &mSetActive);
            m(component, "get_gameObject", "", 0x86, {}, &gameObject.type, &mOwner);
            m(transform, "get_childCount", "", 0x86, {}, &int32, &mChildCount);
            m(transform, "GetChild", "int", 0x86, {&int32}, &transform.type, &mChild);
            m(transform, "get_position", "", 0x86, {}, &vector3.type, &mPosition);
            m(transform, "set_position", "UnityEngine.Vector3", 0x86, {&vector3.type}, &nothing, &mSetPosition);
            auto add = [&](std::int32_t id, const wchar_t* n, bool active, MonoTransform* parent, float x, float y, float z) {
                auto* go = new MonoGameObject{&gameObject.vtable, nullptr, id, n, static_cast<std::uint8_t>(active ? 1 : 0), nullptr};
                auto* t = new MonoTransform{&transform.vtable, nullptr, go, new std::vector<MonoTransform*>, {x, y, z}, {1, 1, 1}};
                go->transform = t;
                if (parent) parent->children->push_back(t);
                else sceneRoots.push_back(t);
                sceneObjects.push_back(go);
                return t;
            };
            MonoTransform* hero = add(-2001, L"Player", true, nullptr, 1.5f, 0.0f, -2.0f);
            add(-2002, L"Hat", true, hero, 1.5f, 1.8f, -2.0f);
            add(-2003, L"Secret", false, nullptr, 5.0f, 0.0f, 5.0f);
        }
        game.classes = {&player, &inventory, &manager, &difficulty, &settings, &obf, &vec2};
        vec2.type.name = "Game.Vec2";
        vec2.flags = 0x109;  // public sealed sequential
        vec2.fields = {{"x", &single, kHeader, 0x06}, {"y", &single, kHeader + 4, 0x06}};
        vec2.methods = {{"Scale", "single", "factor", 0x86, 1, &nothing, &vec2, reinterpret_cast<void*>(&vec2_scale), {&single},
                         &callVec2Scale},
                        {"Sum", "", nullptr, 0x86, 0, &int32, &vec2, reinterpret_cast<void*>(&vec2_scale), {}, &callVec2Sum}};

        player.fields = {{"health", &single, O(PlayerObject, health), 0x01}, {"gold", &int32, O(PlayerObject, gold), 0x06},
                         {"speed", &float64, O(PlayerObject, speed), 0x01}, {"name", &text, O(PlayerObject, name), 0x06},
                         {"inventory", &inventory.type, O(PlayerObject, inventory), 0x06}, {"alive", &boolean, O(PlayerObject, alive), 0x06},
                         {"count", &int32, 0x00, 0x16}};
        player.methods = {{"TakeDamage", "single", "amount", 0x86, 1, &nothing, &player, reinterpret_cast<void*>(&take_damage),
                           {&single}, &callTakeDamage},
                          {"get_Health", "", nullptr, 0x886, 0, &single, &player, reinterpret_cast<void*>(&get_health)}};
        player.methods[0].token = 0x06000005;  // as in the sample assembly (tools/csharp_sample)
        inventory.fields = {{"coins", &int32, O(InventoryObject, coins), 0x06}, {"items", &int32, O(InventoryObject, items), 0x06}};
        manager.fields = {{"instance", &manager.type, 0x00, 0x16}, {"difficulty", &difficulty.type, O(ManagerStatics, difficulty), 0x16},
                          {"MaxPlayers", &int32, 0x00, 0x56}, {"player", &player.type, O(ManagerObject, player), 0x06},
                          {"level", &int32, O(ManagerObject, level), 0x06},
                          {"ghost", &obf.type, 0x10, 0x16},  // a real name for the obfuscated class: a clue
                          {"spawn", &vec2.type, 0x20, 0x16}};  // a struct, in the static data itself
        manager.methods = {{"Update", "", nullptr, 0x81, 0, &nothing, &manager, reinterpret_cast<void*>(&manager_update)}};
        // Static methods to call (flags 0x16: public static).
        manager.methods.push_back({"ThreadId", "", nullptr, 0x96, 0, &int32, &manager, nullptr, {}, &callThreadId});
        manager.methods.push_back({"AddGold", "int", "amount", 0x96, 1, &nothing, &manager, nullptr, {&int32}, &callAddGold});
        manager.methods.push_back({"Heal", "Game.PlayerStats,single", nullptr, 0x96, 2, &nothing, &manager, nullptr,
                                   {&player.type, &single}, &callHeal});
        manager.methods.push_back({"Heal", "single", "amount", 0x96, 1, &nothing, &manager, nullptr, {&single}, nullptr});
        manager.methods.push_back({"Greet", "string", "name", 0x96, 1, &text, &manager, nullptr, {&text}, &callGreet});
        manager.methods.push_back({"Fail", "", nullptr, 0x96, 0, &nothing, &manager, nullptr, {}, &callFail});
        manager.methods.push_back({"Player", "", nullptr, 0x96, 0, &player.type, &manager, nullptr, {}, &callPlayer});
        // A setter with its getter (undo reads the value first and sets it back).
        manager.methods.push_back({"GetLevel", "", nullptr, 0x96, 0, &int32, &manager, nullptr, {}, &callGetLevel});
        manager.methods.push_back({"SetLevel", "int", "level", 0x96, 1, &nothing, &manager, nullptr, {&int32}, &callSetLevel});
        difficulty.fields = {{"value__", &int32, kHeader, 0x606}};
        settings.fields = {{"volume", &single, kHeader, 0x06}};
        obf.fields = {{OBF_INSTANCE, &obf.type, 0x00, 0x16}, {OBF_VALUE, &single, O(ObfObject, value), 0x06},
                      {"<" OBF_PROP ">k__BackingField", &int32, O(ObfObject, prop), 0x01}, {"self", &obf.type, O(ObfObject, self), 0x06}};
        obf.methods = {{OBF_METHOD, "single", OBF_VALUE, 0x86, 1, &single, &obf, reinterpret_cast<void*>(&obf_value)}};

        auto* name = new StringObject{&string.vtable};
        wcscpy_s(name->chars, L"Gnome");
        name->length = 5;
        auto* bag = new InventoryObject{&inventory.vtable, nullptr, 42, 3};
        the_player = new PlayerObject{&player.vtable, nullptr, 100.0f, 250, 1.5, name, bag, 1};
        spare_player = new PlayerObject{&player.vtable, nullptr, 50.0f, 7, 1.0, name, bag, 1};
        the_manager = new ManagerObject{&manager.vtable, nullptr, the_player, 3};
        // Memory that holds PlayerStats' vtable pointer without being an object (a bool of 7, a
        // "reference" to nowhere), like stale copies in a real game: finding objects skips it.
        stray = new PlayerObject{&player.vtable, nullptr, 0.0f, 0, 0.0, reinterpret_cast<StringObject*>(0x123458), nullptr, 7};
        auto* statics = reinterpret_cast<ManagerStatics*>(manager.statics);
        statics->instance = the_manager;
        statics->difficulty = 2;
        *reinterpret_cast<std::int32_t*>(player.statics) = 2;
        the_obf = new ObfObject{&obf.vtable, nullptr, 77.0f, 5, nullptr};
        the_obf->self = the_obf;
        *reinterpret_cast<ObfObject**>(obf.statics) = the_obf;
        *reinterpret_cast<ObfObject**>(manager.statics + 0x10) = the_obf;
        reinterpret_cast<float*>(manager.statics + 0x20)[0] = 3.0f;  // spawn = (3, 4)
        reinterpret_cast<float*>(manager.statics + 0x20)[1] = 4.0f;
    }
};

World& world() {
    static World* w = new World;
    return *w;
}

char* copy(const char* s) {
    const std::size_t n = std::strlen(s) + 1;
    char* out = static_cast<char*>(std::malloc(n));
    std::memcpy(out, s, n);
    return out;
}

// ---- Calls (mono_runtime_invoke) ----------------------------------------------------------------

struct BoxObject {  // a boxed int32, what Mono returns for a method returning int
    void* vtable;
    void* sync;
    std::int32_t value;
};
StringObject* newString(const std::wstring& text) {
    auto* s = new StringObject{&world().string.vtable};
    wcsncpy_s(s->chars, text.c_str(), _TRUNCATE);
    s->length = static_cast<std::int32_t>(std::wcslen(s->chars));
    return s;
}
BoxObject* box(std::int32_t v) {
    return new BoxObject{&world().int32_box.vtable, nullptr, v};
}

// The fake Unity scene's methods.
MonoGameObject* goById(std::int32_t id) {
    for (auto* go : world().sceneObjects) {
        if (go->id == id) return go;
    }
    return nullptr;
}
void* mSceneCount(void*, void**, void**) { return box(1); }
void* mSceneAt(void*, void** params, void**) {
    return new BoxObject{&world().sceneStruct.vtable, nullptr, 9 + *static_cast<std::int32_t*>(params[0])};
}
void* mSceneName(void* self, void**, void**) { return newString(*static_cast<std::int32_t*>(self) == 9 ? L"MonoLevel" : L"?"); }
void* mSceneRoots(void*, void**, void**) {
    auto* a = new MonoArray{&world().array.vtable, nullptr, nullptr, 0, {}};
    for (auto* t : world().sceneRoots) a->items[a->length++] = t->owner;
    return a;
}
void* mFromId(void*, void** params, void**) { return goById(*static_cast<std::int32_t*>(params[0])); }
void* mId(void* self, void**, void**) { return box(static_cast<MonoGameObject*>(self)->id); }
void* mName(void* self, void**, void**) { return newString(static_cast<MonoGameObject*>(self)->name); }
void* mTransform(void* self, void**, void**) { return static_cast<MonoGameObject*>(self)->transform; }
void* mActive(void* self, void**, void**) { return box(static_cast<MonoGameObject*>(self)->active); }
void* mSetActive(void* self, void** params, void**) {
    static_cast<MonoGameObject*>(self)->active = *static_cast<std::uint8_t*>(params[0]);
    return nullptr;
}
void* mChildCount(void* self, void**, void**) {
    return box(static_cast<std::int32_t>(static_cast<MonoTransform*>(self)->children->size()));
}
void* mChild(void* self, void** params, void** exception) {
    auto* t = static_cast<MonoTransform*>(self);
    const auto i = *static_cast<std::int32_t*>(params[0]);
    if (i < 0 || i >= static_cast<std::int32_t>(t->children->size())) {
        *exception = newString(L"UnityException: Transform child out of bounds");
        return nullptr;
    }
    return (*t->children)[static_cast<std::size_t>(i)];
}
void* mOwner(void* self, void**, void**) { return static_cast<MonoTransform*>(self)->owner; }
void* mSelf(void* self, void**, void**) { return self; }
// Resources.FindObjectsOfTypeAll(Type): the scene's game objects (the only Unity objects here).
void* mFindAll(void*, void** params, void**) {
    auto* a = new MonoArray{&world().array.vtable, nullptr, nullptr, 0, {}};
    const auto* type = static_cast<const Type*>(params[0]);
    const Class* wanted = type ? type->klass : nullptr;
    if (wanted == &world().gameObject || wanted == &world().uobject) {
        for (auto* go : world().sceneObjects) {
            if (a->length < 16) a->items[a->length++] = go;
        }
    }
    return a;
}
void* mPosition(void* self, void**, void**) {
    const float* p = static_cast<MonoTransform*>(self)->position;
    return new MonoVector3{&world().vector3.vtable, nullptr, {p[0], p[1], p[2]}};
}
void* mSetPosition(void* self, void** params, void**) {
    std::memcpy(static_cast<MonoTransform*>(self)->position, params[0], 12);
    return nullptr;
}

void* callVec2Sum(void* self, void**, void**) {
    const auto* v = static_cast<const float*>(self);
    return box(static_cast<std::int32_t>(v[0] + v[1]));
}
void* callThreadId(void*, void**, void**) {
    return box(static_cast<std::int32_t>(GetCurrentThreadId()));
}
void* callAddGold(void*, void** params, void**) {
    world().the_player->gold += *static_cast<std::int32_t*>(params[0]);
    return nullptr;
}
void* callHeal(void*, void** params, void** exception) {
    auto* player = static_cast<PlayerObject*>(params[0]);
    if (!player) {
        *exception = newString(L"System.NullReferenceException: no player");
        return nullptr;
    }
    player->health += *static_cast<float*>(params[1]);
    return nullptr;
}
void* callGreet(void*, void** params, void**) {
    auto* name = static_cast<StringObject*>(params[0]);
    return newString(std::wstring(L"Hello ") + (name ? name->chars : L"nobody"));
}
void* callGetLevel(void*, void**, void**) {
    return box(world().the_manager->level);
}
void* callSetLevel(void*, void** params, void**) {
    world().the_manager->level = *static_cast<std::int32_t*>(params[0]);
    return nullptr;
}
void* callPlayer(void*, void**, void**) {
    return world().the_player;
}
void* callFail(void*, void**, void** exception) {
    *exception = newString(L"System.InvalidOperationException: nope\n  at Game.GameManager.Fail ()");
    return nullptr;
}

void* callTakeDamage(void* self, void** params, void**) {
    take_damage(static_cast<PlayerObject*>(self), *static_cast<float*>(params[0]));
    return nullptr;
}

std::string utf8(const wchar_t* text, int length) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, text, length, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, length, out.data(), n, nullptr, nullptr);
    return out;
}

int g_domain = 0;
LONG g_attached = 0;
int g_jit_info = 0;
Method* g_found = nullptr;

}  // namespace

// ---- For the test target -------------------------------------------------------------------------

EXPORT void* fake_mono_player() { return world().the_player; }
EXPORT void* fake_mono_manager() { return world().the_manager; }
// One "frame" of the game: GameManager.Update runs (through its compiled code).
EXPORT void fake_mono_frame() {
    auto* update = reinterpret_cast<void (*)(ManagerObject*)>(world().manager.methods[0].code);
    update(world().the_manager);
}
// How many threads are attached to the runtime right now (MMOD's helper detaches its own).
EXPORT LONG fake_mono_attached_threads() { return g_attached; }

// ---- The Mono embedding API --------------------------------------------------------------------

EXPORT void* mono_get_root_domain() { return &g_domain; }
EXPORT void* mono_thread_attach(void*) {
    InterlockedIncrement(&g_attached);
    return new int(1);
}
EXPORT void mono_thread_detach(void* thread) {
    InterlockedDecrement(&g_attached);
    delete static_cast<int*>(thread);
}
EXPORT void mono_assembly_foreach(void (*func)(void*, void*), void* user) {
    for (auto& a : world().assemblies) func(&a, user);
}
EXPORT void* mono_assembly_get_image(void* assembly) { return static_cast<Assembly*>(assembly)->image; }
// An edit MMOD compiled (MMODEdit....dll): "loaded" as an image with the class Game.<its name>,
// whose __Edited_06000005 (the edit of PlayerStats.TakeDamage) runs edited_take_damage. The file
// isn't read; it only has to be there.
EXPORT void* mono_domain_assembly_open(void*, const char* path) {
    const std::string file = path ? path : "";
    std::string stem = file.substr(file.find_last_of("\\/") + 1);
    stem = stem.substr(0, stem.rfind('.'));
    if (stem.rfind("MMODEdit", 0) != 0 || GetFileAttributesA(file.c_str()) == INVALID_FILE_ATTRIBUTES) return nullptr;
    World& w = world();
    for (Assembly& a : w.assemblies) {
        if (stem == a.image->name) return &a;
    }
    const std::string& name = w.loadedNames.emplace_back(stem);
    Image& image = w.loaded.emplace_back();
    image.name = name.c_str();
    image.file = w.loadedNames.emplace_back(file).c_str();
    Class& c = w.loadedClasses.emplace_back(Class{"Game", name.c_str(), &image, 0x02000002, &w.object, nullptr, kHeader, false,
                                                 nullptr, {}, {}});
    c.methods = {{"__Edited_06000005", "Game.PlayerStats,single", nullptr, 0x96, 2, &w.nothing, &c,
                  reinterpret_cast<void*>(&edited_take_damage)}};
    c.vtable = {&c, c.statics};
    c.type = {0x12, nullptr, &c};
    image.classes = {&c};
    w.assemblies.push_back({&image});
    return &w.assemblies.back();
}
EXPORT void* mono_get_method(void* image, U32 token, void*) {
    for (Class* c : static_cast<Image*>(image)->classes) {
        for (Method& m : c->methods) {
            if (m.token == token) return &m;
        }
    }
    return nullptr;
}
EXPORT const char* mono_image_get_name(void* image) { return static_cast<Image*>(image)->name; }
EXPORT const char* mono_image_get_filename(void* image) { return static_cast<Image*>(image)->file; }
EXPORT const void* mono_image_get_table_info(void* image, int id) {
    auto* i = static_cast<Image*>(image);
    if (id == 0x02) return &i->typedefs;
    if (id == 0x06) return &i->methoddefs;
    if (id == 0x29) return &i->nested;
    if (id == 0x01) return &i->typerefs;
    if (id == 0x23) return &i->asmrefs;
    return nullptr;
}
EXPORT int mono_table_info_get_rows(const void* table) {
    const auto* t = static_cast<const Table*>(table);
    if (t->id == 0x02) return static_cast<int>(t->image->classes.size()) + 1;
    if (t->id == 0x06) return 64;  // enough rows for the sample assembly's method tokens
    if (t->id == 0x01) return static_cast<int>(t->image->typeRefs.size());
    if (t->id == 0x23) return static_cast<int>(t->image->assemblyRefs.size());
    int nested = 0;
    for (Class* c : t->image->classes) nested += c->outer ? 1 : 0;
    return nested;
}
EXPORT void mono_metadata_decode_row(const void* table, int index, U32* cols, int count) {
    const auto* t = static_cast<const Table*>(table);
    Image* image = t->image;
    std::memset(cols, 0, sizeof(U32) * static_cast<std::size_t>(count));
    if (t->id == 0x23) {
        if (count > 6) cols[6] = image->string(image->assemblyRefs[static_cast<std::size_t>(index)]);
        return;
    }
    if (t->id == 0x01) {
        const auto& [scope, c] = image->typeRefs[static_cast<std::size_t>(index)];
        cols[0] = scope << 2 | 2;  // an AssemblyRef
        if (count > 1) cols[1] = image->string(c->name);
        if (count > 2) cols[2] = image->string(c->ns);
        return;
    }
    if (t->id == 0x02) {
        if (index == 0) {
            if (count > 1) cols[1] = image->string("<Module>");
            return;
        }
        Class* c = image->classes[static_cast<std::size_t>(index) - 1];
        cols[0] = c->flags;
        if (count > 1) cols[1] = image->string(c->name);
        if (count > 2) cols[2] = image->string(c->ns);
        return;
    }
    int n = 0;
    for (Class* c : image->classes) {
        if (!c->outer) continue;
        if (n++ == index && count >= 2) {
            cols[0] = c->token & 0xFFFFFF;
            cols[1] = c->outer->token & 0xFFFFFF;
        }
    }
}
EXPORT const char* mono_metadata_string_heap(void* image, U32 index) {
    auto* i = static_cast<Image*>(image);
    return index >= 1 && index <= i->strings.size() ? i->strings[index - 1].c_str() : "";
}
EXPORT void* mono_class_get(void* image, U32 token) {
    auto* i = static_cast<Image*>(image);
    if ((token >> 24) == 0x01) {  // a TypeRef: what it resolves to
        const U32 row = token & 0xFFFFFF;
        return row >= 1 && row <= i->typeRefs.size() ? i->typeRefs[row - 1].second : nullptr;
    }
    for (Class* c : i->classes) {
        if (c->token == token) return c;
    }
    return nullptr;
}
EXPORT void* mono_class_from_name(void* image, const char* ns, const char* name) {
    for (Class* c : static_cast<Image*>(image)->classes) {
        std::string full = c->outer ? std::string(c->outer->name) + "/" + c->name : c->name;
        const char* space = c->outer ? c->outer->ns : c->ns;
        if (full == name && std::strcmp(space, ns) == 0) return c;
    }
    return nullptr;
}
EXPORT const char* mono_class_get_name(void* klass) { return static_cast<Class*>(klass)->name; }
EXPORT const char* mono_class_get_namespace(void* klass) { return static_cast<Class*>(klass)->ns; }
EXPORT void* mono_class_get_parent(void* klass) { return static_cast<Class*>(klass)->parent; }
EXPORT void* mono_class_get_image(void* klass) { return static_cast<Class*>(klass)->image; }
EXPORT void* mono_class_get_nesting_type(void* klass) { return static_cast<Class*>(klass)->outer; }
EXPORT U32 mono_class_get_type_token(void* klass) { return static_cast<Class*>(klass)->token; }
EXPORT std::int32_t mono_class_instance_size(void* klass) { return static_cast<Class*>(klass)->size; }
EXPORT int mono_class_is_valuetype(void* klass) { return static_cast<Class*>(klass)->value_type ? 1 : 0; }
EXPORT int mono_class_is_enum(void* klass) { return static_cast<Class*>(klass)->enum_base ? 1 : 0; }
EXPORT void* mono_class_enum_basetype(void* klass) { return static_cast<Class*>(klass)->enum_base; }
EXPORT void* mono_class_get_fields(void* klass, void** iter) {
    auto& fields = static_cast<Class*>(klass)->fields;
    auto index = reinterpret_cast<std::uintptr_t>(*iter);
    if (index >= fields.size()) return nullptr;
    *iter = reinterpret_cast<void*>(index + 1);
    return &fields[index];
}
EXPORT void* mono_class_get_methods(void* klass, void** iter) {
    auto& methods = static_cast<Class*>(klass)->methods;
    auto index = reinterpret_cast<std::uintptr_t>(*iter);
    if (index >= methods.size()) return nullptr;
    *iter = reinterpret_cast<void*>(index + 1);
    return &methods[index];
}
EXPORT void* mono_class_vtable(void*, void* klass) { return &static_cast<Class*>(klass)->vtable; }
EXPORT void* mono_vtable_get_static_field_data(void* vtable) { return static_cast<VTable*>(vtable)->statics; }
EXPORT const char* mono_field_get_name(void* field) { return static_cast<Field*>(field)->name; }
EXPORT void* mono_field_get_type(void* field) { return static_cast<Field*>(field)->type; }
EXPORT U32 mono_field_get_offset(void* field) { return static_cast<Field*>(field)->offset; }
EXPORT U32 mono_field_get_flags(void* field) { return static_cast<Field*>(field)->flags; }
EXPORT char* mono_type_get_name(void* type) { return copy(static_cast<Type*>(type)->name); }
EXPORT int mono_type_get_type(void* type) { return static_cast<Type*>(type)->code; }
EXPORT void* mono_class_from_mono_type(void* type) { return static_cast<Type*>(type)->klass; }
EXPORT const char* mono_method_get_name(void* method) { return static_cast<Method*>(method)->name; }
EXPORT void* mono_method_signature(void* method) { return method; }
EXPORT char* mono_signature_get_desc(void* signature, int) { return copy(static_cast<Method*>(signature)->signature); }
EXPORT U32 mono_signature_get_param_count(void* signature) { return static_cast<Method*>(signature)->params; }
EXPORT void* mono_signature_get_return_type(void* signature) { return static_cast<Method*>(signature)->returns; }
EXPORT U32 mono_method_get_flags(void* method, U32* implementation) {
    if (implementation) *implementation = 0;
    return static_cast<Method*>(method)->flags;
}
EXPORT void* mono_method_get_class(void* method) { return static_cast<Method*>(method)->klass; }
EXPORT void mono_method_get_param_names(void* method, const char** names) {
    if (static_cast<Method*>(method)->params > 0) names[0] = static_cast<Method*>(method)->param_name;
}
EXPORT void* mono_compile_method(void* method) { return static_cast<Method*>(method)->code; }
EXPORT void* mono_jit_info_table_find(void*, void* address) {
    const auto at = reinterpret_cast<std::uintptr_t>(address);
    for (Class* c : world().game.classes) {
        for (Method& m : c->methods) {
            const auto start = reinterpret_cast<std::uintptr_t>(m.code);
            if (at >= start && at < start + kCodeSize) {
                g_found = &m;
                return &g_jit_info;
            }
        }
    }
    return nullptr;
}
EXPORT void* mono_jit_info_get_method(void*) { return g_found; }
EXPORT void* mono_jit_info_get_code_start(void*) { return g_found ? g_found->code : nullptr; }
EXPORT int mono_jit_info_get_code_size(void*) { return kCodeSize; }
EXPORT void* mono_object_get_class(void* object) { return (*static_cast<VTable**>(object))->klass; }
EXPORT void mono_free(void* p) { std::free(p); }

EXPORT void* mono_runtime_invoke(void* method, void* self, void** params, void** exception) {
    auto* m = static_cast<Method*>(method);
    if (exception) *exception = nullptr;
    void* ignored = nullptr;
    if (!m->invoke) {
        (exception ? *exception : ignored) = newString(L"System.NotImplementedException: not in the fake game");
        return nullptr;
    }
    return m->invoke(self, params, exception ? exception : &ignored);
}
EXPORT void* mono_object_get_virtual_method(void*, void* method) { return method; }
EXPORT void* mono_signature_get_params(void* signature, void** iter) {
    auto* m = static_cast<Method*>(signature);
    auto& at = *reinterpret_cast<std::uintptr_t*>(iter);
    return at < m->param_types.size() ? m->param_types[at++] : nullptr;
}
EXPORT void* mono_string_new(void*, const char* text) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    std::wstring wide(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text, -1, wide.data(), n);
    wide.resize(wide.size() ? wide.size() - 1 : 0);
    return newString(wide);
}
EXPORT void* mono_object_to_string(void* object, void** exception) {
    if (exception) *exception = nullptr;
    void* vtable = *static_cast<void**>(object);
    if (vtable == &world().string.vtable) return object;
    if (vtable == &world().int32_box.vtable) return newString(std::to_wstring(static_cast<BoxObject*>(object)->value));
    return newString(L"Game object");
}
EXPORT char* mono_string_to_utf8(void* string) {
    auto* s = static_cast<StringObject*>(string);
    return copy(utf8(s->chars, s->length).c_str());
}
EXPORT int mono_class_is_subclass_of(void* klass, void* parent, int) {
    for (auto* c = static_cast<Class*>(klass); c; c = c->parent) {
        if (c == parent) return 1;
    }
    return 0;
}
EXPORT void* mono_class_get_type(void* klass) { return &static_cast<Class*>(klass)->type; }
EXPORT void* mono_type_get_object(void*, void* type) { return type; }
EXPORT std::uintptr_t mono_array_length(void* array) { return static_cast<MonoArray*>(array)->length; }
EXPORT char* mono_array_addr_with_size(void* array, int size, std::uintptr_t index) {
    return reinterpret_cast<char*>(static_cast<MonoArray*>(array)->items) + static_cast<std::uintptr_t>(size) * index;
}
EXPORT void* mono_object_unbox(void* object) { return static_cast<char*>(object) + kHeader; }

BOOL APIENTRY DllMain(HMODULE, DWORD, LPVOID) {
    return TRUE;
}
