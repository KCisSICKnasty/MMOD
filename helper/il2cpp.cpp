// Unity IL2CPP games inside the game: the same requests and answers as mono.cpp, answered by the
// game's IL2CPP runtime (GameAssembly.dll's exported il2cpp_* API, which Unity keeps for its own
// use). IL2CPP has no JIT: every method's code was compiled ahead of time into GameAssembly.dll,
// and its address is the first field of the method's MethodInfo.
//
//   info                 -> "ok GameAssembly.dll <domain> il2cpp"
//   assemblies, types <image>, class <image> <token>, find <namespace>\t<name>[\t<image>],
//   describe <class>, jit <method>, method-at <address>, object-class <object>, call <method>...
//   (see mono.cpp; method-at adds "\t<other methods sharing the code>\t<1 once every method of every
//   assembly is indexed, so that count is complete; 2 if some couldn't be>"; in call, parameters
//   are written as MMOD shows them here: "(System.Int32)")
//
// In IL2CPP an object starts with its class (not a vtable), so the class description's "vtable"
// column is the class itself: that's what objects of the class begin with.

#include "il2cpp.hpp"

#include <windows.h>

#include "call.hpp"
#include "main_thread.hpp"

#include <algorithm>
#include <atomic>
#include <utility>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace il2cpp {
namespace {

using U32 = std::uint32_t;

struct Api {
    HMODULE module = nullptr;
    void* (*domain_get)() = nullptr;
    void* (*thread_attach)(void*) = nullptr;
    void (*thread_detach)(void*) = nullptr;
    void** (*domain_get_assemblies)(void*, std::size_t*) = nullptr;
    void* (*assembly_get_image)(void*) = nullptr;
    const char* (*image_get_name)(void*) = nullptr;
    const char* (*image_get_filename)(void*) = nullptr;
    std::size_t (*image_get_class_count)(void*) = nullptr;
    void* (*image_get_class)(void*, std::size_t) = nullptr;
    void* (*class_from_name)(void*, const char*, const char*) = nullptr;
    const char* (*class_get_name)(void*) = nullptr;
    const char* (*class_get_namespace)(void*) = nullptr;
    void* (*class_get_parent)(void*) = nullptr;
    void* (*class_get_image)(void*) = nullptr;
    void* (*class_get_declaring_type)(void*) = nullptr;
    U32 (*class_get_type_token)(void*) = nullptr;
    int (*class_get_flags)(void*) = nullptr;
    std::int32_t (*class_instance_size)(void*) = nullptr;
    bool (*class_is_valuetype)(void*) = nullptr;
    bool (*class_is_enum)(void*) = nullptr;
    bool (*class_is_generic)(void*) = nullptr;
    void* (*class_enum_basetype)(void*) = nullptr;
    void* (*class_get_fields)(void*, void**) = nullptr;
    void* (*class_get_methods)(void*, void**) = nullptr;
    void* (*class_get_static_field_data)(void*) = nullptr;
    void* (*class_from_type)(void*) = nullptr;
    const char* (*field_get_name)(void*) = nullptr;
    void* (*field_get_type)(void*) = nullptr;
    std::size_t (*field_get_offset)(void*) = nullptr;
    int (*field_get_flags)(void*) = nullptr;
    char* (*type_get_name)(void*) = nullptr;
    int (*type_get_type)(void*) = nullptr;
    const char* (*method_get_name)(void*) = nullptr;
    U32 (*method_get_param_count)(void*) = nullptr;
    void* (*method_get_param)(void*, U32) = nullptr;
    const char* (*method_get_param_name)(void*, U32) = nullptr;
    void* (*method_get_return_type)(void*) = nullptr;
    U32 (*method_get_flags)(void*, U32*) = nullptr;
    void* (*method_get_class)(void*) = nullptr;
    void (*free)(void*) = nullptr;
    // Calling C# methods (call).
    void* (*runtime_invoke)(void*, void*, void**, void**) = nullptr;
    void* (*string_new)(const char*) = nullptr;
    void* (*object_new)(void*) = nullptr;
    void* (*object_get_virtual_method)(void*, void*) = nullptr;
    bool (*class_is_subclass_of)(void*, void*, bool) = nullptr;
    void* (*class_get_type)(void*) = nullptr;
    void* (*type_get_object)(void*) = nullptr;
    std::uint32_t (*array_length)(void*) = nullptr;
};

constexpr int kTypeValueType = 0x11;
constexpr int kTypeVar = 0x13;
constexpr int kTypeGenericInstance = 0x15;
constexpr int kTypeMVar = 0x1E;
constexpr U32 kMethodAbstract = 0x400;

std::mutex g_lock;
Api g_api;
bool g_looked = false;
// Pointers the helper keeps are stored masked. An IL2CPP object starts with its class pointer, so
// a plain copy of one in the helper's own memory could pass for an object when MMOD searches the
// game's memory for objects of that class.
constexpr std::uintptr_t kMask = static_cast<std::uintptr_t>(0x5A5A5A5A5A5A5A5Aull);
inline std::uintptr_t masked(std::uintptr_t p) {
    return p ^ kMask;
}
class PointerSet {
public:
    void insert(std::uintptr_t p) { set_.insert(masked(p)); }
    std::size_t count(std::uintptr_t p) const { return set_.count(masked(p)); }
    std::vector<std::uintptr_t> values() const {
        std::vector<std::uintptr_t> out;
        out.reserve(set_.size());
        for (const auto v : set_) out.push_back(masked(v));
        return out;
    }

private:
    std::unordered_set<std::uintptr_t> set_;
};

PointerSet g_images;
PointerSet g_classes;
PointerSet g_methods;
std::unordered_map<std::uintptr_t, std::unordered_map<U32, std::uintptr_t>> g_byToken;  // image -> token -> class (masked)
// Methods by where their code starts, for method-at: the methods of classes MMOD has looked at,
// and (once, when that isn't enough) every method of the game's own assemblies.
std::unordered_map<std::uintptr_t, void*> g_starts;
// How many other methods share a start: the linker merges methods whose compiled code is
// identical (empty constructors, getters of the same offset in unrelated classes), so one piece
// of code can belong to many methods. g_starts keeps the first one seen.
std::unordered_map<std::uintptr_t, U32> g_sharedBy;
std::unordered_set<std::uintptr_t> g_indexed;
// Indexing the game's own code takes a while in a big game (tens of seconds), so it runs on a
// thread of its own: 0 = not started, 1 = running, 2 = done. Then every other assembly's methods
// (Unity's, .NET's), so how many methods share a piece of code is known for sure: g_allCode.
std::atomic<int> g_gameCode{0};
std::atomic<bool> g_allCode{false};
std::atomic<bool> g_allCodeFailed{false};  // some classes couldn't be gone through: the count can't be known
std::atomic<bool> g_stopIndexing{false};
HANDLE g_indexThread = nullptr;
thread_local void* t_thread = nullptr;

template <class F>
void look(HMODULE m, F& fn, const char* name) {
    fn = reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(m, name)));
}

