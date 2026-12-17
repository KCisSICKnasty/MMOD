// See call.hpp. Compiled with /EHa: a crash inside the game's code is caught by the caller.

#include "call.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace call {
namespace {

constexpr int kTypeBool = 0x02, kTypeChar = 0x03, kTypeI1 = 0x04, kTypeU1 = 0x05, kTypeI2 = 0x06, kTypeU2 = 0x07,
              kTypeI4 = 0x08, kTypeU4 = 0x09, kTypeI8 = 0x0A, kTypeU8 = 0x0B, kTypeR4 = 0x0C, kTypeR8 = 0x0D,
              kTypeString = 0x0E, kTypeValueType = 0x11, kTypeClass = 0x12, kTypeObject = 0x1C;

std::size_t numberSize(int code) {
    switch (code) {
    case kTypeBool: case kTypeI1: case kTypeU1: return 1;
    case kTypeChar: case kTypeI2: case kTypeU2: return 2;
    case kTypeI4: case kTypeU4: case kTypeR4: return 4;
    case kTypeI8: case kTypeU8: case kTypeR8: return 8;
    }
    return 0;
}

bool readNumber(const std::string& t, int code, void* out) {
    if (t.empty()) return false;
    char* end = nullptr;
    if (code == kTypeR4 || code == kTypeR8) {
        const double v = std::strtod(t.c_str(), &end);
        if (*end) return false;
        if (code == kTypeR4) *static_cast<float*>(out) = static_cast<float>(v);
        else *static_cast<double*>(out) = v;
        return true;
    }
    if (code == kTypeBool) {
        if (t == "true" || t == "1") *static_cast<std::uint8_t*>(out) = 1;
        else if (t == "false" || t == "0") *static_cast<std::uint8_t*>(out) = 0;
        else return false;
        return true;
    }
    const std::uint64_t v = t[0] == '-' ? static_cast<std::uint64_t>(std::strtoll(t.c_str(), &end, 0))
                                        : std::strtoull(t.c_str(), &end, 0);
    if (*end) return false;
    switch (code) {
    case kTypeI1: case kTypeU1: *static_cast<std::uint8_t*>(out) = static_cast<std::uint8_t>(v); return true;
    case kTypeI2: case kTypeU2: case kTypeChar: *static_cast<std::uint16_t*>(out) = static_cast<std::uint16_t>(v); return true;
    case kTypeI4: case kTypeU4: *static_cast<std::uint32_t*>(out) = static_cast<std::uint32_t>(v); return true;
    case kTypeI8: case kTypeU8: *static_cast<std::uint64_t*>(out) = v; return true;
    }
    return false;
}

bool committed(const void* p, std::size_t size) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    return static_cast<const char*>(p) + size <= static_cast<const char*>(mbi.BaseAddress) + mbi.RegionSize;
}

// The first line of an exception's text: "System.NullReferenceException: Object reference ...".
std::string exceptionText(Runtime& r, void* exception) {
    bool threw = false;
    std::string t = exception ? r.toText(exception, &threw) : std::string();
    if (threw) t.clear();
    if (const auto end = t.find_first_of("\r\n"); end != std::string::npos) t.resize(end);  // before the stack trace
    return t.empty() ? "an exception" : t;
}

// A Unity object of class `klass` named `name` (Resources.FindObjectsOfTypeAll + Object.name).
void* unityObject(Runtime& r, void* klass, const std::string& name, std::string* error) {
    if (!r.unityObject || !r.findAll || !r.getName || !r.isSubclass(klass, r.unityObject)) {
        *error = "objects can only be found by name in Unity games (for Unity objects); use object:<address>";
        return nullptr;
    }
    void* params[1] = {r.typeObject(klass)};
    void* exception = nullptr;
    void* list = r.invoke(r.findAll, nullptr, params, &exception);  // on this stack: the GC sees it
    if (exception || !list) {
        *error = "Unity couldn't list them: " + (exception ? exceptionText(r, exception) : std::string("nothing came back"));
        return nullptr;
    }
    const std::size_t count = r.arrayLength(list);
    std::vector<std::string> names;  // to say what there is if it isn't found
    // Is it in the scene and switched on (a GameObject, or a component's GameObject)? Assets and
    // switched-off copies with the same name come after it.
    auto active = [&](void* object) {
        void* klass = r.classOf(object);
        void* go = nullptr;
        if (r.gameObjectClass && r.isSubclass(klass, r.gameObjectClass)) {
            go = object;
        } else if (r.componentClass && r.gameObjectOf && r.isSubclass(klass, r.componentClass)) {
            void* e = nullptr;
            go = r.invoke(r.gameObjectOf, object, nullptr, &e);
            if (e) go = nullptr;
        }
        if (!go || !r.activeInHierarchy) return false;
        void* e = nullptr;
        void* boxed = r.invoke(r.activeInHierarchy, go, nullptr, &e);
        return !e && boxed && *static_cast<std::uint8_t*>(r.unbox(boxed)) != 0;
    };
    void* first = nullptr;
    for (std::size_t i = 0; i < count; ++i) {
        void* object = r.arrayItem(list, i);
        if (!object) continue;
        exception = nullptr;
        void* objectName = r.invoke(r.getName, object, nullptr, &exception);
        if (exception || !objectName) continue;
        std::string n = r.stringText(objectName);
        if (n == name) {
            if (active(object)) return object;
            if (!first) first = object;
            continue;
        }
        if (std::find(names.begin(), names.end(), n) == names.end()) names.push_back(std::move(n));
    }
    if (first) return first;  // none switched on: the first there is
    std::sort(names.begin(), names.end());
    // The names with what was typed in them first (the one meant is probably among them).
    auto lower = [](std::string t) {
        for (char& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return t;
    };
    const std::string wanted = lower(name);
    std::stable_partition(names.begin(), names.end(),
                          [&](const std::string& n) { return !wanted.empty() && lower(n).find(wanted) != std::string::npos; });
    std::string some;
    for (std::size_t i = 0; i < names.size() && i < 60; ++i) some += (i ? ", " : "") + names[i];
    if (names.size() > 60) some += ", ...";
    *error = "no " + r.className(klass) + " named \"" + name + "\"" +
             (names.empty() ? std::string(" (none are loaded)") : " (there's " + some + ")");
    return nullptr;
}

// A struct of numbers written as its fields, "x,y,z", into `out` (its instance fields, in order).
bool readStruct(Runtime& r, void* klass, const std::string& arg, std::uint8_t* out, std::size_t room, std::string* why) {
    std::vector<std::pair<int, std::size_t>> fields;
    if (!r.structFields(klass, &fields) || fields.empty()) {
        *why = "only structs made of numbers can be given";
        return false;
    }
    std::size_t at = 0;
    for (const auto& [code, offset] : fields) {
        const std::size_t size = numberSize(code);
        if (!size || offset + size > room) {
            *why = "only structs made of numbers can be given";
            return false;
        }
        if (at > arg.size()) {
            *why = "\"" + arg + "\" has the wrong number of fields";
            return false;
        }
        const auto comma = arg.find(',', at);
        const std::string part = arg.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
        if (!readNumber(part, code, out + offset)) {
            *why = "\"" + arg + "\": give its fields as numbers, e.g. 1,2,3";
            return false;
        }
        at = comma == std::string::npos ? arg.size() + 1 : comma + 1;
    }
    if (at <= arg.size()) {
        *why = "\"" + arg + "\" has the wrong number of fields";
        return false;
    }
    return true;
}

// A returned number, enum or struct of numbers written as an argument takes it ("2.5", "true",
// "3" for an enum, "1,0,0,1" for a Color), so it can be given back (undo); "" for other structs.
std::string argumentForm(Runtime& r, void* boxed, void* klass) {
    std::vector<std::pair<int, std::size_t>> fields;
    if (!r.structFields(klass, &fields) || fields.empty()) return {};
    const auto* data = static_cast<const std::uint8_t*>(r.unbox(boxed));
    if (!data) return {};
    std::string out;
    for (const auto& [code, offset] : fields) {
        const std::uint8_t* p = data + offset;
        char text[40];
        switch (code) {
        case kTypeBool: std::snprintf(text, sizeof text, "%s", *p ? "true" : "false"); break;
        case kTypeI1: std::snprintf(text, sizeof text, "%d", static_cast<int>(*reinterpret_cast<const std::int8_t*>(p))); break;
        case kTypeU1: std::snprintf(text, sizeof text, "%u", static_cast<unsigned>(*p)); break;
        case kTypeI2: std::snprintf(text, sizeof text, "%d", static_cast<int>(*reinterpret_cast<const std::int16_t*>(p))); break;
        case kTypeU2: case kTypeChar: std::snprintf(text, sizeof text, "%u", static_cast<unsigned>(*reinterpret_cast<const std::uint16_t*>(p))); break;
        case kTypeI4: std::snprintf(text, sizeof text, "%d", *reinterpret_cast<const std::int32_t*>(p)); break;
        case kTypeU4: std::snprintf(text, sizeof text, "%u", *reinterpret_cast<const std::uint32_t*>(p)); break;
        case kTypeI8: std::snprintf(text, sizeof text, "%lld", static_cast<long long>(*reinterpret_cast<const std::int64_t*>(p))); break;
        case kTypeU8: std::snprintf(text, sizeof text, "%llu", static_cast<unsigned long long>(*reinterpret_cast<const std::uint64_t*>(p))); break;
        case kTypeR4: std::snprintf(text, sizeof text, "%.9g", static_cast<double>(*reinterpret_cast<const float*>(p))); break;
        case kTypeR8: std::snprintf(text, sizeof text, "%.17g", *reinterpret_cast<const double*>(p)); break;
        default: return {};
        }
        out += (out.empty() ? "" : ",") + std::string(text);
    }
    return out;
}

}  // namespace

