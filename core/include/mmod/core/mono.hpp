#pragma once

// Unity games: the game's C# classes, fields and methods, read by asking the game's own C#
// runtime through MMOD's in-game helper (helper/mono.cpp for Mono, helper/il2cpp.cpp for IL2CPP),
// so nothing depends on how a particular runtime version lays out its internals. Only the
// objects themselves are read directly: an object is {vtable (Mono) or class (IL2CPP), monitor,
// fields...}, and a field's offset is from the start of the object. Both runtimes lay out
// strings, arrays and Lists the same way, so everything below works for both; paths start with
// mono: or il2cpp: (either works in either kind of game).

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "mmod/core/helper.hpp"
#include "mmod/core/pointer.hpp"
#include "mmod/core/process.hpp"
#include "mmod/core/value.hpp"

namespace mmod::mono {

// Whether the game runs C# on Mono (a Mono runtime DLL is loaded), or is a Unity IL2CPP game
// (GameAssembly.dll), or either.
bool present(const ModuleMap& modules);
bool is_il2cpp(const ModuleMap& modules);
bool supported(const ModuleMap& modules);

// Mono's type codes (MONO_TYPE_*) for the ones MMOD treats specially.
namespace type_code {
inline constexpr int Boolean = 0x02, Char = 0x03, I1 = 0x04, U1 = 0x05, I2 = 0x06, U2 = 0x07, I4 = 0x08, U4 = 0x09,
                     I8 = 0x0A, U8 = 0x0B, R4 = 0x0C, R8 = 0x0D, String = 0x0E, Ptr = 0x0F, ValueType = 0x11,
                     Class = 0x12, Array = 0x14, GenericInstance = 0x15, IntPtr = 0x18, UIntPtr = 0x19, Object = 0x1C,
                     SzArray = 0x1D;
}

inline constexpr std::uint32_t kObjectHeader = 0x10;  // vtable + sync, before an object's fields (64-bit games)
// The same in `process`: 8 bytes in 32-bit games.
inline std::uint32_t object_header(const Process& process) {
    return static_cast<std::uint32_t>(2 * process.pointer_size());
}
inline constexpr std::uint32_t kThreadStatic = 0xFFFFFFFF;

// ---- Readable names ---------------------------------------------------------------------------
//
// Obfuscators replace a game's names with gibberish (random letters from other scripts, made-up
// symbols). The originals aren't in the game, so MMOD shows a stand-in instead, made from the
// kind of name and a fixed hash of the obfuscated ("raw") one: Class_PJCZG692, Ns_..., Method_...,
// float_... for a field of type float, argN for a parameter. Stand-ins are the same in every
// session and on every computer, contain only [A-Za-z0-9_], and are what the rest of MMOD sees
// (the Unity tab, paths, agents, Lua, the decompiler); the raw names are kept next to them, and
// every lookup accepts both.

// Which names count as obfuscated, besides those with control or space characters (never in a
// real name).
struct NameRules {
    // Letters outside ASCII (most obfuscators use other alphabets). Off for games whose real
    // names are in another language.
    bool other_alphabets = true;
    // ASCII names shaped like generated ones (see looks_generated). Only for games whose own
    // code is mostly named like that (see ascii_obfuscated), since real names can be too.
    bool ascii_gibberish = false;
};
// An ASCII name shaped like an obfuscator's: 8 or more capitals and nothing else (EOFGNPLMDJK)
// or one or two letters (a, Bc).
bool looks_generated(std::string_view raw);
// Whether a game's own classes (their names) are mostly named like that: a quarter or more of
// them, and at least 20.
bool ascii_obfuscated(const std::vector<std::string>& class_names);
// A name with a character no ordinary C# name has (or, by `rules`, from another alphabet or
// shaped like generated ASCII). Compiler-made names (<Name>k__BackingField) are judged by what's
// inside.
bool is_obfuscated(std::string_view raw, const NameRules& rules = {});
enum class NameKind { Namespace, Class, Field, Method };
// The stand-in for an obfuscated name (`raw` itself if it isn't). For fields, `type` is the
// field's readable type name ("System.Single"), which gives the stand-in its first part.
std::string stand_in(std::string_view raw, NameKind kind, std::string_view type = {}, const NameRules& rules = {});
// "Ns.Outer+Inner", "List<Ns.Cls>[]" and the like with each obfuscated part replaced by its
// stand-in (a namespace if a '.' follows it, a class otherwise).
std::string readable_type(std::string_view raw, const NameRules& rules = {});
// The 8-character code in a stand-in: FNV-1a (64-bit) of the raw UTF-8 bytes, its low 40 bits
// in Crockford base 32.
std::string name_code(std::string_view raw);

struct Assembly {
    Address image = 0;
    std::string name;  // "Assembly-CSharp"
    std::string file;
};

// A class as listed in an assembly's metadata (nothing loaded yet).
struct TypeEntry {
    std::uint32_t token = 0;
    std::string ns;
    std::string name;
    std::uint32_t enclosing = 0;  // the outer class's token for nested classes, else 0
    std::uint32_t flags = 0;
    std::string full_name;        // "Game.GameManager+Settings"
    // As the game has them (ns, name and full_name are readable; see "Readable names").
    std::string raw_ns, raw_name, raw_full_name;
    std::string key;  // full_name with stand-ins only, never renamed (see Client::set_renames)
};

struct Field {
    std::string name;
    std::string raw_name;   // as the game has it (name and type_name are readable)
    std::string key;        // the stand-in (or the real name), never renamed
    std::string type_name;  // "System.Single", "Game.PlayerStats", "System.Collections.Generic.List<int>"
    int type_code = 0;      // see type_code (enums: their number type)
    std::uint32_t offset = 0;
    std::uint32_t flags = 0;
    Address type_class = 0;  // the field's class, if it has one (objects, structs, enums)