bool load(std::string* error) {
    if (!g_looked) {
        g_looked = true;
        if (HMODULE m = GetModuleHandleA("GameAssembly.dll")) {
            g_api.module = m;
            look(m, g_api.domain_get, "il2cpp_domain_get");
            look(m, g_api.thread_attach, "il2cpp_thread_attach");
            look(m, g_api.thread_detach, "il2cpp_thread_detach");
            look(m, g_api.domain_get_assemblies, "il2cpp_domain_get_assemblies");
            look(m, g_api.assembly_get_image, "il2cpp_assembly_get_image");
            look(m, g_api.image_get_name, "il2cpp_image_get_name");
            look(m, g_api.image_get_filename, "il2cpp_image_get_filename");
            look(m, g_api.image_get_class_count, "il2cpp_image_get_class_count");
            look(m, g_api.image_get_class, "il2cpp_image_get_class");
            look(m, g_api.class_from_name, "il2cpp_class_from_name");
            look(m, g_api.class_get_name, "il2cpp_class_get_name");
            look(m, g_api.class_get_namespace, "il2cpp_class_get_namespace");
            look(m, g_api.class_get_parent, "il2cpp_class_get_parent");
            look(m, g_api.class_get_image, "il2cpp_class_get_image");
            look(m, g_api.class_get_declaring_type, "il2cpp_class_get_declaring_type");
            look(m, g_api.class_get_type_token, "il2cpp_class_get_type_token");
            look(m, g_api.class_get_flags, "il2cpp_class_get_flags");
            look(m, g_api.class_instance_size, "il2cpp_class_instance_size");
            look(m, g_api.class_is_valuetype, "il2cpp_class_is_valuetype");
            look(m, g_api.class_is_enum, "il2cpp_class_is_enum");
            look(m, g_api.class_is_generic, "il2cpp_class_is_generic");
            look(m, g_api.class_enum_basetype, "il2cpp_class_enum_basetype");
            look(m, g_api.class_get_fields, "il2cpp_class_get_fields");
            look(m, g_api.class_get_methods, "il2cpp_class_get_methods");
            look(m, g_api.class_get_static_field_data, "il2cpp_class_get_static_field_data");
            look(m, g_api.class_from_type, "il2cpp_class_from_type");
            look(m, g_api.field_get_name, "il2cpp_field_get_name");
            look(m, g_api.field_get_type, "il2cpp_field_get_type");
            look(m, g_api.field_get_offset, "il2cpp_field_get_offset");
            look(m, g_api.field_get_flags, "il2cpp_field_get_flags");
            look(m, g_api.type_get_name, "il2cpp_type_get_name");
            look(m, g_api.type_get_type, "il2cpp_type_get_type");
            look(m, g_api.method_get_name, "il2cpp_method_get_name");
            look(m, g_api.method_get_param_count, "il2cpp_method_get_param_count");
            look(m, g_api.method_get_param, "il2cpp_method_get_param");
            look(m, g_api.method_get_param_name, "il2cpp_method_get_param_name");
            look(m, g_api.method_get_return_type, "il2cpp_method_get_return_type");
            look(m, g_api.method_get_flags, "il2cpp_method_get_flags");
            look(m, g_api.method_get_class, "il2cpp_method_get_class");
            look(m, g_api.free, "il2cpp_free");
            look(m, g_api.runtime_invoke, "il2cpp_runtime_invoke");
            look(m, g_api.string_new, "il2cpp_string_new");
            look(m, g_api.object_new, "il2cpp_object_new");
            look(m, g_api.object_get_virtual_method, "il2cpp_object_get_virtual_method");
            look(m, g_api.class_is_subclass_of, "il2cpp_class_is_subclass_of");
            look(m, g_api.class_get_type, "il2cpp_class_get_type");
            look(m, g_api.type_get_object, "il2cpp_type_get_object");
            look(m, g_api.array_length, "il2cpp_array_length");
        }
    }
    if (!g_api.module) {
        *error = "there's no IL2CPP runtime in this game";
        return false;
    }
    const void* required[] = {g_api.domain_get, g_api.thread_attach, g_api.thread_detach, g_api.domain_get_assemblies,
                              g_api.assembly_get_image, g_api.image_get_name, g_api.image_get_class_count,
                              g_api.image_get_class, g_api.class_get_name, g_api.class_get_namespace,
                              g_api.class_get_parent, g_api.class_get_image, g_api.class_get_type_token,
                              g_api.class_get_fields, g_api.class_get_methods, g_api.field_get_name,
                              g_api.field_get_type, g_api.field_get_offset, g_api.field_get_flags, g_api.type_get_name,
                              g_api.type_get_type, g_api.method_get_name, g_api.free};
    for (const void* f : required) {
        if (!f) {
            *error = "GameAssembly.dll doesn't export the IL2CPP functions MMOD needs";
            return false;
        }
    }
    if (!g_api.domain_get()) {
        *error = "IL2CPP hasn't started in this game yet";
        return false;
    }
    if (!t_thread) t_thread = g_api.thread_attach(g_api.domain_get());
    return true;
}