void* objectAt(Runtime& runtime, const std::string& text, void* klass, std::string* error) {
    char* end = nullptr;
    const std::string hex = text.rfind("object:", 0) == 0 ? text.substr(7) : text;
    const auto address = static_cast<std::uintptr_t>(std::strtoull(hex.c_str(), &end, 16));
    if (hex.empty() || *end || !committed(reinterpret_cast<void*>(address), 2 * sizeof(void*))) {
        *error = "there's no object at " + hex;
        return nullptr;
    }
    auto* object = reinterpret_cast<void*>(address);
    void* actual = runtime.classOf(object);
    if (!actual || (klass && !runtime.isSubclass(actual, klass))) {
        *error = "that object isn't a " + (klass ? runtime.className(klass) : std::string("C# object"));
        return nullptr;
    }
    return object;
}

bool parse_method(const std::string& text, MethodText* out, std::string* error) {
    const auto colon = text.find(':');
    if (colon == std::string::npos || colon == 0) {
        *error = "write the method as Class:Method (with its namespace, e.g. Game.Shop:Buy)";
        return false;
    }
    const std::string full = text.substr(0, colon);
    const std::string outer = full.substr(0, full.find('+'));
    out->ns.clear();
    out->klass = full;
    if (const auto dot = outer.rfind('.'); dot != std::string::npos) {
        out->ns = full.substr(0, dot);
        out->klass = full.substr(dot + 1);
    }
    for (char& c : out->klass) {
        if (c == '+') c = '/';
    }
    out->method = text.substr(colon + 1);
    out->parameters.clear();
    if (const auto open = out->method.find('('); open != std::string::npos) {
        out->parameters = out->method.substr(open);
        out->method.resize(open);
    }
    return true;
}

std::string run(Runtime& r, void* method, void* klass, const std::string& selfText,
                const std::vector<std::string>& arguments) {
    // Everything the runtime hands out lives on this stack while the call runs, where its garbage
    // collector looks for it.
    alignas(16) std::uint8_t values[kMaxArguments][64] = {};
    void* params[kMaxArguments] = {};
    void* self = nullptr;
    alignas(16) std::uint8_t structValue[256] = {};  // a struct given as numbers
    if (!selfText.empty() && klass && r.isValueType(klass)) {
        // A struct's method runs on the struct's data: where it is, or a copy made from numbers.
        std::string why;
        if (selfText.rfind("struct:", 0) == 0) {
            char* end = nullptr;
            const auto address = static_cast<std::uintptr_t>(std::strtoull(selfText.c_str() + 7, &end, 16));
            if (*end || !committed(reinterpret_cast<void*>(address), 1)) return "error the struct to call it on: there's nothing at " + selfText.substr(7);
            self = reinterpret_cast<void*>(address);
        } else if (readStruct(r, klass, selfText, structValue, sizeof(structValue), &why)) {
            self = structValue;
        } else {
            return "error the struct to call it on: " + why + " (or a mono: path to a field holding one)";
        }
    } else if (!selfText.empty()) {
        std::string why;
        self = selfText.rfind("object:", 0) == 0 ? objectAt(r, selfText, klass, &why)
                                                 : (klass ? unityObject(r, klass, selfText, &why) : nullptr);
        if (!self) return "error the object to call it on: " + (why.empty() ? "can't find \"" + selfText + "\"" : why);
        method = r.virtualMethod(self, method);  // its own override
    }
    const std::vector<Param> list = r.params(method);
    if (list.size() > kMaxArguments) return "error the method takes too many arguments";
    if (list.size() != arguments.size()) {
        return "error the method takes " + std::to_string(list.size()) + " argument(s), not " + std::to_string(arguments.size());
    }
    for (std::size_t i = 0; i < list.size(); ++i) {
        const Param& p = list[i];
        const std::string& arg = arguments[i];
        auto bad = [&](const std::string& why) { return "error argument " + std::to_string(i + 1) + " (" + p.type + "): " + why; };
        if (numberSize(p.code)) {
            if (!readNumber(arg, p.code, values[i])) return bad("\"" + arg + "\" isn't a " + p.type);
            params[i] = values[i];
        } else if (p.code == kTypeString) {
            void* s = arg == "null" ? nullptr : r.newString(arg);
            *reinterpret_cast<void**>(values[i]) = s;  // kept on this stack
            params[i] = s;
        } else if (p.code == kTypeValueType && p.klass) {
            // A struct of numbers: "x,y,z" into its instance fields, in order.
            std::string why;
            if (!readStruct(r, p.klass, arg, values[i], sizeof(values[i]), &why)) return bad(why);
            params[i] = values[i];
        } else if (p.code == kTypeClass || p.code == kTypeObject) {
            void* object = nullptr;
            std::string why;
            if (arg == "null") {
                object = nullptr;
            } else if (r.systemType && p.klass == r.systemType) {
                // A type: its class's full name, "Namespace.Class" (nested: "Outer+Inner").
                std::string full = arg;
                std::replace(full.begin(), full.end(), '+', '/');
                const std::size_t dot = full.rfind('.', full.find('/'));
                const std::string ns = dot == std::string::npos ? std::string() : full.substr(0, dot);
                const std::string name = dot == std::string::npos ? full : full.substr(dot + 1);
                void* klass = r.classByName(ns, name);
                if (!klass) return bad("no class " + arg + " (give a class's full name, e.g. UnityEngine.Light)");
                object = r.typeObject(klass);
                if (!object) return bad("Unity couldn't make a type for " + arg);
            } else if (arg.rfind("object:", 0) == 0) {
                object = objectAt(r, arg, p.klass, &why);
                if (!object) return bad(why);
            } else {
                object = p.klass ? unityObject(r, p.klass, arg, &why) : nullptr;
                if (!object) return bad(why.empty() ? "can't find \"" + arg + "\"" : why);
            }
            *reinterpret_cast<void**>(values[i]) = object;  // kept on this stack
            params[i] = object;
        } else {
            return bad("MMOD can't pass a " + p.type + " yet");
        }
    }
    void* exception = nullptr;
    void* result = r.invoke(method, self, params, &exception);
    if (exception) return "error the game's code threw " + exceptionText(r, exception);
    if (r.returnsVoid(method)) return "ok";
    if (!result) return "ok null";
    bool threw = false;
    const std::string text = r.toText(result, &threw);
    void* resultClass = r.classOf(result);
    const std::string kind = resultClass ? r.className(resultClass) : std::string("object");
    std::string reply = threw ? "ok a " + kind + " (its ToString() failed; for a Unity object that usually means it was destroyed)"
                              : "ok " + text;
    // After a \x1F, taken off the text by the client: an object (not a number or struct) as
    // "object:<hex>", to call on or pass next; a number or struct of numbers as "value:<as an
    // argument>" (e.g. to give it back for undo).
    if (resultClass && !r.isValueType(resultClass) && kind != "String") {
        char where[40];
        std::snprintf(where, sizeof where, "\x1Fobject:%llX", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(result)));
        reply += where;
    } else if (resultClass && r.isValueType(resultClass)) {
        if (const std::string value = argumentForm(r, result, resultClass); !value.empty()) reply += "\x1Fvalue:" + value;
    }
    return reply;
}