    bool is_static() const noexcept { return (flags & 0x10) != 0; }
    bool is_const() const noexcept { return (flags & 0x40) != 0; }  // a literal: no storage
    bool is_thread_static() const noexcept { return is_static() && offset == kThreadStatic; }
    // The field holds a reference (it's read as a pointer and followed).
    bool is_reference() const noexcept;
};

struct Method {
    Address handle = 0;
    std::string name;
    std::string raw_name;   // as the game has it (the rest is readable)
    std::string key;        // the stand-in (or the real name), never renamed
    std::string signature;  // the parameters, e.g. "single,int"
    std::string return_type;
    std::vector<std::string> param_names;  // as the game's code names them (may be empty)
    std::uint32_t flags = 0;
    std::uint32_t params = 0;
    bool is_static() const noexcept { return (flags & 0x10) != 0; }
    bool is_abstract() const noexcept { return (flags & 0x400) != 0; }
};

struct ClassInfo {
    Address handle = 0;  // the MonoClass
    Address image = 0;
    std::uint32_t token = 0;
    std::string ns;
    std::string name;
    std::string assembly;
    std::string full_name;  // "Game.GameManager+Settings"
    std::string raw_ns, raw_name, raw_full_name;  // as the game has them
    std::string key;  // full_name with stand-ins only, never renamed (see Client::set_renames)
    bool obfuscated() const { return raw_full_name != key; }
    Address outer = 0;
    Address parent = 0;
    std::uint32_t instance_size = 0;
    bool value_type = false;
    Address vtable = 0;       // every object of the class starts with this (0: none yet)
    Address static_data = 0;  // where its static fields are (0: none)
    std::vector<Field> fields;    // its own (not inherited)
    std::vector<Method> methods;  // its own
};

// The C# method some code belongs to.
struct MethodAt {
    Address method = 0;
    Address klass = 0;
    std::string name;  // "Game.PlayerStats.TakeDamage"
    std::string raw_name;  // as the game has it
    Address code = 0;  // where the method's compiled code starts
    std::uint32_t size = 0;
    // IL2CPP: how many other C# methods are known to have this same code. The linker merges
    // methods whose machine code is identical (empty constructors, getters of the same field
    // offset in unrelated classes), so code can belong to many methods and `name` is just one of
    // them. A lower bound (methods outside the game's own assemblies are only counted once MMOD
    // has looked at their class); nullopt while MMOD is still indexing the game's methods. Mono: 0.
    std::optional<std::uint32_t> others = 0;
    // IL2CPP: some classes' methods couldn't be gone through, so `others` (nullopt) can't be known.
    bool others_unknown = false;
    bool shared() const { return others.value_or(0) > 0; }
    // `name`, or for shared code "System.Object..ctor (code shared with 12+ other methods)".
    std::string label() const;
};

// One GameObject in a Unity game's loaded scenes (the Unity tab's scene view).
struct SceneNode {
    std::int32_t id = 0;     // its instance ID: how MMOD finds it again
    std::string name;
    bool active = false;     // activeSelf
    std::int32_t children = 0;
    std::string position;    // "x,y,z" (world position)
    std::string scale;       // "x,y,z" (local scale), "" if the game can't say
    std::string scene;       // the scene it's in (top-level objects only)
};

class Client {
public:
    // Loads MMOD's helper into the game (refused if anti-cheat runs there) and checks the game's
    // Mono runtime answers.
    static std::unique_ptr<Client> attach(const Process& process, const ModuleMap& modules,
                                          const std::filesystem::path& helper_dll, std::string* error);
    explicit Client(std::unique_ptr<HelperConnection> helper) : helper_(std::move(helper)) {}