std::string hex(std::uint64_t v) {
    char text[24];
    std::snprintf(text, sizeof(text), "%llX", static_cast<unsigned long long>(v));
    return text;
}
std::string hex(const void* p) {
    return hex(reinterpret_cast<std::uintptr_t>(p));
}
std::string clean(const char* text) {
    std::string s = text ? text : "";
    for (char& c : s) {
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    }
    return s;
}
std::string owned(char* text) {
    std::string s = clean(text);
    if (text) g_api.free(text);
    return s;
}
bool parse(const std::string& text, std::uintptr_t* value) {
    if (text.empty()) return false;
    char* end = nullptr;
    *value = static_cast<std::uintptr_t>(std::strtoull(text.c_str(), &end, 16));
    return end && *end == '\0';
}
std::vector<std::string> split(const std::string& text) {
    std::vector<std::string> parts;
    std::size_t at = 0;
    while (at <= text.size()) {
        const auto tab = text.find('\t', at);
        parts.push_back(text.substr(at, tab == std::string::npos ? std::string::npos : tab - at));
        if (tab == std::string::npos) break;
        at = tab + 1;
    }
    return parts;
}
bool readable(const void* p, std::size_t size) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    return reinterpret_cast<const char*>(p) + size <= reinterpret_cast<const char*>(mbi.BaseAddress) + mbi.RegionSize;
}

std::vector<void*> images() {
    std::size_t count = 0;
    void** assemblies = g_api.domain_get_assemblies(g_api.domain_get(), &count);
    std::vector<void*> list;
    for (std::size_t i = 0; assemblies && i < count; ++i) {
        if (void* image = g_api.assembly_get_image(assemblies[i])) {
            list.push_back(image);
            g_images.insert(reinterpret_cast<std::uintptr_t>(image));
        }
    }
    return list;
}
bool knownImage(std::uintptr_t image) {
    if (g_images.count(image)) return true;
    images();
    return g_images.count(image) != 0;
}

std::string typeName(void* type) {
    return type ? owned(g_api.type_get_name(type)) : "?";
}

int typeCode(void* type, void** klassOut) {
    *klassOut = nullptr;
    int code = g_api.type_get_type(type);
    // A generic parameter (T) has no class of its own.
    if (code == kTypeVar || code == kTypeMVar || !g_api.class_from_type) return code;
    void* klass = g_api.class_from_type(type);
    if (code == kTypeValueType && klass && g_api.class_is_enum && g_api.class_is_enum(klass) && g_api.class_enum_basetype) {
        if (void* base = g_api.class_enum_basetype(klass)) code = g_api.type_get_type(base);
    }
    *klassOut = klass;
    return code;
}

void* methodCode(void* method) {
    // MethodInfo starts with methodPointer (the compiled code), in every IL2CPP version.
    if (!readable(method, sizeof(void*))) return nullptr;
    return *static_cast<void**>(method);
}

std::string describe(void* klass) {
    g_classes.insert(reinterpret_cast<std::uintptr_t>(klass));
    void* image = g_api.class_get_image(klass);
    if (image) g_images.insert(reinterpret_cast<std::uintptr_t>(image));
    void* parent = g_api.class_get_parent(klass);
    if (parent) g_classes.insert(reinterpret_cast<std::uintptr_t>(parent));
    void* outer = g_api.class_get_declaring_type ? g_api.class_get_declaring_type(klass) : nullptr;
    if (outer) g_classes.insert(reinterpret_cast<std::uintptr_t>(outer));
    const bool open = g_api.class_is_generic && g_api.class_is_generic(klass);
    // Static fields: their memory once the class is set up (null before).
    void* statics = !open && g_api.class_get_static_field_data ? g_api.class_get_static_field_data(klass) : nullptr;
    std::string out = "ok\nC\t" + hex(klass) + "\t" + hex(image) + "\t" + hex(g_api.class_get_type_token(klass)) + "\t" +
                      clean(g_api.class_get_namespace(klass)) + "\t" + clean(g_api.class_get_name(klass)) + "\t" +
                      hex(outer) + "\t" + hex(parent) + "\t" +
                      hex(static_cast<U32>(g_api.class_instance_size ? g_api.class_instance_size(klass) : 0)) + "\t" +
                      (g_api.class_is_valuetype && g_api.class_is_valuetype(klass) ? "1" : "0") + "\t" +
                      (open ? std::string("0") : hex(klass)) + "\t" + hex(statics) + "\t" +
                      clean(image ? g_api.image_get_name(image) : "") + "\n";
    void* iter = nullptr;
    while (void* field = g_api.class_get_fields(klass, &iter)) {
        void* type = g_api.field_get_type(field);
        void* fieldClass = nullptr;
        const int code = type ? typeCode(type, &fieldClass) : 0;
        if (fieldClass) g_classes.insert(reinterpret_cast<std::uintptr_t>(fieldClass));
        const std::size_t offset = g_api.field_get_offset(field);
        out += "F\t" + clean(g_api.field_get_name(field)) + "\t" + typeName(type) + "\t" + hex(static_cast<U32>(code)) +
               "\t" + hex(static_cast<U32>(offset)) + "\t" + hex(static_cast<U32>(g_api.field_get_flags(field))) + "\t" +
               hex(fieldClass) + "\n";
    }
    iter = nullptr;
    while (void* method = g_api.class_get_methods(klass, &iter)) {
        g_methods.insert(reinterpret_cast<std::uintptr_t>(method));
        U32 implementation = 0;
        const U32 flags = g_api.method_get_flags ? g_api.method_get_flags(method, &implementation) : 0;
        const U32 count = g_api.method_get_param_count ? g_api.method_get_param_count(method) : 0;
        std::string params;
        std::string names;
        for (U32 i = 0; i < count && g_api.method_get_param; ++i) {
            params += (i ? "," : "") + typeName(g_api.method_get_param(method, i));
            names += (i ? "," : "") + clean(g_api.method_get_param_name ? g_api.method_get_param_name(method, i) : "");
        }
        out += "M\t" + hex(method) + "\t" + clean(g_api.method_get_name(method)) + "\t" + params + "\t" + hex(flags) +
               "\t" + hex(count) + "\t" +
               (g_api.method_get_return_type ? typeName(g_api.method_get_return_type(method)) : "") + "\t" + names + "\n";
    }
    return out;
}

std::string types(void* image) {
    const std::size_t count = g_api.image_get_class_count(image);
    auto& byToken = g_byToken[reinterpret_cast<std::uintptr_t>(image)];
    std::string out = "ok\n";
    for (std::size_t i = 0; i < count; ++i) {
        void* klass = g_api.image_get_class(image, i);
        if (!klass) continue;
        const U32 token = g_api.class_get_type_token(klass);
        const std::string name = clean(g_api.class_get_name(klass));
        if (name == "<Module>") continue;
        byToken[token] = masked(reinterpret_cast<std::uintptr_t>(klass));
        void* outer = g_api.class_get_declaring_type ? g_api.class_get_declaring_type(klass) : nullptr;
        out += hex(token) + "\t" + clean(g_api.class_get_namespace(klass)) + "\t" + name + "\t" +
               hex(outer ? g_api.class_get_type_token(outer) : 0) + "\t" +
               hex(static_cast<U32>(g_api.class_get_flags ? g_api.class_get_flags(klass) : 0)) + "\n";
    }
    return out;
}