// ---- The Unity scene view ----------------------------------------------------------------------

namespace {

// Calls a method; false if it threw. Results live in the caller's locals (on the stack, where the
// garbage collector sees them).
bool invokeOk(Runtime& r, void* method, void* self, void** params, void** result) {
    void* exception = nullptr;
    *result = r.invoke(method, self, params, &exception);
    return exception == nullptr;
}

bool intResult(Runtime& r, void* method, void* self, std::int32_t* out) {
    void* boxed = nullptr;
    if (!method || !invokeOk(r, method, self, nullptr, &boxed) || !boxed) return false;
    *out = *static_cast<std::int32_t*>(r.unbox(boxed));
    return true;
}

std::string vector3(Runtime& r, void* method, void* self) {
    void* boxed = nullptr;
    if (!method || !invokeOk(r, method, self, nullptr, &boxed) || !boxed) return "-";
    const auto* v = static_cast<const float*>(r.unbox(boxed));
    char text[96];
    std::snprintf(text, sizeof(text), "%.9g,%.9g,%.9g", v[0], v[1], v[2]);
    return text;
}

bool readVector3(const std::string& text, float out[3]) {
    char* end = nullptr;
    const char* p = text.c_str();
    for (int i = 0; i < 3; ++i) {
        out[i] = std::strtof(p, &end);
        if (end == p) return false;
        p = end;
        if (i < 2) {
            if (*p != ',') return false;
            ++p;
        }
    }
    return *p == 0 && std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

std::string oneLine(std::string text) {
    for (char& c : text) {
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    }
    return text;
}

// The cameras switched on, and which one draws what the player sees: of those drawing to the
// screen (no picture of their own) that draw the world (their culling mask has the Default
// layer, so not one drawing only the HUD), the one drawn last (the highest depth); the main
// camera if Unity can't list them or none is such. MMOD's own free camera is left out.
struct ScreenCameras {
    struct One {
        void* camera = nullptr;
        float depth = 0;
        bool screen = false;
        bool main = false;
        std::int32_t mask = -1;
    };
    std::vector<One> all;
    void* picked = nullptr;
};

ScreenCameras screenCameras(Runtime& r, const SceneMethods& m) {
    ScreenCameras out;
    void* main = nullptr;
    if (m.mainCamera) invokeOk(r, m.mainCamera, nullptr, nullptr, &main);
    void* list = nullptr;
    if (m.allCameras && invokeOk(r, m.allCameras, nullptr, nullptr, &list) && list) {
        const std::size_t n = r.arrayLength(list);
        for (std::size_t i = 0; i < n && i < 64; ++i) {
            ScreenCameras::One one;
            one.camera = r.arrayItem(list, i);
            if (!one.camera) continue;
            void* go = nullptr;
            void* nameObject = nullptr;
            if (m.ownerObject && invokeOk(r, m.ownerObject, one.camera, nullptr, &go) && go && r.getName &&
                invokeOk(r, r.getName, go, nullptr, &nameObject) && nameObject && r.stringText(nameObject) == "MMOD free camera") {
                continue;
            }
            void* boxed = nullptr;
            if (m.depth && invokeOk(r, m.depth, one.camera, nullptr, &boxed) && boxed) one.depth = *static_cast<float*>(r.unbox(boxed));
            void* texture = nullptr;
            one.screen = !m.targetTexture || (invokeOk(r, m.targetTexture, one.camera, nullptr, &texture) && !texture);
            intResult(r, m.cullingMask, one.camera, &one.mask);
            one.main = one.camera == main;
            out.all.push_back(one);
        }
    }
    const ScreenCameras::One* best = nullptr;
    for (const auto& one : out.all) {
        if (!one.screen || !(one.mask & 1)) continue;
        if (!best || one.depth > best->depth || (one.depth == best->depth && one.main)) best = &one;
    }
    out.picked = best ? best->camera : main;
    return out;
}

// "N\t<id>\t<name>\t<active>\t<children>\t<position>\t<scale>" for a GameObject.
std::string node(Runtime& r, const SceneMethods& m, void* go) {
    std::int32_t id = 0;
    if (!intResult(r, m.instanceId, go, &id)) return {};
    void* nameObject = nullptr;
    std::string name;
    if (r.getName && invokeOk(r, r.getName, go, nullptr, &nameObject) && nameObject) name = r.stringText(nameObject);
    void* activeBoxed = nullptr;
    const bool active = invokeOk(r, m.activeSelf, go, nullptr, &activeBoxed) && activeBoxed &&
                        *static_cast<std::uint8_t*>(r.unbox(activeBoxed)) != 0;
    void* t = nullptr;
    std::int32_t children = 0;
    std::string position = "-";
    std::string scale = "-";
    if (invokeOk(r, m.transform, go, nullptr, &t) && t) {
        intResult(r, m.childCount, t, &children);
        position = vector3(r, m.position, t);
        if (m.scale) scale = vector3(r, m.scale, t);
    }
    return "N\t" + std::to_string(id) + "\t" + oneLine(name) + "\t" + (active ? "1" : "0") + "\t" +
           std::to_string(children) + "\t" + position + "\t" + scale + "\n";
}

// The GameObject with this instance ID, or null with *error.
void* gameObjectById(Runtime& r, const SceneMethods& m, const std::string& text, std::string* error) {
    char* end = nullptr;
    std::int32_t id = static_cast<std::int32_t>(std::strtol(text.c_str(), &end, 10));
    if (text.empty() || *end) {
        *error = "that isn't an object's ID";
        return nullptr;
    }
    void* params[1] = {&id};
    void* object = nullptr;
    if (!invokeOk(r, m.fromId, nullptr, params, &object) || !object) {
        *error = "there's no object with that ID any more (the scene may have changed)";
        return nullptr;
    }
    void* klass = r.classOf(object);
    if (!klass || !r.isSubclass(klass, m.gameObject)) {
        *error = "that ID isn't a GameObject";
        return nullptr;
    }
    return object;
}

bool activeSelf(Runtime& r, const SceneMethods& m, void* go) {
    void* boxed = nullptr;
    return invokeOk(r, m.activeSelf, go, nullptr, &boxed) && boxed && *static_cast<std::uint8_t*>(r.unbox(boxed)) != 0;
}

// The map's walk: the active objects exactly `want` levels below `go` (itself at `depth`), skipping
// hidden ones and all below them. Recursive so the objects stay in locals, where the collector sees them.
struct Walk {
    int maxNodes = 0;
    int shown = 0;
    ULONGLONG until = 0;  // GetTickCount64 deadline
    bool cut = false;
};

void walkLevel(Runtime& r, const SceneMethods& m, void* go, int depth, int want, std::string& out, Walk& w) {
    if (w.shown >= w.maxNodes || GetTickCount64() > w.until) {
        w.cut = true;
        return;
    }
    if (!activeSelf(r, m, go)) return;
    if (depth == want) {
        const std::string line = node(r, m, go);
        if (!line.empty()) {
            out += line;
            ++w.shown;
        }
        return;
    }
    void* t = nullptr;
    if (!invokeOk(r, m.transform, go, nullptr, &t) || !t) return;
    std::int32_t count = 0;
    intResult(r, m.childCount, t, &count);
    for (std::int32_t i = 0; i < count && i < kMaxSceneNodes && !w.cut; ++i) {
        std::int32_t index = i;
        void* params[1] = {&index};
        void* childTransform = nullptr;
        if (!invokeOk(r, m.child, t, params, &childTransform) || !childTransform) continue;
        void* childObject = nullptr;
        if (!invokeOk(r, m.ownerObject, childTransform, nullptr, &childObject) || !childObject) continue;
        walkLevel(r, m, childObject, depth + 1, want, out, w);
    }
}

// Calls `each(go)` for every scene's top-level objects (up to 64 scenes).
template <typename F>
bool forEachRoot(Runtime& r, const SceneMethods& m, F&& each) {
    std::int32_t count = 0;
    if (!intResult(r, m.sceneCount, nullptr, &count)) return false;
    for (std::int32_t i = 0; i < count && i < 64; ++i) {
        std::int32_t index = i;
        void* params[1] = {&index};
        void* boxedScene = nullptr;
        if (!invokeOk(r, m.sceneAt, nullptr, params, &boxedScene) || !boxedScene) continue;
        alignas(16) std::uint8_t sceneValue[64] = {};
        std::memcpy(sceneValue, r.unbox(boxedScene), sizeof(std::int32_t));
        void* roots = nullptr;
        if (!invokeOk(r, m.sceneRoots, sceneValue, nullptr, &roots) || !roots) continue;
        const std::size_t n = r.arrayLength(roots);
        for (std::size_t k = 0; k < n; ++k) {
            if (void* go = r.arrayItem(roots, k)) each(go);
        }
    }
    return true;
}

}  // namespace

std::string scene(Runtime& r, const SceneMethods& m, const std::vector<std::string>& request) {
    if (!m.missing.empty()) return "error this game's Unity has no " + m.missing + " (it was left out of the build)";
    if (request.empty()) return "error scene needs a request";
    const std::string& what = request[0];
    std::string error;
    if (what == "walk") {
        // "walk <levels> <most> <ms>": the active objects of every scene, nearest the top first, in one
        // call (the map: one frame of the game's instead of one per object).
        const int levels = request.size() > 1 ? std::clamp(std::atoi(request[1].c_str()), 0, 8) : 3;
        Walk w;
        w.maxNodes = request.size() > 2 ? std::clamp(std::atoi(request[2].c_str()), 1, 20000) : 4000;
        const int ms = request.size() > 3 ? std::clamp(std::atoi(request[3].c_str()), 10, 2000) : 200;
        w.until = GetTickCount64() + static_cast<ULONGLONG>(ms);
        std::string out = "ok\n";
        for (int want = 0; want <= levels && !w.cut; ++want) {
            if (!forEachRoot(r, m, [&](void* go) {
                    if (!w.cut) walkLevel(r, m, go, 0, want, out, w);
                })) {
                return "error Unity couldn't say which scenes are loaded";
            }
        }
        if (w.cut) out += "+\t1\n";
        return out;
    }
    if (what == "tagged" && request.size() == 2) {
        if (!m.withTag) return "error this game's Unity can't find objects by tag";
        void* tag = r.newString(request[1]);
        void* params[1] = {tag};
        void* list = nullptr;
        if (!invokeOk(r, m.withTag, nullptr, params, &list)) return "error there's no tag " + request[1] + " in this game";
        std::string out = "ok\n";
        const std::size_t n = list ? r.arrayLength(list) : 0;
        for (std::size_t i = 0; i < n && i < 64; ++i) {
            if (void* go = r.arrayItem(list, i)) out += node(r, m, go);
        }
        return out;
    }
    if (what == "ray" && request.size() == 4) {
        // Physics.Raycast(origin, direction, out hit, max, all layers, ignoring triggers): where the
        // ray first meets something solid.
        if (!m.raycast) return "error this game's Unity can't cast rays (Physics was left out of the build)";
        alignas(16) float origin[4] = {};
        alignas(16) float direction[4] = {};
        if (!readVector3(request[1], origin) || !readVector3(request[2], direction)) return "error give the ray as x,y,z x,y,z";
        float most = static_cast<float>(std::atof(request[3].c_str()));
        std::int32_t layers = -1;
        std::int32_t triggers = 1;  // QueryTriggerInteraction.Ignore
        alignas(16) std::uint8_t hit[128] = {};
        void* params[6] = {origin, direction, hit, &most, &layers, &triggers};
        void* boxed = nullptr;
        if (!invokeOk(r, m.raycast, nullptr, params, &boxed) || !boxed) return "error Unity couldn't cast the ray (it threw)";
        if (!*static_cast<std::uint8_t*>(r.unbox(boxed))) return "ok none";
        const auto* p = reinterpret_cast<const float*>(hit);  // RaycastHit starts with its point
        char text[96];
        std::snprintf(text, sizeof text, "ok %.9g,%.9g,%.9g", p[0], p[1], p[2]);
        return text;
    }
    if (what == "maincamera") {
        if (!m.mainCamera) return "error this game's Unity can't say which camera is the main one";
        void* cam = nullptr;
        if (!invokeOk(r, m.mainCamera, nullptr, nullptr, &cam) || !cam) return "error there's no main camera now";
        void* go = nullptr;
        if (!invokeOk(r, m.ownerObject, cam, nullptr, &go) || !go) return "error the main camera has no object";
        return "ok\n" + node(r, m, go);
    }
    if (what == "camera" && request.size() == 6) {
        // The map's camera: a new object with a Camera, looking straight down, drawing into a picture
        // of its own (never onto the screen).
        if (!m.newGameObject || !m.addComponent || !m.camera || !m.renderTexture || !m.newRenderTexture ||
            !m.setTargetTexture || !m.setFieldOfView || !m.setFarClip || !m.setRotation || !m.setPosition) {
            return "error this game's Unity can't make a camera (parts of it were left out of the build)";
        }
        std::int32_t w = std::atoi(request[1].c_str());
        std::int32_t h = std::atoi(request[2].c_str());
        alignas(16) float at[4] = {};
        if (w < 16 || h < 16 || w > 4096 || h > 4096 || !readVector3(request[3], at)) return "error bad camera request";
        float fov = static_cast<float>(std::atof(request[4].c_str()));
        float farClip = static_cast<float>(std::atof(request[5].c_str()));
        float nearClip = 0.3f;
        void* ignored = nullptr;
        void* go = r.newObject(m.gameObject);
        if (!go) return "error Unity couldn't make an object";
        {
            void* params[1] = {r.newString("MMOD map camera")};
            if (!invokeOk(r, m.newGameObject, go, params, &ignored)) return "error Unity couldn't make an object (it threw)";
        }
        void* cam = nullptr;
        {
            void* params[1] = {r.typeObject(m.camera)};
            if (!invokeOk(r, m.addComponent, go, params, &cam) || !cam) {
                if (m.destroy) {
                    void* dp[1] = {go};
                    invokeOk(r, m.destroy, nullptr, dp, &ignored);
                }
                return "error Unity couldn't add a camera";
            }
        }
        void* picture = r.newObject(m.renderTexture);
        {
            std::int32_t depth = 24;
            void* params[3] = {&w, &h, &depth};
            if (!picture || !invokeOk(r, m.newRenderTexture, picture, params, &ignored)) {
                if (m.destroy) {
                    void* dp[1] = {go};
                    invokeOk(r, m.destroy, nullptr, dp, &ignored);
                }
                return "error Unity couldn't make the camera's picture";
            }
        }
        // Drawn as the game's own camera draws (its culling, clear and render settings: some shaders
        // only work with them), then placed and aimed as the map's.
        if (m.copyFrom && m.mainCamera) {
            void* main = nullptr;
            if (invokeOk(r, m.mainCamera, nullptr, nullptr, &main) && main) {
                void* params[1] = {main};
                invokeOk(r, m.copyFrom, cam, params, &ignored);
            }
        }
        bool fine = true;
        {
            void* params[1] = {&fov};
            fine &= invokeOk(r, m.setFieldOfView, cam, params, &ignored);
        }
        {
            void* params[1] = {&farClip};
            fine &= invokeOk(r, m.setFarClip, cam, params, &ignored);
        }
        if (m.setNearClip) {
            void* params[1] = {&nearClip};
            invokeOk(r, m.setNearClip, cam, params, &ignored);
        }
        void* t = nullptr;
        fine &= invokeOk(r, m.transform, go, nullptr, &t) && t;
        if (t) {
            // Pitched 90 degrees down about X: looking along -Y, its top towards +Z (north).
            alignas(16) float q[4] = {0.70710678f, 0, 0, 0.70710678f};
            void* rp[1] = {q};
            fine &= invokeOk(r, m.setRotation, t, rp, &ignored);
            void* pp[1] = {at};
            fine &= invokeOk(r, m.setPosition, t, pp, &ignored);
        }
        {
            void* params[1] = {picture};  // last: it draws from the next frame on
            fine &= invokeOk(r, m.setTargetTexture, cam, params, &ignored);
        }
        std::int32_t goId = 0;
        std::int32_t pictureId = 0;
        std::int32_t camId = 0;
        intResult(r, m.instanceId, go, &goId);
        intResult(r, m.instanceId, picture, &pictureId);
        intResult(r, m.instanceId, cam, &camId);
        if (!fine) {
            if (m.destroy) {
                void* dp[1] = {go};
                invokeOk(r, m.destroy, nullptr, dp, &ignored);
                void* dq[1] = {picture};
                invokeOk(r, m.destroy, nullptr, dq, &ignored);
            }
            return "error Unity refused to set the camera up";
        }
        return "ok " + std::to_string(goId) + " " + std::to_string(pictureId) + " " + std::to_string(camId);
    }
    if ((what == "camdraw" || what == "camenable") && request.size() >= 2) {
        // The map's camera (its Camera's ID): one picture now (Render), or drawing every frame on/off.
        char* end = nullptr;
        std::int32_t id = static_cast<std::int32_t>(std::strtol(request[1].c_str(), &end, 10));
        void* params[1] = {&id};
        void* cam = nullptr;
        if (!invokeOk(r, m.fromId, nullptr, params, &cam) || !cam || !m.camera || !r.isSubclass(r.classOf(cam), m.camera)) {
            return "error the map's camera is gone (the scene may have changed)";
        }
        void* ignored = nullptr;
        if (what == "camdraw") {
            if (!m.render) return "error this game's Unity can't draw a camera on request";
            // "raw": the plain map: no fog, the sun as plain white daylight without shadows, the
            // ambient light bright; all put back right after this one drawing (the game's own
            // camera draws later in the frame and never sees them).
            const bool raw = request.size() >= 3 && request[2] == "raw";
            std::uint8_t fogWas = 0;
            bool fogKnown = false;
            void* sun = nullptr;
            float intensityWas = 0;
            std::int32_t shadowsWas = 0;
            alignas(16) float colourWas[4] = {};
            alignas(16) float ambientWas[4] = {};
            bool intensityKnown = false, shadowsKnown = false, colourKnown = false, ambientKnown = false;
            auto get = [&](void* method, void* self, void* out, std::size_t size) {
                void* boxed = nullptr;
                if (!method || !invokeOk(r, method, self, nullptr, &boxed) || !boxed) return false;
                std::memcpy(out, r.unbox(boxed), size);
                return true;
            };
            auto set = [&](void* method, void* self, void* value) {
                if (!method) return;
                void* params[1] = {value};
                invokeOk(r, method, self, params, &ignored);
            };
            if (raw) {
                if (m.setFog && get(m.getFog, nullptr, &fogWas, 1)) {
                    fogKnown = true;
                    std::uint8_t off = 0;
                    set(m.setFog, nullptr, &off);
                }
                if (m.getSun && invokeOk(r, m.getSun, nullptr, nullptr, &sun) && sun) {
                    intensityKnown = m.setLightIntensity && get(m.lightIntensity, sun, &intensityWas, 4);
                    shadowsKnown = m.setLightShadows && get(m.lightShadows, sun, &shadowsWas, 4);
                    colourKnown = m.setLightColour && get(m.lightColour, sun, colourWas, 16);
                    float daylight = std::max(intensityWas, 1.2f);
                    std::int32_t none = 0;
                    alignas(16) float white[4] = {1, 1, 1, 1};
                    if (intensityKnown) set(m.setLightIntensity, sun, &daylight);
                    if (shadowsKnown) set(m.setLightShadows, sun, &none);
                    if (colourKnown) set(m.setLightColour, sun, white);
                }
                if (m.setAmbientLight && get(m.ambientLight, nullptr, ambientWas, 16)) {
                    ambientKnown = true;
                    alignas(16) float bright[4] = {0.8f, 0.8f, 0.8f, 1};
                    set(m.setAmbientLight, nullptr, bright);
                }
            }
            const bool drew = invokeOk(r, m.render, cam, nullptr, &ignored);
            if (fogKnown) set(m.setFog, nullptr, &fogWas);
            if (sun && intensityKnown) set(m.setLightIntensity, sun, &intensityWas);
            if (sun && shadowsKnown) set(m.setLightShadows, sun, &shadowsWas);
            if (sun && colourKnown) set(m.setLightColour, sun, colourWas);
            if (ambientKnown) set(m.setAmbientLight, nullptr, ambientWas);
            return drew ? "ok" : "error Unity couldn't draw the camera (it threw)";
        }
        if (!m.setEnabled || request.size() < 3) return "error this game's Unity can't switch a camera";
        std::uint8_t on = request[2] == "1" ? 1 : 0;
        void* ep[1] = {&on};
        return invokeOk(r, m.setEnabled, cam, ep, &ignored) ? "ok" : "error Unity refused (it threw)";
    }
    if (what == "cameras") {
        const auto cameras = screenCameras(r, m);
        std::string out = "ok\n";
        for (const auto& one : cameras.all) {
            void* go = nullptr;
            void* nameObject = nullptr;
            std::string name;
            std::int32_t id = 0;
            if (m.ownerObject && invokeOk(r, m.ownerObject, one.camera, nullptr, &go) && go) {
                intResult(r, m.instanceId, go, &id);
                if (r.getName && invokeOk(r, r.getName, go, nullptr, &nameObject) && nameObject) name = r.stringText(nameObject);
            }
            char text[160];
            std::snprintf(text, sizeof text, "\t%.9g\t%d\t%d\t%d\t%d\n", one.depth, one.screen ? 1 : 0, one.main ? 1 : 0, one.mask,
                          one.camera == cameras.picked ? 1 : 0);
            out += "K\t" + std::to_string(id) + "\t" + oneLine(name) + text;
        }
        return out;
    }
    if (what == "freecam" && request.size() >= 2) {
        // The free camera: a camera object of MMOD's, drawn over the game's own (a higher depth),
        // moved and turned by MMOD; the game's own camera and player stay where they are.
        void* ignored = nullptr;
        auto readFloats = [](const std::string& text, float* out, int n) {
            const char* p = text.c_str();
            for (int i = 0; i < n; ++i) {
                char* end = nullptr;
                out[i] = std::strtof(p, &end);
                if (end == p || !std::isfinite(out[i])) return false;
                p = end;
                if (i + 1 < n && *p++ != ',') return false;
            }
            return *p == 0;
        };
        auto place = [&](void* go, float* at, float* rotation) {
            void* t = nullptr;
            if (!invokeOk(r, m.transform, go, nullptr, &t) || !t) return false;
            void* pp[1] = {at};
            void* rp[1] = {rotation};
            return invokeOk(r, m.setPosition, t, pp, &ignored) && invokeOk(r, m.setRotation, t, rp, &ignored);
        };
        if (request[1] == "on") {
            if (!m.newGameObject || !m.addComponent || !m.camera || !m.copyFrom || !m.mainCamera || !m.setRotation ||
                !m.rotation || !m.ownerObject) {
                return "error this game's Unity can't make a camera (parts of it were left out of the build)";
            }
            void* main = screenCameras(r, m).picked;
            if (!main) return "error there's no camera drawing the game now";
            void* mainGo = nullptr;
            void* mainT = nullptr;
            if (!invokeOk(r, m.ownerObject, main, nullptr, &mainGo) || !mainGo || !invokeOk(r, m.transform, mainGo, nullptr, &mainT) ||
                !mainT) {
                return "error the main camera has no object";
            }
            alignas(16) float at[4] = {};
            alignas(16) float rotation[4] = {0, 0, 0, 1};
            void* boxed = nullptr;
            if (!invokeOk(r, m.position, mainT, nullptr, &boxed) || !boxed) return "error the main camera's position couldn't be read";
            std::memcpy(at, r.unbox(boxed), 12);
            if (!invokeOk(r, m.rotation, mainT, nullptr, &boxed) || !boxed) return "error the main camera's rotation couldn't be read";
            std::memcpy(rotation, r.unbox(boxed), 16);
            void* go = r.newObject(m.gameObject);
            if (!go) return "error Unity couldn't make an object";
            void* np[1] = {r.newString("MMOD free camera")};
            if (!invokeOk(r, m.newGameObject, go, np, &ignored)) return "error Unity couldn't make an object (it threw)";
            void* cam = nullptr;
            void* cp[1] = {r.typeObject(m.camera)};
            bool fine = invokeOk(r, m.addComponent, go, cp, &cam) && cam;
            if (fine) {
                void* fp[1] = {main};
                fine = invokeOk(r, m.copyFrom, cam, fp, &ignored);  // (its settings, view and picture: the screen's)
            }
            if (fine && m.depth && m.setDepth && invokeOk(r, m.depth, main, nullptr, &boxed) && boxed) {
                float depth = *static_cast<float*>(r.unbox(boxed)) + 1;  // drawn after (over) the game's
                void* dp[1] = {&depth};
                invokeOk(r, m.setDepth, cam, dp, &ignored);
            }
            fine = fine && place(go, at, rotation);
            if (!fine) {
                if (m.destroy) {
                    void* dp[1] = {go};
                    invokeOk(r, m.destroy, nullptr, dp, &ignored);
                }
                return "error Unity refused to set the camera up";
            }
            std::string was = "-";
            if (request.size() >= 3 && request[2] == "pause" && m.timeScale && m.setTimeScale &&
                invokeOk(r, m.timeScale, nullptr, nullptr, &boxed) && boxed) {
                char text[32];
                std::snprintf(text, sizeof text, "%.9g", *static_cast<float*>(r.unbox(boxed)));
                float stopped = 0;
                void* sp[1] = {&stopped};
                if (invokeOk(r, m.setTimeScale, nullptr, sp, &ignored)) was = text;
            }
            std::int32_t goId = 0;
            intResult(r, m.instanceId, go, &goId);
            // The camera itself too (its field of view is changed by `freecam fov`), and the view
            // it started with (-1: not known).
            std::int32_t camId = 0;
            intResult(r, m.instanceId, cam, &camId);
            float fov = -1;
            if (m.fieldOfView && invokeOk(r, m.fieldOfView, cam, nullptr, &boxed) && boxed) fov = *static_cast<float*>(r.unbox(boxed));
            char text[320];
            std::snprintf(text, sizeof text, "ok %d %.9g,%.9g,%.9g %.9g,%.9g,%.9g,%.9g %s %d %.9g", goId, at[0], at[1], at[2], rotation[0],
                          rotation[1], rotation[2], rotation[3], was.c_str(), camId, fov);
            return text;
        }
        if (request[1] == "fov" && request.size() == 4) {
            // The free camera's field of view (degrees).
            std::int32_t id = static_cast<std::int32_t>(std::strtol(request[2].c_str(), nullptr, 10));
            void* params[1] = {&id};
            void* cam = nullptr;
            float fov = 0;
            if (!m.setFieldOfView) return "error this game's Unity can't change a camera's view";
            if (!invokeOk(r, m.fromId, nullptr, params, &cam) || !cam || !r.isSubclass(r.classOf(cam), m.camera)) {
                return "error the free camera is gone (the scene may have changed)";
            }
            if (!readFloats(request[3], &fov, 1) || fov < 1 || fov > 179) return "error bad field of view";
            void* fp[1] = {&fov};
            return invokeOk(r, m.setFieldOfView, cam, fp, &ignored) ? "ok" : "error Unity refused to change the camera's view";
        }
        if ((request[1] == "move" && request.size() == 5) || (request[1] == "off" && request.size() == 4)) {
            std::int32_t id = static_cast<std::int32_t>(std::strtol(request[2].c_str(), nullptr, 10));
            void* params[1] = {&id};
            void* go = nullptr;
            if (!invokeOk(r, m.fromId, nullptr, params, &go) || !go || !r.isSubclass(r.classOf(go), m.gameObject)) {
                if (request[1] == "move") return "error the free camera is gone (the scene may have changed)";
                go = nullptr;
            }
            if (request[1] == "move") {
                alignas(16) float at[4] = {};
                alignas(16) float rotation[4] = {};
                if (!readFloats(request[3], at, 3) || !readFloats(request[4], rotation, 4)) return "error bad free camera request";
                return place(go, at, rotation) ? "ok" : "error Unity refused to move the camera";
            }
            if (go && m.destroy) {
                void* dp[1] = {go};
                invokeOk(r, m.destroy, nullptr, dp, &ignored);
            }
            float scale = 0;
            if (request[3] != "-" && m.setTimeScale && readFloats(request[3], &scale, 1)) {
                void* sp[1] = {&scale};
                invokeOk(r, m.setTimeScale, nullptr, sp, &ignored);
            }
            return "ok";
        }
        return "error usage: freecam on [pause] | move <id> <x,y,z> <x,y,z,w> | fov <camera id> <degrees> | off <id> <time scale or ->";
    }
    if (what == "sun" && request.size() >= 2) {
        // The scene's sun (RenderSettings.sun, a directional light): its rotation, read or set.
        void* ignored = nullptr;
        void* light = nullptr;
        if (!m.ownerObject || !m.setRotation) return "error this game's Unity can't turn its sun (parts of it were left out of the build)";
        if (!m.getSun || !invokeOk(r, m.getSun, nullptr, nullptr, &light) || !light) return "error this scene has no sun (RenderSettings.sun)";
        void* go = nullptr;
        void* t = nullptr;
        if (!invokeOk(r, m.ownerObject, light, nullptr, &go) || !go || !invokeOk(r, m.transform, go, nullptr, &t) || !t) {
            return "error the sun has no object";
        }
        if (request[1] == "get") {
            void* boxed = nullptr;
            if (!m.rotation || !invokeOk(r, m.rotation, t, nullptr, &boxed) || !boxed) return "error the sun's rotation couldn't be read";
            float q[4];
            std::memcpy(q, r.unbox(boxed), 16);
            char text[128];
            std::snprintf(text, sizeof text, "ok %.9g,%.9g,%.9g,%.9g", q[0], q[1], q[2], q[3]);
            return text;
        }
        if (request[1] == "set" && request.size() == 3) {
            alignas(16) float q[4] = {};
            const char* p = request[2].c_str();
            for (int i = 0; i < 4; ++i) {
                char* end = nullptr;
                q[i] = std::strtof(p, &end);
                if (end == p || !std::isfinite(q[i])) return "error bad sun rotation";
                p = end;
                if (i < 3 && *p++ != ',') return "error bad sun rotation";
            }
            void* rp[1] = {q};
            return invokeOk(r, m.setRotation, t, rp, &ignored) ? "ok" : "error Unity refused to turn the sun";
        }
        return "error usage: sun get | sun set <x,y,z,w>";
    }
    if (what == "uncamera" && request.size() == 3) {
        if (!m.destroy) return "error this game's Unity can't take objects out";
        void* ignored = nullptr;
        for (int i = 1; i <= 2; ++i) {
            char* end = nullptr;
            std::int32_t id = static_cast<std::int32_t>(std::strtol(request[i].c_str(), &end, 10));
            if (!id) continue;
            void* params[1] = {&id};
            void* object = nullptr;
            if (!invokeOk(r, m.fromId, nullptr, params, &object) || !object) continue;  // gone already
            void* dp[1] = {object};
            invokeOk(r, m.destroy, nullptr, dp, &ignored);
        }
        return "ok";
    }
    if (what == "prefabs" && request.size() == 3) {
        // Loaded objects that are in no scene: prefabs (and other loaded templates) a copy can be
        // made of. Only top-level ones, not hidden, whose name has the text (case-insensitive).
        if (!m.findAllObjects || !m.objectScene) return "error this game's Unity can't list what it has loaded";
        auto lower = [](std::string t) {
            for (char& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return t;
        };
        const std::string want = lower(request[1]);
        const int most = std::clamp(std::atoi(request[2].c_str()), 1, 5000);
        void* tp[1] = {r.typeObject(m.gameObject)};
        void* all = nullptr;
        if (!invokeOk(r, m.findAllObjects, nullptr, tp, &all) || !all) return "error Unity couldn't list what it has loaded";
        std::string out = "ok\n";
        int shown = 0;
        const std::size_t n = r.arrayLength(all);
        // On the game's main thread: at most about a second of it (games with very many objects).
        const ULONGLONG until = GetTickCount64() + 1000;
        for (std::size_t i = 0; i < n && shown < most; ++i) {
            if (GetTickCount64() > until) {
                out += "+\t" + std::to_string(n - i) + "\n";  // not looked at
                break;
            }
            void* go = r.arrayItem(all, i);
            if (!go) continue;
            void* boxed = nullptr;
            if (!invokeOk(r, m.objectScene, go, nullptr, &boxed) || !boxed) continue;
            if (*static_cast<std::int32_t*>(r.unbox(boxed)) != 0) continue;  // in a scene
            std::int32_t flags = 0;
            if (m.hideFlags && intResult(r, m.hideFlags, go, &flags) && flags != 0) continue;  // Unity's own, hidden
            void* t = nullptr;
            void* top = nullptr;
            if (m.root && invokeOk(r, m.transform, go, nullptr, &t) && t && invokeOk(r, m.root, t, nullptr, &top) && top != t) {
                continue;  // a part of a prefab, not the prefab
            }
            void* nameObject = nullptr;
            if (!want.empty() && (!r.getName || !invokeOk(r, r.getName, go, nullptr, &nameObject) || !nameObject ||
                                  lower(r.stringText(nameObject)).find(want) == std::string::npos)) {
                continue;
            }
            out += node(r, m, go);
            ++shown;
        }
        return out;
    }
    if (what == "load" && request.size() == 2) {
        // A prefab from the game's Resources folders, loaded as the game would (its path as
        // Resources.Load takes it, e.g. "items/crate").
        if (!m.resourcesLoad) return "error this game's Unity can't load from its Resources folders";
        void* params[2] = {r.newString(request[1]), r.typeObject(m.gameObject)};
        void* prefab = nullptr;
        if (!invokeOk(r, m.resourcesLoad, nullptr, params, &prefab)) return "error Unity couldn't load it (it threw)";
        if (!prefab) return "error the game has nothing at " + request[1] + " in its Resources folders";
        return "ok\n" + node(r, m, prefab);
    }
    if (what == "roots") {
        std::int32_t count = 0;
        if (!intResult(r, m.sceneCount, nullptr, &count)) return "error Unity couldn't say which scenes are loaded";
        std::string out = "ok\n";
        int shown = 0;
        int more = 0;
        for (std::int32_t i = 0; i < count && i < 64; ++i) {
            std::int32_t index = i;
            void* params[1] = {&index};
            void* boxedScene = nullptr;
            if (!invokeOk(r, m.sceneAt, nullptr, params, &boxedScene) || !boxedScene) continue;
            alignas(16) std::uint8_t sceneValue[64] = {};
            std::memcpy(sceneValue, r.unbox(boxedScene), sizeof(std::int32_t));  // a Scene is its handle
            void* nameObject = nullptr;
            std::string name;
            if (invokeOk(r, m.sceneName, sceneValue, nullptr, &nameObject) && nameObject) name = r.stringText(nameObject);
            out += "S\t" + oneLine(name) + "\n";
            void* roots = nullptr;
            if (!invokeOk(r, m.sceneRoots, sceneValue, nullptr, &roots) || !roots) continue;
            const std::size_t n = r.arrayLength(roots);
            for (std::size_t k = 0; k < n; ++k) {
                if (shown >= kMaxSceneNodes) {
                    ++more;
                    continue;
                }
                void* go = r.arrayItem(roots, k);
                if (!go) continue;
                out += node(r, m, go);
                ++shown;
            }
        }
        if (more) out += "+\t" + std::to_string(more) + "\n";
        return out;
    }
    if (request.size() < 2) return "error say which object (its ID)";
    void* go = gameObjectById(r, m, request[1], &error);
    if (!go) return "error " + error;
    if (what == "get") return "ok\n" + node(r, m, go);
    if (what == "destroy") {
        if (!m.destroy) return "error this game's Unity can't take objects out";
        void* ignored = nullptr;
        void* dp[1] = {go};
        return invokeOk(r, m.destroy, nullptr, dp, &ignored) ? "ok" : "error Unity refused to take it out";
    }
    if (what == "spawn" && request.size() == 3) {
        // A copy of the object (Object.Instantiate), where the camera looks: along its view up to
        // <metres>, stopping short of anything solid, then down onto the floor there; turned the
        // way the camera faces. The free camera, if it's on, else the game's camera.
        if (!m.instantiate) return "error this game's Unity can't make copies of objects";
        if (!m.rotation) return "error this game's Unity can't say which way the camera looks";
        const float metres = std::clamp(static_cast<float>(std::atof(request[2].c_str())), 0.5f, 100.0f);
        void* cam = nullptr;
        void* list = nullptr;
        if (m.allCameras && invokeOk(r, m.allCameras, nullptr, nullptr, &list) && list) {
            for (std::size_t i = 0; i < r.arrayLength(list) && !cam; ++i) {
                void* c = r.arrayItem(list, i);
                void* owner = nullptr;
                void* nameObject = nullptr;
                if (c && invokeOk(r, m.ownerObject, c, nullptr, &owner) && owner && r.getName &&
                    invokeOk(r, r.getName, owner, nullptr, &nameObject) && nameObject && r.stringText(nameObject) == "MMOD free camera") {
                    cam = c;
                }
            }
        }
        if (!cam) cam = screenCameras(r, m).picked;
        if (!cam) return "error there's no camera drawing the game now";
        void* camObject = nullptr;
        void* camT = nullptr;
        if (!invokeOk(r, m.ownerObject, cam, nullptr, &camObject) || !camObject ||
            !invokeOk(r, m.transform, camObject, nullptr, &camT) || !camT) {
            return "error the camera has no object";
        }
        void* boxed = nullptr;
        alignas(16) float eye[4] = {};
        alignas(16) float q[4] = {0, 0, 0, 1};
        if (!invokeOk(r, m.position, camT, nullptr, &boxed) || !boxed) return "error the camera's position couldn't be read";
        std::memcpy(eye, r.unbox(boxed), 12);
        if (!invokeOk(r, m.rotation, camT, nullptr, &boxed) || !boxed) return "error the camera's rotation couldn't be read";
        std::memcpy(q, r.unbox(boxed), 16);
        // Its forward (+Z turned by the rotation), and that flat on the ground.
        alignas(16) float forward[4] = {2 * (q[0] * q[2] + q[3] * q[1]), 2 * (q[1] * q[2] - q[3] * q[0]),
                                        1 - 2 * (q[0] * q[0] + q[1] * q[1]), 0};
        float flatX = forward[0], flatZ = forward[2];
        const float flat = std::sqrt(flatX * flatX + flatZ * flatZ);
        if (flat < 1e-4f) {
            flatX = 0;
            flatZ = 1;  // straight down or up: no way it faces; north
        } else {
            flatX /= flat;
            flatZ /= flat;
        }
        auto ray = [&](const float* from, const float* direction, float most, float* hitAt) {
            if (!m.raycast) return false;
            alignas(16) float o[4] = {from[0], from[1], from[2], 0};
            alignas(16) float d[4] = {direction[0], direction[1], direction[2], 0};
            std::int32_t layers = -1;
            std::int32_t triggers = 1;  // QueryTriggerInteraction.Ignore
            alignas(16) std::uint8_t hit[128] = {};
            void* params[6] = {o, d, hit, &most, &layers, &triggers};
            void* result = nullptr;
            if (!invokeOk(r, m.raycast, nullptr, params, &result) || !result || !*static_cast<std::uint8_t*>(r.unbox(result))) return false;
            std::memcpy(hitAt, hit, 12);  // RaycastHit starts with its point
            return true;
        };
        float aim[3] = {eye[0] + forward[0] * metres, eye[1] + forward[1] * metres, eye[2] + forward[2] * metres};
        float back = 0;
        float hitAt[3];
        if (ray(eye, forward, metres, hitAt)) {
            std::memcpy(aim, hitAt, sizeof aim);
            if (hitAt[1] > eye[1] - 1.0f) back = 0.5f;  // a wall or a thing, not the floor looked at: half a metre back
        }
        const float reach = std::max(1.0f, (aim[0] - eye[0]) * flatX + (aim[2] - eye[2]) * flatZ - back);
        alignas(16) float at[4] = {eye[0] + flatX * reach, std::min(eye[1], aim[1]), eye[2] + flatZ * reach, 0};
        const float above[3] = {at[0], at[1] + 0.5f, at[2]};
        const float down[3] = {0, -1, 0};
        if (ray(above, down, 50, hitAt)) at[1] = hitAt[1];
        const float yaw = std::atan2(flatX, flatZ);
        alignas(16) float turned[4] = {0, std::sin(yaw / 2), 0, std::cos(yaw / 2)};
        void* params[3] = {go, at, turned};
        void* copy = nullptr;
        if (!invokeOk(r, m.instantiate, nullptr, params, &copy) || !copy) return "error Unity couldn't make a copy (it threw)";
        if (!activeSelf(r, m, copy)) {  // a prefab kept switched off: its copy on
            std::uint8_t on = 1;
            void* ap[1] = {&on};
            void* ignored = nullptr;
            invokeOk(r, m.setActive, copy, ap, &ignored);
        }
        return "ok\n" + node(r, m, copy);
    }
    if (what == "root") {
        // The object at the top of the one asked about (itself if it's at the top).
        if (!m.root) return "error this game's Unity can't say what an object is part of";
        void* t = nullptr;
        void* top = nullptr;
        void* topObject = nullptr;
        if (!invokeOk(r, m.transform, go, nullptr, &t) || !t || !invokeOk(r, m.root, t, nullptr, &top) || !top ||
            !invokeOk(r, m.ownerObject, top, nullptr, &topObject) || !topObject) {
            return "error Unity couldn't say what it's part of";
        }
        return "ok\n" + node(r, m, topObject);
    }
    if (what == "components") {
        if (!m.components || !m.component) return "error this game's Unity can't list an object's components";
        // GetComponentsInternal(typeof(Component), useSearchTypeAsArrayReturnType: false, recursive: false,
        // includeInactive: true, reverse: false, resultList: null)
        void* type = r.typeObject(m.component);
        std::uint8_t no = 0;
        std::uint8_t yes = 1;
        void* params[6] = {type, &no, &no, &yes, &no, nullptr};
        void* list = nullptr;
        if (!invokeOk(r, m.components, go, params, &list) || !list) return "error Unity couldn't list its components";
        std::string out = "ok\n";
        const std::size_t n = r.arrayLength(list);
        for (std::size_t i = 0; i < n && i < 256; ++i) {
            void* c = r.arrayItem(list, i);
            if (!c) continue;
            char address[32];
            std::snprintf(address, sizeof address, "%llX", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(c)));
            out += std::string("C\t") + address + "\t" + oneLine(r.className(r.classOf(c))) + "\n";
        }
        return out;
    }
    void* t = nullptr;
    if (!invokeOk(r, m.transform, go, nullptr, &t) || !t) return "error that object has no Transform";
    if (what == "children") {
        std::int32_t count = 0;
        intResult(r, m.childCount, t, &count);
        std::string out = "ok\n";
        for (std::int32_t i = 0; i < count; ++i) {
            if (i >= kMaxSceneNodes) {
                out += "+\t" + std::to_string(count - i) + "\n";
                break;
            }
            std::int32_t index = i;
            void* params[1] = {&index};
            void* childTransform = nullptr;
            if (!invokeOk(r, m.child, t, params, &childTransform) || !childTransform) continue;
            void* childObject = nullptr;
            if (!invokeOk(r, m.ownerObject, childTransform, nullptr, &childObject) || !childObject) continue;
            out += node(r, m, childObject);
        }
        return out;
    }
    if (what == "set" && request.size() == 4) {
        const std::string& field = request[2];
        const std::string& value = request[3];
        void* ignored = nullptr;
        if (field == "active") {
            if (value != "0" && value != "1") return "error active is 0 or 1";
            void* activeBoxed = nullptr;
            const bool was = invokeOk(r, m.activeSelf, go, nullptr, &activeBoxed) && activeBoxed &&
                             *static_cast<std::uint8_t*>(r.unbox(activeBoxed)) != 0;
            std::uint8_t on = value == "1" ? 1 : 0;
            void* params[1] = {&on};
            if (!invokeOk(r, m.setActive, go, params, &ignored)) return "error the game's code refused (it threw)";
            return std::string("ok ") + (was ? "1" : "0");
        }
        if (field == "position" || field == "scale") {
            void* getter = field == "position" ? m.position : m.scale;
            void* setter = field == "position" ? m.setPosition : m.setScale;
            if (!getter || !setter) return "error this game's Unity can't change the " + field;
            alignas(16) float v[4] = {};
            if (!readVector3(value, v)) return "error give the " + field + " as x,y,z";
            const std::string old = vector3(r, getter, t);
            void* params[1] = {v};
            if (!invokeOk(r, setter, t, params, &ignored)) return "error the game's code refused (it threw)";
            return "ok " + old;
        }
        return "error MMOD can change active, position or scale";
    }
    return "error unknown scene request: " + what;
}

}  // namespace call