    const std::string& runtime() const { return runtime_; }  // e.g. "mono-2.0-bdwgc.dll", "GameAssembly.dll"
    // The game's pointer size: 8, or 4 in 32-bit games.
    std::size_t pointer_size() const { return pointerSize_; }
    bool il2cpp() const { return il2cpp_; }
    // How paths are written for this game: "mono:" or "il2cpp:".
    std::string prefix() const { return il2cpp_ ? "il2cpp:" : "mono:"; }
    std::uint32_t pid() const { return helper_->pid(); }

    std::optional<std::vector<Assembly>> assemblies(std::string* error = nullptr);
    std::optional<Assembly> assembly(std::string_view name, std::string* error = nullptr);
    std::optional<std::vector<TypeEntry>> types(Address image, std::string* error = nullptr);
    std::optional<ClassInfo> class_at(Address image, std::uint32_t token, std::string* error = nullptr);
    std::optional<ClassInfo> describe(Address klass, std::string* error = nullptr);
    // "Namespace.Name", "Name" (if only one class has it) or "Namespace.Outer+Inner"; optionally
    // only in one assembly ("Assembly-CSharp").
    std::optional<ClassInfo> find(std::string_view full_name, std::string* error = nullptr,
                                  std::string_view assembly = {});
    // Classes whose name contains `text` (case-insensitive), across the given assemblies (all if empty).
    std::vector<std::pair<Assembly, TypeEntry>> search(std::string_view text, std::size_t max = 200,
                                                       std::string_view assembly = {});
    // The class of the object at `object` (its real class, which may be a subclass of the field's).
    std::optional<ClassInfo> object_class(Address object, std::string* error = nullptr);

    // Whether a field holds a reference (read as a pointer and followed). Unlike
    // Field::is_reference(), this knows filled-in generic structs (Nullable<int>) aren't.
    bool holds_reference(const Field& field);

    // Fields including inherited ones (the class's parents' first), and one by name.
    std::vector<Field> all_fields(const ClassInfo& klass);
    std::optional<Field> field(const ClassInfo& klass, std::string_view name, ClassInfo* owner = nullptr);
    std::optional<Method> method(const ClassInfo& klass, std::string_view name, ClassInfo* owner = nullptr);

    // The address of a method's compiled code (Mono compiles it first if it hasn't run yet).
    std::optional<Address> compile(Address method, std::string* error = nullptr);
    // Mono, for editing C#: a method of an assembly image by its metadata token (06xxxxxx), and an
    // assembly file loaded into the game (its image; Mono keeps it until the game closes).
    // `names`, if given, gets "<class name>\t<method name>" as the game has them.
    std::optional<Address> method_by_token(Address image, std::uint32_t token, std::string* error = nullptr,
                                           std::string* names = nullptr);
    std::optional<Address> load_assembly(const std::string& path, std::string* error = nullptr);