void addStart(std::uintptr_t code, void* method) {
    const auto [it, fresh] = g_starts.emplace(code, method);
    if (!fresh && it->second != method) ++g_sharedBy[code];
}

void indexMethod(void* method) {
    const auto key = reinterpret_cast<std::uintptr_t>(method);
    if (!g_indexed.insert(key).second) return;
    if (void* code = methodCode(method)) addStart(reinterpret_cast<std::uintptr_t>(code), method);
}

void indexKnownMethods() {
    for (const auto m : g_methods.values()) indexMethod(reinterpret_cast<void*>(m));
}

// Every method of the classes of the assemblies `own` picks (the game's own, Assembly-CSharp*.dll,
// or the others), added to the index. It doesn't hold g_lock while it asks IL2CPP (the runtime's
// own locks keep that safe), only to add what it found. False if it was stopped; `failed` counts
// classes whose methods couldn't be listed (what was found is kept).
bool indexImages(bool own, int* failed) {
    std::vector<std::uintptr_t> classes;  // masked
    {
        std::lock_guard lock(g_lock);
        for (void* image : images()) {
            if ((std::strncmp(g_api.image_get_name(image), "Assembly-CSharp", 15) == 0) != own) continue;
            const std::size_t count = g_api.image_get_class_count(image);
            for (std::size_t i = 0; i < count; ++i) {
                if (void* klass = g_api.image_get_class(image, i)) classes.push_back(masked(reinterpret_cast<std::uintptr_t>(klass)));
            }
        }
    }
    std::vector<std::pair<std::uintptr_t, void*>> found;
    for (const std::uintptr_t hidden : classes) {
        if (g_stopIndexing) break;
        try {
            void* klass = reinterpret_cast<void*>(masked(hidden));
            if (g_api.class_is_generic && g_api.class_is_generic(klass)) continue;
            void* iter = nullptr;
            while (void* method = g_api.class_get_methods(klass, &iter)) {
                if (void* code = methodCode(method)) found.emplace_back(reinterpret_cast<std::uintptr_t>(code), method);
            }
        } catch (...) {
            ++*failed;
        }
    }
    std::lock_guard lock(g_lock);
    for (const auto& [code, method] : found) {
        g_methods.insert(reinterpret_cast<std::uintptr_t>(method));
        if (g_indexed.insert(reinterpret_cast<std::uintptr_t>(method)).second) addStart(code, method);
    }
    return !g_stopIndexing;
}

// The game's own methods first (method-at finds them as soon as they're in), then every other
// assembly's (so shared code is counted in full), on a thread of its own.
DWORD WINAPI indexGameCode(void*) {
    void* thread = g_api.thread_attach(g_api.domain_get());
    int failed = 0;
    if (indexImages(true, &failed)) {
        g_gameCode = 2;  // what was found is used even if some classes failed
        if (indexImages(false, &failed)) {
            if (failed == 0) g_allCode = true;
            else g_allCodeFailed = true;
        }
    }
    g_api.thread_detach(thread);
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&indexGameCode), &self);
    FreeLibraryAndExitThread(self, 0);  // the reference taken when it started
}

void startIndexingGameCode() {
    int expected = 0;
    if (!g_gameCode.compare_exchange_strong(expected, 1)) return;
    HMODULE self = nullptr;  // the thread's own reference to the helper
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&indexGameCode), &self);
    g_indexThread = CreateThread(nullptr, 0, indexGameCode, nullptr, 0, nullptr);
    if (!g_indexThread) {
        FreeLibrary(self);
        g_gameCode = 2;
    }
}

// The function `address` is in, from the module's unwind tables (exact, and instant): its start
// and size. {0, 0} for code without an entry (small leaf functions).
std::pair<std::uintptr_t, std::uintptr_t> functionAt(std::uintptr_t address) {
#ifndef _WIN64
    (void)address;  // 32-bit code has no unwind tables
    return {0, 0};
#else
    DWORD64 base = 0;
    PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(address, &base, nullptr);
    if (!f) return {0, 0};
    // A piece of a function split by the compiler points back to the main part.
    for (int i = 0; i < 32; ++i) {
        const auto* info = reinterpret_cast<const BYTE*>(base + f->UnwindData);
        if (!((info[0] >> 3) & UNW_FLAG_CHAININFO)) break;
        const BYTE codes = info[2];
        f = reinterpret_cast<PRUNTIME_FUNCTION>(const_cast<BYTE*>(info) + 4 + ((codes + 1) & ~1) * 2);
    }
    return {base + f->BeginAddress, f->EndAddress - f->BeginAddress};
#endif
}

// The known method whose code contains `address`, with its start and size.
void* findMethod(std::uintptr_t address, std::uintptr_t* start, std::uintptr_t* size) {
    const auto [begin, length] = functionAt(address);
    if (begin) {
        const auto it = g_starts.find(begin);
        if (it == g_starts.end()) return nullptr;
        *start = begin;
        *size = length;
        return it->second;
    }
    // No unwind entry: a small leaf function, so its start is close by. (32-bit games have no
    // unwind tables at all: the nearest method start before it, and up to the next one.)
#ifdef _WIN64
    constexpr std::uintptr_t kReach = 0x80;
#else
    constexpr std::uintptr_t kReach = 0x100000;
#endif
    void* best = nullptr;
    for (const auto& [code, method] : g_starts) {
        if (code <= address && address - code < kReach && (!best || code > *start)) {
            best = method;
            *start = code;
        }
    }
    *size = best ? address - *start + 1 : 0;
#ifndef _WIN64
    if (best) {
        std::uintptr_t next = 0;
        for (const auto& entry : g_starts) {
            if (entry.first > *start && (!next || entry.first < next)) next = entry.first;
        }
        if (next) *size = next - *start;
    }
#endif
    return best;
}

// ---- call: running a C# method on the game's main thread (see call.hpp) ----------------------