    // Runs a static C# method in the game, on its main thread (Mono and IL2CPP). `method` is
    // "Namespace.Class:Method", or with its parameters as MMOD shows them to pick one of several
    // ("Game.Shop:Buy(Item,int)"); nested classes as "Outer+Inner". One text per argument:
    // numbers, "true"/"false", enums as numbers, text for strings ("null" for none), "1,2,3" for
    // structs of numbers (a Vector3), and for objects "null", "object:<hex address>", or (Unity
    // objects) the name of one. Returns what the method returned, as text ("" for void), or
    // nullopt with *error (including the game's exception if it threw). When it returned an object
    // (not a number or struct), *object is where it is, "object:<hex>", to call on or pass next.
    // When it returned a number, enum or struct of numbers, *value is it written as an argument
    // takes it ("2.5", "true", "1,0,0,1"), to give it back later.
    std::optional<std::string> call(std::string_view method, const std::vector<std::string>& arguments,
                                    std::string* error = nullptr, std::string* object = nullptr,
                                    std::string* value = nullptr);
    // The same for a method of an object (not static; virtual methods run the object's own
    // override). `on` is "object:<hex address>", a mono: path to a field that holds the object
    // (read now, so it's the object that's there at the time: "mono:Game.GameManager.instance.player"),
    // or a Unity object's name.
    std::optional<std::string> call_on(const Process& process, std::string_view on, std::string_view method,
                                       const std::vector<std::string>& arguments, std::string* error = nullptr,
                                       std::string* object = nullptr, std::string* value = nullptr);
    // "Namespace.Class:Method" or "Namespace.Class.Method" -> its compiled code.
    std::optional<Address> method_address(std::string_view text, std::string* error = nullptr);
    // The same method as a MethodAt (its handle, class, name and code), without asking which method
    // the code belongs to: for code shared by several methods, this is the one named. `others` is
    // left unknown (method_at() knows it).
    std::optional<MethodAt> method_named(std::string_view text, std::string* error = nullptr);
    std::optional<MethodAt> method_at(Address code, std::string* error = nullptr);

    // ---- The scene view (Unity games) ----
    // The loaded scenes' top-level objects (in scene order; *more: how many were left out).
    std::optional<std::vector<SceneNode>> scene_roots(std::string* error = nullptr, int* more = nullptr);
    std::optional<std::vector<SceneNode>> scene_children(std::int32_t id, std::string* error = nullptr);
    std::optional<SceneNode> scene_object(std::int32_t id, std::string* error = nullptr);
    // Spawning: the loaded objects in no scene (prefabs) whose name has `text`; a copy of an
    // object (a prefab or one in the scene) put where the camera looks, up to `metres` away, on
    // the floor (the free camera's view while it's on); and taking an object out again.
    std::optional<std::vector<SceneNode>> scene_prefabs(std::string_view text, int most, std::string* error = nullptr);
    std::optional<SceneNode> scene_spawn(std::int32_t id, double metres, std::string* error = nullptr);
    bool scene_destroy(std::int32_t id, std::string* error = nullptr);
    // A prefab from the game's Resources folders (a path from unity::resource_prefabs), loaded.
    std::optional<SceneNode> scene_load(std::string_view path, std::string* error = nullptr);
    // The active objects of every scene down to `levels` below the top, nearest the top first, in
    // one call on one of the game's frames (the map). Stops at `most` objects or after `ms` of the
    // game's time (*cut says so).
    std::optional<std::vector<SceneNode>> scene_walk(int levels, int most, int ms, std::string* error = nullptr,
                                                     bool* cut = nullptr);
    // The objects with a tag (e.g. "Player"), and the main camera's object.
    std::optional<std::vector<SceneNode>> scene_tagged(std::string_view tag, std::string* error = nullptr);
    std::optional<SceneNode> scene_main_camera(std::string* error = nullptr);
    // The object at the top of this one (itself if it's at the top).
    std::optional<SceneNode> scene_root(std::int32_t id, std::string* error = nullptr);
    // Which object is the player, as well as MMOD can tell: the one active object tagged "Player"
    // (Unity's own tag for it), else the top of what the main camera is part of, else (a camera
    // of its own following the player) the top-level object right under the camera.
    std::optional<SceneNode> scene_player(std::string* error = nullptr);
    // Where a ray from `from` along `direction` (Unity's x, y, z) first meets something solid (the
    // game's physics), within `most` units. Empty with *missed set if it meets nothing.
    std::optional<std::array<double, 3>> scene_ray(const std::array<double, 3>& from, const std::array<double, 3>& direction,
                                                   double most, std::string* error = nullptr, bool* missed = nullptr);
    // The map's camera: a new object at `at` ("x,y,z") looking straight down (north up), with a
    // vertical field of view of `fov` degrees, drawing into a w x h picture of its own (not the
    // screen). Moved with scene_set(object, "position", ...); map_camera_stop takes both out.
    struct MapCamera {
        std::int32_t object = 0;
        std::int32_t picture = 0;
        std::int32_t camera = 0;  // its Camera component
    };
    std::optional<MapCamera> map_camera_start(int width, int height, std::string_view at, double fov, double far_clip,
                                              std::string* error = nullptr);
    bool map_camera_stop(const MapCamera& camera, std::string* error = nullptr);
    // One picture now (Camera.Render; `raw`: the plain map, without fog or shadows and lit evenly),
    // or the camera drawing every frame (on) or not (off).
    bool map_camera_draw(const MapCamera& camera, bool raw = false, std::string* error = nullptr);
    bool map_camera_enable(const MapCamera& camera, bool on, std::string* error = nullptr);
    // The free camera: a camera object of MMOD's where the main camera is, set up as it and drawn
    // over it, which MMOD moves and turns (the game's own camera and player stay where they are);
    // `pause`: the game's time stopped meanwhile (Time.timeScale 0), put back by free_camera_stop.
    // Rotations are Unity's quaternions (x, y, z, w).
    struct FreeCamera {
        std::int32_t object = 0;
        std::array<double, 3> at{};
        std::array<double, 4> rotation{0, 0, 0, 1};
        std::string time_scale = "-";  // what it was before the pause ("-": not paused)
        std::int32_t camera = 0;       // the Camera component (0: an older helper)
        double fov = -1;               // its field of view when it started (-1: not known)
        // Set by free_camera_match_pipeline and free_camera_depth_of_field ("object:<hex>"; "" if not).
        std::string pipeline;          // its URP camera settings (UniversalAdditionalCameraData)
        std::int32_t volume_mask = 0;  // the layers its effects (volumes) come from
        std::string dof_volume, dof_profile, dof;  // MMOD's own depth-of-field volume, its profile and effect
    };
    std::optional<FreeCamera> free_camera_start(bool pause, std::string* error = nullptr);
    bool free_camera_move(const FreeCamera& camera, const std::array<double, 3>& at, const std::array<double, 4>& rotation,
                          std::string* error = nullptr);
    bool free_camera_stop(const FreeCamera& camera, std::string* error = nullptr);
    bool free_camera_fov(const FreeCamera& camera, double degrees, std::string* error = nullptr);
    // Games drawn with URP (Unity's Universal Render Pipeline): gives the free camera the game
    // camera's URP settings (post-processing on, the layers its effects come from, anti-aliasing),
    // so it looks like the game's view. False with *error for other pipelines (nothing changes).
    bool free_camera_match_pipeline(const Process& process, FreeCamera& camera, std::string* error = nullptr);
    // URP only: depth of field on the free camera, through a volume of MMOD's own on it (focus in
    // metres, 0: off; aperture as an f-number). free_camera_stop takes it out.
    bool free_camera_depth_of_field(Process& process, FreeCamera& camera, double focus, double fstop,
                                    std::string* error = nullptr);
    // The scene's sun (RenderSettings.sun): its rotation, and turning it.
    std::optional<std::array<double, 4>> sun_rotation(std::string* error = nullptr);
    bool set_sun_rotation(const std::array<double, 4>& rotation, std::string* error = nullptr);
    // An object's components (Transform, the game's own scripts): where each is and its class.
    std::optional<std::vector<std::pair<Address, std::string>>> scene_components(std::int32_t id, std::string* error = nullptr);
    // Changes "active" ("0"/"1"), "position" or "scale" ("x,y,z") of an object, on the game's main
    // thread; returns the value it had, for undo.
    std::optional<std::string> scene_set(std::int32_t id, std::string_view field, std::string_view value,
                                         std::string* error = nullptr);

    HelperConnection& helper() { return *helper_; }