constexpr int kTypeVoid = 0x01;
constexpr U32 kMethodStatic = 0x10;
constexpr U32 kFieldStatic = 0x10;

// IL2CPP's functions for call::run (on the main thread: nothing here touches the shared sets).
class Il2CppCalls final : public call::Runtime {
public:
    void* toString = nullptr;  // System.Object:ToString, found beforehand

    std::vector<call::Param> params(void* method) override {
        std::vector<call::Param> out;
        const U32 count = g_api.method_get_param_count(method);
        for (U32 i = 0; i < count; ++i) {
            void* type = g_api.method_get_param(method, i);
            call::Param p;
            p.code = plainTypeCode(type, &p.klass);
            p.type = typeName(type);
            out.push_back(std::move(p));
        }
        return out;
    }
    bool returnsVoid(void* method) override {
        void* returns = g_api.method_get_return_type(method);
        return !returns || g_api.type_get_type(returns) == kTypeVoid;
    }
    void* invoke(void* method, void* self, void** params, void** exception) override {
        return g_api.runtime_invoke(method, self, params, exception);
    }
    void* newString(const std::string& text) override { return g_api.string_new(text.c_str()); }
    std::string toText(void* object, bool* threw) override {
        *threw = true;
        if (!toString) return {};
        void* method = g_api.object_get_virtual_method ? g_api.object_get_virtual_method(object, toString) : toString;
        // A boxed struct (an int, a float, a Vector3 a method returned): IL2CPP calls a struct's own
        // methods with its data, which comes after the box's header (class, monitor), not the box.
        // (Methods it inherits, from System.ValueType or System.Object, take the box.)
        if (!method) method = toString;
        void* owner = g_api.method_get_class ? g_api.method_get_class(method) : nullptr;
        void* self = object;
        if (owner && g_api.class_is_valuetype && g_api.class_is_valuetype(owner)) {
            self = static_cast<char*>(object) + 2 * sizeof(void*);
        }
        void* exception = nullptr;
        void* string = g_api.runtime_invoke(method ? method : toString, self, nullptr, &exception);
        if (exception || !string) return {};
        *threw = false;
        return stringText(string);
    }
    std::string stringText(void* string) override {
        // System.String: {class, monitor, int32 length, UTF-16 characters}.
        const auto* base = static_cast<const char*>(string);
        constexpr std::size_t kLength = 2 * sizeof(void*);  // after the header (0x10; 8 in 32-bit games)
        if (!readable(base, kLength + 4)) return {};
        const std::int32_t length = *reinterpret_cast<const std::int32_t*>(base + kLength);
        if (length <= 0 || length > (1 << 20) || !readable(base + kLength + 4, static_cast<std::size_t>(length) * 2)) return {};
        const auto* chars = reinterpret_cast<const wchar_t*>(base + kLength + 4);
        const int n = WideCharToMultiByte(CP_UTF8, 0, chars, length, nullptr, 0, nullptr, nullptr);
        std::string out(static_cast<std::size_t>(n), '\0');
        WideCharToMultiByte(CP_UTF8, 0, chars, length, out.data(), n, nullptr, nullptr);
        return out;
    }
    void* classOf(void* object) override { return *static_cast<void**>(object); }  // an object starts with its class
    bool isSubclass(void* klass, void* parent) override { return g_api.class_is_subclass_of(klass, parent, true); }
    bool isValueType(void* klass) override { return g_api.class_is_valuetype && g_api.class_is_valuetype(klass); }
    std::string className(void* klass) override { return clean(g_api.class_get_name(klass)); }
    bool structFields(void* klass, std::vector<std::pair<int, std::size_t>>* fields) override {
        // A number, bool or enum itself (a boxed one): its value is all there is.
        void* own = nullptr;
        if (const int code = plainTypeCode(g_api.class_get_type(klass), &own); code >= 0x02 && code <= 0x0D) {
            fields->emplace_back(code, 0);
            return true;
        }
        void* iter = nullptr;
        while (void* field = g_api.class_get_fields(klass, &iter)) {
            if (g_api.field_get_flags(field) & kFieldStatic) continue;
            void* fieldClass = nullptr;
            const int code = plainTypeCode(g_api.field_get_type(field), &fieldClass);
            fields->emplace_back(code, g_api.field_get_offset(field) - 2 * sizeof(void*));  // offsets count the object header
        }
        return true;
    }
    void* typeObject(void* klass) override { return g_api.type_get_object(g_api.class_get_type(klass)); }
    void* newObject(void* klass) override { return g_api.object_new ? g_api.object_new(klass) : nullptr; }
    std::size_t arrayLength(void* array) override { return g_api.array_length(array); }
    void* arrayItem(void* array, std::size_t index) override {
        // An array: {class, monitor, bounds, length, items...}.
        return *reinterpret_cast<void**>(static_cast<char*>(array) + 4 * sizeof(void*) + index * sizeof(void*));
    }
    void* virtualMethod(void* object, void* method) override {
        void* own = g_api.object_get_virtual_method ? g_api.object_get_virtual_method(object, method) : nullptr;
        return own ? own : method;
    }
    void* unbox(void* boxed) override { return static_cast<char*>(boxed) + 2 * sizeof(void*); }  // after the header
    void* classByName(const std::string& ns, const std::string& name) override {
        for (void* image : images()) {
            if (void* klass = g_api.class_from_name(image, ns.c_str(), name.c_str())) return klass;
        }
        return nullptr;
    }

    // typeCode() without remembering anything.
    static int plainTypeCode(void* type, void** klassOut) {
        *klassOut = nullptr;
        int code = g_api.type_get_type(type);
        if (code == kTypeVar || code == kTypeMVar) return code;
        void* klass = g_api.class_from_type(type);
        if (code == kTypeValueType && klass && g_api.class_is_enum && g_api.class_is_enum(klass) && g_api.class_enum_basetype) {
            if (void* base = g_api.class_enum_basetype(klass)) code = g_api.type_get_type(base);
        }
        *klassOut = klass;
        return code;
    }
};

struct Call {
    void* method = nullptr;
    void* klass = nullptr;  // the method's class
    std::string self;       // the object to call it on ("" for static methods)
    std::vector<std::string> arguments;
    Il2CppCalls runtime;
    std::string reply;
};