    // Text from elsewhere (C# source, a raw name) with every obfuscated name MMOD has seen in the
    // game replaced by its readable one.
    std::string readable_text(std::string_view text) const;
    // The same for a class's code: its own and its parents' field and method names come first
    // (obfuscators reuse member names from class to class).
    std::string readable_text(std::string_view text, const ClassInfo& klass);
    // A readable class name ("Ns_X.Class_Y+Class_Z") back as the game has it; `text` itself if
    // it has no stand-in MMOD knows (after listing every class, so it's found if it's there).
    std::string raw_class_name(std::string_view text);

    // Names people gave obfuscated classes, fields and methods, keyed by stand-in, which never
    // changes: "Ns_PJCZG692.Class_SDM0EEAA" -> "Ghost" (a class, by its key), and
    // "Ns_PJCZG692.Class_SDM0EEAA.float_TV0A51PW" -> "speed" (a field or method: its class's
    // key, a dot, its own). Renamed names show everywhere stand-ins did; lookups still take the
    // stand-in and the raw name too. Replaces the whole set.
    void set_renames(std::map<std::string, std::string> renames);
    const std::map<std::string, std::string>& renames() const { return renames_; }
    struct RenameTarget {
        std::string key;      // for set_renames
        NameKind kind = NameKind::Class;
        std::string current;  // the name shown now
        std::string stand_in;
        std::string raw;
        Address klass = 0;    // the class (the member's class for fields and methods)
    };
    // What a rename of `text` would change: a class ("Ns.Class_X" or "Class_X"), a field
    // ("Class_X.float_Y") or a method ("Class_X:Method_Y"). Only obfuscated names can be renamed.
    std::optional<RenameTarget> rename_target(std::string_view text, std::string* error = nullptr);
    // Whether `name` can be given to `target`: a C# identifier, not shaped like a stand-in, and not
    // already another class's (classes) or another member's of the class (fields, methods). Empty
    // is fine (back to the stand-in).
    bool check_new_name(const RenameTarget& target, std::string_view name, std::string* error = nullptr);

    // Unity: the names of the game objects these components (MonoBehaviours, Cameras, ...) are
    // on, read from Unity's own memory ("" where there's none). Where Unity keeps them differs
    // between versions, so it's worked out once per connection from the objects themselves and
    // a few engine components (Camera, Light, ...): only a layout that holds for several kinds of
    // component is used.
    std::vector<std::string> game_object_names(const Process& process, const std::vector<Address>& objects);
    // Unity: what's known about a C# object of a UnityEngine.Object class (a component, material,
    // ...). Destroyed is Unity's own test (m_CachedPtr cleared: calls on it fail). MaybeStale: its
    // native object doesn't point back to it, which live ones do in this Unity (checked on its
    // Transforms and Cameras), so it's probably a stale copy left in memory. NotUnity: not a
    // UnityEngine.Object (nothing tells); NotAnObject: no C# object there at all.
    enum class UnityState { NotUnity, Alive, Destroyed, MaybeStale, NotAnObject };
    UnityState unity_state(const Process& process, Address object);

    // Which names get stand-ins. ascii_gibberish is decided when connecting, from the game's own
    // classes (ascii_obfuscated); other_alphabets is on unless switched off for a game whose
    // real names are in another language. Changing it names everything again.
    const NameRules& rules() const { return rules_; }
    void set_other_alphabets(bool on);

private:
    std::optional<std::string> ask(const std::string& request, std::string* error);
    std::optional<ClassInfo> parseClass(const std::string& reply, std::string* error);
    // stand_in()/readable_type() that also remember the raw name, for lookups by stand-in.
    // For classes, `classKey` (the class's key) finds the name people gave it.
    std::string show(const std::string& raw, NameKind kind, std::string_view type = {}, std::string_view classKey = {});
    std::string showType(const std::string& raw);
    std::string showNamespace(const std::string& raw);
    // A field's or method's name: the user's, else its stand-in (also remembered for readable_text).
    std::string memberName(const std::string& classKey, const std::string& memberKey, const std::string& raw);
    // Every part of `text` that's a stand-in MMOD has seen, back as the game has it; false if one isn't known.
    bool rawParts(std::string_view text, std::string* out) const;