void* classNamed(const std::string& ns, const std::string& name) {
    for (void* image : images()) {
        if (void* klass = g_api.class_from_name(image, ns.c_str(), name.c_str())) return klass;
    }
    return nullptr;
}

// A method by "Namespace.Class:Method[(parameters)]" taking `arguments` (when its parameters
// aren't given), with its parameters written as describe() shows them: "(System.Int32,Game.Item)".
void* methodNamed(const std::string& text, std::size_t arguments, std::string* error) {
    call::MethodText m;
    if (!call::parse_method(text, &m, error)) return nullptr;
    void* klass = classNamed(m.ns, m.klass);
    if (!klass) {
        *error = "no class " + text.substr(0, text.find(':'));
        return nullptr;
    }
    std::vector<void*> found;
    std::string seen;
    void* iter = nullptr;
    while (void* method = g_api.class_get_methods(klass, &iter)) {
        if (clean(g_api.method_get_name(method)) != m.method) continue;
        const U32 count = g_api.method_get_param_count(method);
        std::string desc = "(";
        for (U32 i = 0; i < count; ++i) desc += (i ? "," : "") + typeName(g_api.method_get_param(method, i));
        desc += ")";
        seen += (seen.empty() ? "" : ", ") + m.method + desc;
        if (!m.parameters.empty() ? desc == m.parameters : count == arguments) found.push_back(method);
    }
    if (found.size() == 1) return found.front();
    if (seen.empty()) {
        *error = "no method " + m.method + " in " + text.substr(0, text.find(':'));
    } else if (found.empty()) {
        *error = "no " + m.method + " takes " +
                 (m.parameters.empty() ? std::to_string(arguments) + " argument(s)" : m.parameters) + " (there's " + seen + ")";
    } else {
        *error = "there are several: " + seen + "; add the parameters, e.g. " + m.method + "(...)";
    }
    return nullptr;
}

void callOnMainThread(void* context) {
    auto* c = static_cast<Call*>(context);
    try {
        c->reply = call::run(c->runtime, c->method, c->klass, c->self, c->arguments);
    } catch (...) {
        // /EHa: a crash inside the game's code (or the runtime's) lands here; the game goes on.
        c->reply = "error the call crashed inside the game (MMOD caught it; the game goes on). Usually the object it "
                   "ran on, or one passed to it, is gone (destroyed or freed): find a live one with mono_find_objects";
    }
}

// "call <method>\t<argument>..." (or "call-on <object>\t<method>\t<argument>..."): checked and
// found here (under the lock), run on the main thread.
std::string prepare(std::vector<std::string> args, Call* c, bool on) {
    if (on) {
        if (args.empty() || args[0].empty()) return "error call-on needs the object to call the method on";
        c->self = args[0];
        args.erase(args.begin());
    }
    if (args.empty() || args[0].empty()) return "error call needs a method";
    const void* needed[] = {g_api.runtime_invoke, g_api.string_new, g_api.class_is_subclass_of, g_api.class_get_type,
                            g_api.type_get_object, g_api.array_length, g_api.class_from_name, g_api.class_from_type,
                            g_api.method_get_param_count, g_api.method_get_param, g_api.method_get_return_type,
                            g_api.method_get_flags};
    for (const void* f : needed) {
        if (!f) return "error GameAssembly.dll can't call methods";
    }
    c->arguments.assign(args.begin() + 1, args.end());
    if (c->arguments.size() > call::kMaxArguments) return "error too many arguments";
    std::string error;
    c->method = methodNamed(args[0], c->arguments.size(), &error);
    if (!c->method) return "error " + error;
    U32 implementation = 0;
    const bool isStatic = (g_api.method_get_flags(c->method, &implementation) & kMethodStatic) != 0;
    if (!on && !isStatic) return "error " + args[0] + " belongs to an object: say which one to call it on";
    if (on && isStatic) return "error " + args[0] + " is static: it isn't called on an object";
    c->klass = g_api.method_get_class ? g_api.method_get_class(c->method) : nullptr;

    if (!methodCode(c->method)) return "error the game has no compiled code for that method (it was left out of the build)";
    if (classNamed("System", "Object")) {
        std::string why;
        c->runtime.toString = methodNamed("System.Object:ToString", 0, &why);
    }
    c->runtime.systemType = classNamed("System", "Type");
    c->runtime.unityObject = classNamed("UnityEngine", "Object");
    if (c->runtime.unityObject) {
        std::string why;
        c->runtime.findAll = methodNamed("UnityEngine.Resources:FindObjectsOfTypeAll", 1, &why);
        c->runtime.getName = methodNamed("UnityEngine.Object:get_name", 0, &why);
        c->runtime.gameObjectClass = classNamed("UnityEngine", "GameObject");
        c->runtime.componentClass = classNamed("UnityEngine", "Component");
        c->runtime.activeInHierarchy = methodNamed("UnityEngine.GameObject:get_activeInHierarchy", 0, &why);
        c->runtime.gameObjectOf = methodNamed("UnityEngine.Component:get_gameObject", 0, &why);
    }
    return "";
}

struct SceneRequest {
    call::SceneMethods methods;
    std::vector<std::string> request;
    Il2CppCalls runtime;
    std::string reply;
};

void sceneOnMainThread(void* context) {
    auto* s = static_cast<SceneRequest*>(context);
    s->reply = call::scene(s->runtime, s->methods, s->request);
}