    std::unique_ptr<HelperConnection> helper_;
    std::string runtime_;
    bool il2cpp_ = false;
    std::size_t pointerSize_ = 8;  // the game's (IntPtr fields are this big)
    std::optional<std::vector<Assembly>> assemblies_;
    std::map<Address, std::vector<TypeEntry>> types_;
    std::map<Address, ClassInfo> classes_;
    std::map<std::string, Address> found_;  // full name -> class
    std::map<std::string, std::string> rawOf_;  // stand-in -> raw name
    std::map<std::string, std::string> shown_;  // raw name -> stand-in
    std::map<std::string, std::string> renames_;
    NameRules rules_;
    void forgetNames();  // after the names or the rules change
    // game_object_names: the component's native object -> its GameObject, and that -> its name.
    int gameObjectAt_ = -1, nameAt_ = -1;
    bool layoutTried_ = false;
    int backPointers_ = 0;  // unity_alive: 0 not checked yet, 1 live native objects point back (this Unity does), 2 they don't
};

// A name MMOD guesses for an obfuscated class, field or method, and why. Only a suggestion:
// nothing is renamed until someone accepts it (Client::set_renames).
struct NameSuggestion {
    std::string target;   // for Client::rename_target: "Ns.Class_X", "Ns.Class_X.float_Y"
    std::string current;  // the name shown now
    std::string name;     // the suggestion
    std::string why;
};
// Suggestions for a class and its own fields, from clues in the game:
//  - the class, from what other classes in its assembly call their fields of its type
//    (GameController.ghostAI -> GhostAI); with `references` false this slower part is skipped;
//  - a static field holding the class's own type -> Instance (a singleton);
//  - a field whose type no other field of the class has -> that type's name (AudioSource ->
//    audioSource, List<Player> -> players).
// Each one is a name the rename would accept, and no two are the same.
std::vector<NameSuggestion> suggest_names(Client& client, const ClassInfo& klass, bool references = true,
                                          const Process* process = nullptr);
// (With `process`, also: a component class from the names of the game objects its objects are
// on, e.g. objects on "Ghost" -> Ghost.)

// ---- Paths --------------------------------------------------------------------------------------
//
// "mono:Game.GameManager.instance.player.health": a class's static field, followed by fields
// through the objects it leads to. Fields holding objects are followed (read as a pointer),
// struct fields are entered, and "items[3]" picks an element of an array or List. Names are
// case-sensitive, like C#. The result is a plain pointer chain from the static field, so it keeps
// working as the game's objects change (until the game restarts).

bool is_path(std::string_view text);  // starts with "mono:" or "il2cpp:"
// The path without its "mono:" / "il2cpp:" (and surrounding spaces).
std::string path_body(std::string_view text);
// "mono:Namespace.Class:Method": a method (its code), not a field.
bool is_method_path(std::string_view text);
// "mono:object:<hex>...": starts at an object found in memory (not found again after a restart).
bool is_object_path(std::string_view text);

struct PathTarget {
    PointerPath path;      // to the field (or to the element)
    Field field;           // the last field (for elements: type_name/type_code are the element's)
    std::string owner;     // the class it belongs to
    std::string description;
};

std::optional<PathTarget> resolve_path(Client& client, const Process& process, std::string_view text,
                                       std::string* error = nullptr);

// How a field's value is read and written, if it's a plain number or bool (bools as a byte).
std::optional<std::pair<ValueType, int>> value_type_of(const Field& field);

// A C# string (System.String) at `object`: {vtable, sync, int32 length, UTF-16 chars}.
std::optional<std::string> read_string(const Process& process, Address object, std::size_t max = 4096);

// Every object of the class in the game's memory (objects whose first 8 bytes are its vtable),
// up to `max`. With `fields` (the class's fields, inherited ones too: Client::all_fields), places
// that only hold the vtable pointer by chance are left out: an object's bools must be 0 or 1 and
// its references must be null or lead to an object (and in IL2CPP games, its monitor is empty).
std::vector<Address> find_instances(const Process& process, const ClassInfo& klass, std::size_t max = 1000,
                                    const std::vector<Field>* fields = nullptr);

// One line about a field for people: "health: System.Single at +0x10".
std::string describe_field(const Field& field);

}  // namespace mmod::mono