// The scene view's Unity methods (checked to have compiled code: IL2CPP builds leave out unused ones).
void findSceneMethods(call::SceneMethods* m, Il2CppCalls* runtime) {
    std::string why;
    auto need = [&](const char* text, std::size_t arguments, bool optional = false) -> void* {
        void* method = methodNamed(text, arguments, &why);
        if (method && !methodCode(method)) method = nullptr;
        if (!method && !optional && m->missing.empty()) m->missing = text;
        return method;
    };
    m->gameObject = classNamed("UnityEngine", "GameObject");
    if (!m->gameObject) m->missing = "UnityEngine.GameObject";
    m->sceneCount = need("UnityEngine.SceneManagement.SceneManager:get_sceneCount", 0);
    m->sceneAt = need("UnityEngine.SceneManagement.SceneManager:GetSceneAt", 1);
    m->sceneName = need("UnityEngine.SceneManagement.Scene:get_name", 0);
    m->sceneRoots = need("UnityEngine.SceneManagement.Scene:GetRootGameObjects()", 0);
    m->fromId = need("UnityEngine.Object:FindObjectFromInstanceID", 1);
    m->instanceId = need("UnityEngine.Object:GetInstanceID", 0);
    m->transform = need("UnityEngine.GameObject:get_transform", 0);
    m->childCount = need("UnityEngine.Transform:get_childCount", 0);
    m->child = need("UnityEngine.Transform:GetChild", 1);
    m->ownerObject = need("UnityEngine.Component:get_gameObject", 0);
    m->activeSelf = need("UnityEngine.GameObject:get_activeSelf", 0);
    m->setActive = need("UnityEngine.GameObject:SetActive", 1);
    m->position = need("UnityEngine.Transform:get_position", 0);
    m->setPosition = need("UnityEngine.Transform:set_position", 1);
    m->scale = need("UnityEngine.Transform:get_localScale", 0, true);
    m->setScale = need("UnityEngine.Transform:set_localScale", 1, true);
    m->component = classNamed("UnityEngine", "Component");
    m->components = need("UnityEngine.GameObject:GetComponentsInternal", 6, true);
    m->newGameObject = need("UnityEngine.GameObject:.ctor", 1, true);
    m->addComponent = need("UnityEngine.GameObject:AddComponent", 1, true);
    m->camera = classNamed("UnityEngine", "Camera");
    m->renderTexture = classNamed("UnityEngine", "RenderTexture");
    m->newRenderTexture = need("UnityEngine.RenderTexture:.ctor", 3, true);
    m->setTargetTexture = need("UnityEngine.Camera:set_targetTexture", 1, true);
    m->setFieldOfView = need("UnityEngine.Camera:set_fieldOfView", 1, true);
    m->setNearClip = need("UnityEngine.Camera:set_nearClipPlane", 1, true);
    m->setFarClip = need("UnityEngine.Camera:set_farClipPlane", 1, true);
    m->setRotation = need("UnityEngine.Transform:set_rotation", 1, true);
    m->destroy = need("UnityEngine.Object:Destroy", 1, true);
    m->withTag = need("UnityEngine.GameObject:FindGameObjectsWithTag", 1, true);
    m->mainCamera = need("UnityEngine.Camera:get_main", 0, true);
    m->render = need("UnityEngine.Camera:Render", 0, true);
    m->copyFrom = need("UnityEngine.Camera:CopyFrom", 1, true);
    m->raycast = need("UnityEngine.Physics:Raycast", 6, true);
    m->root = need("UnityEngine.Transform:get_root", 0, true);
    m->getFog = need("UnityEngine.RenderSettings:get_fog", 0, true);
    m->setFog = need("UnityEngine.RenderSettings:set_fog", 1, true);
    m->getSun = need("UnityEngine.RenderSettings:get_sun", 0, true);
    m->lightIntensity = need("UnityEngine.Light:get_intensity", 0, true);
    m->setLightIntensity = need("UnityEngine.Light:set_intensity", 1, true);
    m->lightShadows = need("UnityEngine.Light:get_shadows", 0, true);
    m->setLightShadows = need("UnityEngine.Light:set_shadows", 1, true);
    m->lightColour = need("UnityEngine.Light:get_color", 0, true);
    m->setLightColour = need("UnityEngine.Light:set_color", 1, true);
    m->ambientLight = need("UnityEngine.RenderSettings:get_ambientLight", 0, true);
    m->setAmbientLight = need("UnityEngine.RenderSettings:set_ambientLight", 1, true);
    m->setEnabled = need("UnityEngine.Behaviour:set_enabled", 1, true);
    m->rotation = need("UnityEngine.Transform:get_rotation", 0, true);
    m->depth = need("UnityEngine.Camera:get_depth", 0, true);
    m->setDepth = need("UnityEngine.Camera:set_depth", 1, true);
    m->allCameras = need("UnityEngine.Camera:get_allCameras", 0, true);
    m->targetTexture = need("UnityEngine.Camera:get_targetTexture", 0, true);
    m->cullingMask = need("UnityEngine.Camera:get_cullingMask", 0, true);
    m->fieldOfView = need("UnityEngine.Camera:get_fieldOfView", 0, true);
    m->instantiate = need("UnityEngine.Object:Instantiate(UnityEngine.Object,UnityEngine.Vector3,UnityEngine.Quaternion)", 3, true);
    m->findAllObjects = need("UnityEngine.Resources:FindObjectsOfTypeAll", 1, true);
    m->objectScene = need("UnityEngine.GameObject:get_scene", 0, true);
    m->hideFlags = need("UnityEngine.Object:get_hideFlags", 0, true);
    m->resourcesLoad = need("UnityEngine.Resources:Load(System.String,System.Type)", 2, true);
    m->timeScale = need("UnityEngine.Time:get_timeScale", 0, true);
    m->setTimeScale = need("UnityEngine.Time:set_timeScale", 1, true);
    runtime->getName = need("UnityEngine.Object:get_name", 0);
}

std::string answerLocked(const std::string& request) {
    std::string error;
    if (!load(&error)) return "error " + error;
    const auto space = request.find(' ');
    const std::string command = request.substr(0, space);
    const std::vector<std::string> args = space == std::string::npos ? std::vector<std::string>{} : split(request.substr(space + 1));
    std::uintptr_t a = 0;
    std::uintptr_t b = 0;

    if (command == "info") return "ok GameAssembly.dll " + hex(g_api.domain_get()) + " il2cpp";
    if (command == "assemblies") {
        std::string out = "ok\n";
        for (void* image : images()) {
            out += hex(image) + "\t" + clean(g_api.image_get_name(image)) + "\t" +
                   clean(g_api.image_get_filename ? g_api.image_get_filename(image) : "") + "\n";
        }
        return out;
    }
    if (command == "types") {
        if (args.size() != 1 || !parse(args[0], &a) || !knownImage(a)) return "error unknown assembly image";
        return types(reinterpret_cast<void*>(a));
    }
    if (command == "class") {
        if (args.size() != 2 || !parse(args[0], &a) || !knownImage(a)) return "error unknown assembly image";
        if (!parse(args[1], &b)) return "error that isn't a type token";
        auto& byToken = g_byToken[a];
        if (byToken.empty()) types(reinterpret_cast<void*>(a));
        const auto it = byToken.find(static_cast<U32>(b));
        if (it == byToken.end()) return "error no such type";
        return describe(reinterpret_cast<void*>(masked(it->second)));
    }
    if (command == "find") {
        if (args.size() < 2 || !g_api.class_from_name) return "error find needs a namespace and a name";
        std::vector<void*> where;
        if (args.size() >= 3) {
            if (!parse(args[2], &a) || !knownImage(a)) return "error unknown assembly image";
            where.push_back(reinterpret_cast<void*>(a));
        } else {
            where = images();
        }
        for (void* image : where) {
            if (void* klass = g_api.class_from_name(image, args[0].c_str(), args[1].c_str())) return describe(klass);
        }
        return "error no class " + (args[0].empty() ? args[1] : args[0] + "." + args[1]);
    }
    if (command == "describe") {
        if (args.size() != 1 || !parse(args[0], &a) || !g_classes.count(a)) return "error unknown class";
        return describe(reinterpret_cast<void*>(a));
    }
    if (command == "jit") {
        if (args.size() != 1 || !parse(args[0], &a) || !g_methods.count(a)) return "error unknown method";
        void* method = reinterpret_cast<void*>(a);
        U32 implementation = 0;
        const U32 flags = g_api.method_get_flags ? g_api.method_get_flags(method, &implementation) : 0;
        if (flags & kMethodAbstract) return "error that method is abstract: it has no code";
        void* code = methodCode(method);
        if (!code) return "error that method has no compiled code of its own (a generic method, or one the game never uses)";
        return "ok " + hex(code);
    }
    if (command == "method-at") {
        if (args.size() != 1 || !parse(args[0], &a)) return "error method-at needs an address";
        // Only GameAssembly.dll holds compiled C# code.
        const auto base = reinterpret_cast<std::uintptr_t>(g_api.module);
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(g_api.module);
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const char*>(g_api.module) + dos->e_lfanew);
        if (a < base || a >= base + nt->OptionalHeader.SizeOfImage) return "error that isn't in C# code";
        indexKnownMethods();
        // The game's own methods are indexed in any case: they show which code is shared.
        if (g_gameCode == 0) startIndexingGameCode();
        std::uintptr_t start = 0;
        std::uintptr_t size = 0;
        void* method = findMethod(a, &start, &size);
        if (!method && g_gameCode == 1) return "error MMOD is still learning where the game's C# methods are (try again shortly)";
        if (!method) return "error that isn't the code of a C# method MMOD knows (describe its class first)";
        void* klass = g_api.method_get_class ? g_api.method_get_class(method) : nullptr;
        if (klass) g_classes.insert(reinterpret_cast<std::uintptr_t>(klass));
        return "ok " + hex(method) + "\t" + hex(klass) + "\t" + clean(klass ? g_api.class_get_namespace(klass) : "") + "\t" +
               clean(klass ? g_api.class_get_name(klass) : "") + "." + clean(g_api.method_get_name(method)) + "\t" +
               hex(start) + "\t" + hex(static_cast<U32>(size)) + "\t" +
               hex(g_sharedBy.count(start) ? g_sharedBy[start] : 0) + "\t" + (g_allCode ? "1" : g_allCodeFailed ? "2" : "0");
    }
    if (command == "object-class") {
        if (args.size() != 1 || !parse(args[0], &a) || a < 0x10000) return "error object-class needs an object address";
        if (!readable(reinterpret_cast<void*>(a), sizeof(void*))) return "error there's no object there";
        void* klass = *reinterpret_cast<void**>(a);  // an IL2CPP object starts with its class
        if (!readable(klass, 0x20)) return "error there's no object there";
        void* image = g_api.class_get_image(klass);
        if (!image || !knownImage(reinterpret_cast<std::uintptr_t>(image))) return "error there's no object there";
        return describe(klass);
    }
    return "error unknown command: " + command;
}

}  // namespace

bool present() {
    return GetModuleHandleA("GameAssembly.dll") != nullptr;
}

void stop() {
    g_stopIndexing = true;
    if (g_indexThread) {
        WaitForSingleObject(g_indexThread, 10'000);
        CloseHandle(g_indexThread);
        g_indexThread = nullptr;
    }
}

std::string answer(const std::string& request) {
    if (request.rfind("scene ", 0) == 0) {
        // Found under the lock; walked on the game's main thread without it.
        SceneRequest s;
        {
            std::lock_guard lock(g_lock);
            try {
                std::string error;
                if (!load(&error)) return "error " + error;
                if (!g_api.runtime_invoke || !g_api.class_is_subclass_of || !g_api.array_length) {
                    return "error GameAssembly.dll can't call methods";
                }
                findSceneMethods(&s.methods, &s.runtime);
                s.request = split(request.substr(6));
            } catch (...) {
                return "error IL2CPP failed on that request";
            }
        }
        std::string error;
        if (!main_thread::run(&sceneOnMainThread, &s, 2500, &error)) return "error " + error;
        return s.reply.empty() ? "error the scene request didn't finish" : s.reply;
    }
    const bool on = request.rfind("call-on", 0) == 0 && (request.size() == 7 || request[7] == ' ');
    if (on || (request.rfind("call", 0) == 0 && (request.size() == 4 || request[4] == ' '))) {
        // Checked and found under the lock; run on the game's main thread without it.
        Call c;
        {
            std::lock_guard lock(g_lock);
            try {
                std::string error;
                if (!load(&error)) return "error " + error;
                const std::size_t skip = on ? 8 : 5;
                const std::vector<std::string> args = request.size() > skip ? split(request.substr(skip)) : std::vector<std::string>{};
                const std::string problem = prepare(args, &c, on);
                if (!problem.empty()) return problem;
            } catch (...) {
                return "error IL2CPP failed on that request";
            }
        }
        std::string error;
        if (!main_thread::run(&callOnMainThread, &c, 2500, &error)) return "error " + error;
        return c.reply.empty() ? "error the call didn't finish" : c.reply;
    }
    std::lock_guard lock(g_lock);
    try {
        return answerLocked(request);
    } catch (...) {
        return "error IL2CPP failed on that request";
    }
}

void detach_thread() {
    std::lock_guard lock(g_lock);
    if (t_thread && g_api.thread_detach) {
        try {
            g_api.thread_detach(t_thread);
        } catch (...) {
        }
    }
    t_thread = nullptr;
}

}  // namespace il2cpp
