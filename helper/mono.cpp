// Unity (Mono) inside the game. The helper calls the game's own Mono runtime (its exported
// embedding API, the same functions Unity itself uses), so nothing depends on Mono's private
// memory layout. Requests (the text after "mono "), replies "ok ..." or "error ...":
//
//   info                 -> "ok <runtime DLL> <root domain>"
//   assemblies           -> "ok" + lines "<image>\t<name>\t<file>"
//   types <image>        -> "ok" + lines "<token>\t<namespace>\t<name>\t<enclosing token or 0>\t<flags>"
//                           (read from the metadata tables: no class is loaded)
//   class <image> <token> | find <namespace> <name> [<image>] | describe <class>
//                        -> "ok" + a class (see describe() below)
//   jit <method>         -> "ok <native code address>" (compiles the method if it hasn't run yet)
//   method <image> <token> -> "ok <method>\t<class name>\t<method name>": a method by its metadata
//                           token (06xxxxxx)
//   load <path>          -> "ok <image>": loads an assembly file into the game (MMOD's compiled C#
//                           edits; Mono keeps it until the game closes)
//   method-at <address>  -> "ok <method>\t<class>\t<namespace>\t<method name>\t<code start>\t<code size>"
//   object-class <object>-> "ok" + the class of the object at that address
//   call <method>\t<argument>...
//                        -> "ok <what it returned>" ("ok" for void): runs a static C# method on the
//                           game's main thread (see call.hpp for the method and argument text)
//   call-on <object>\t<method>\t<argument>...
//                        -> the same for a method of an object: "object:<hex address>" or a Unity
//                           object's name
//
// Numbers are hex. Classes, images and methods are only accepted if the helper handed them out
// (or, for object-class, if Mono confirms the object's class), so a wrong number from MMOD can't
// crash the game. This file is compiled with /EHa, so a crash inside a Mono call is caught too.

#include "mono.hpp"

#include <windows.h>

#include "call.hpp"
#include "main_thread.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

namespace mono {
namespace {

using U32 = std::uint32_t;

// The Mono embedding API, looked up in the game's Mono DLL.
struct Api {
    HMODULE module = nullptr;
    std::string module_name;
    void* (*get_root_domain)() = nullptr;
    void* (*thread_attach)(void*) = nullptr;
    void (*thread_detach)(void*) = nullptr;
    void (*assembly_foreach)(void (*)(void*, void*), void*) = nullptr;
    void* (*assembly_get_image)(void*) = nullptr;
    const char* (*image_get_name)(void*) = nullptr;
    const char* (*image_get_filename)(void*) = nullptr;
    const void* (*image_get_table_info)(void*, int) = nullptr;
    int (*table_info_get_rows)(const void*) = nullptr;
    void (*metadata_decode_row)(const void*, int, U32*, int) = nullptr;
    const char* (*metadata_string_heap)(void*, U32) = nullptr;
    void* (*class_get)(void*, U32) = nullptr;
    void* (*class_from_name)(void*, const char*, const char*) = nullptr;
    const char* (*class_get_name)(void*) = nullptr;
    const char* (*class_get_namespace)(void*) = nullptr;
    void* (*class_get_parent)(void*) = nullptr;
    void* (*class_get_image)(void*) = nullptr;
    void* (*class_get_nesting_type)(void*) = nullptr;
    U32 (*class_get_type_token)(void*) = nullptr;
    std::int32_t (*class_instance_size)(void*) = nullptr;
    int (*class_is_valuetype)(void*) = nullptr;
    int (*class_is_enum)(void*) = nullptr;
    void* (*class_enum_basetype)(void*) = nullptr;
    void* (*class_get_fields)(void*, void**) = nullptr;
    void* (*class_get_methods)(void*, void**) = nullptr;
    void* (*class_vtable)(void*, void*) = nullptr;
    void* (*vtable_get_static_field_data)(void*) = nullptr;
    const char* (*field_get_name)(void*) = nullptr;
    void* (*field_get_type)(void*) = nullptr;
    U32 (*field_get_offset)(void*) = nullptr;
    U32 (*field_get_flags)(void*) = nullptr;
    char* (*type_get_name)(void*) = nullptr;
    int (*type_get_type)(void*) = nullptr;
    void* (*class_from_mono_type)(void*) = nullptr;
    const char* (*method_get_name)(void*) = nullptr;
    void* (*method_signature)(void*) = nullptr;
    char* (*signature_get_desc)(void*, int) = nullptr;
    U32 (*signature_get_param_count)(void*) = nullptr;
    void* (*signature_get_return_type)(void*) = nullptr;
    U32 (*method_get_flags)(void*, U32*) = nullptr;
    void (*method_get_param_names)(void*, const char**) = nullptr;
    void* (*method_get_class)(void*) = nullptr;
    void* (*compile_method)(void*) = nullptr;
    // Editing C# (load, method).
    void* (*domain_assembly_open)(void*, const char*) = nullptr;
    void* (*get_method)(void*, U32, void*) = nullptr;
    void* (*jit_info_table_find)(void*, void*) = nullptr;
    void* (*jit_info_get_method)(void*) = nullptr;
    void* (*jit_info_get_code_start)(void*) = nullptr;
    int (*jit_info_get_code_size)(void*) = nullptr;
    void* (*object_get_class)(void*) = nullptr;
    void (*free)(void*) = nullptr;
    // Calling C# methods (call).
    void* (*runtime_invoke)(void*, void*, void**, void**) = nullptr;
    void* (*signature_get_params)(void*, void**) = nullptr;
    void* (*string_new)(void*, const char*) = nullptr;
    void* (*object_new)(void*, void*) = nullptr;
    void* (*object_to_string)(void*, void**) = nullptr;
    char* (*string_to_utf8)(void*) = nullptr;
    void* (*type_get_object)(void*, void*) = nullptr;
    std::uintptr_t (*array_length)(void*) = nullptr;
    char* (*array_addr_with_size)(void*, int, std::uintptr_t) = nullptr;
    void* (*object_unbox)(void*) = nullptr;
    int (*class_is_subclass_of)(void*, void*, int) = nullptr;
    void* (*class_get_type)(void*) = nullptr;
    void* (*object_get_virtual_method)(void*, void*) = nullptr;
};

constexpr int kTableTypeRef = 0x01;  // columns: ResolutionScope, Name, Namespace
constexpr int kTableAssemblyRef = 0x23;
constexpr int kAssemblyRefColumns = 9;  // its name: column 6
constexpr U32 kTokenTypeRef = 0x01000000;
constexpr int kTableTypeDef = 0x02;
constexpr int kTableMethodDef = 0x06;
constexpr int kTableNestedClass = 0x29;
constexpr int kTypeDefColumns = 6;  // flags, name, namespace, extends, field list, method list
constexpr U32 kTokenTypeDef = 0x02000000;
constexpr U32 kFieldStatic = 0x10;
constexpr U32 kFieldLiteral = 0x40;
constexpr U32 kMethodStatic = 0x10;
constexpr U32 kMethodAbstract = 0x400;
constexpr int kTypeValueType = 0x11;
constexpr int kTypeVoid = 0x01;
constexpr int kTypeGenericInstance = 0x15;

std::mutex g_lock;
Api g_api;
bool g_looked = false;
std::unordered_set<std::uintptr_t> g_images;
std::unordered_set<std::uintptr_t> g_classes;
std::unordered_set<std::uintptr_t> g_methods;
std::unordered_set<std::uintptr_t> g_inflated;  // generic classes with their types filled in (List<int>)
thread_local void* t_thread = nullptr;  // this pipe thread's MonoThread, once attached

template <class F>
void look(HMODULE m, F& fn, const char* name) {
    fn = reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(m, name)));
}

// Finds the game's Mono runtime (Unity ships it as mono-2.0-bdwgc.dll; older games as mono.dll).
const char* load(std::string* error) {
    if (!g_looked) {
        g_looked = true;
        for (const char* name : {"mono-2.0-bdwgc.dll", "mono-2.0-sgen.dll", "mono-2.0.dll", "mono.dll"}) {
            if (HMODULE m = GetModuleHandleA(name)) {
                g_api.module = m;
                g_api.module_name = name;
                break;
            }
        }
        if (HMODULE m = g_api.module) {
            look(m, g_api.get_root_domain, "mono_get_root_domain");
            look(m, g_api.thread_attach, "mono_thread_attach");
            look(m, g_api.thread_detach, "mono_thread_detach");
            look(m, g_api.assembly_foreach, "mono_assembly_foreach");
            look(m, g_api.assembly_get_image, "mono_assembly_get_image");
            look(m, g_api.image_get_name, "mono_image_get_name");
            look(m, g_api.image_get_filename, "mono_image_get_filename");
            look(m, g_api.image_get_table_info, "mono_image_get_table_info");
            look(m, g_api.table_info_get_rows, "mono_table_info_get_rows");
            look(m, g_api.metadata_decode_row, "mono_metadata_decode_row");
            look(m, g_api.metadata_string_heap, "mono_metadata_string_heap");
            look(m, g_api.class_get, "mono_class_get");
            look(m, g_api.class_from_name, "mono_class_from_name");
            look(m, g_api.class_get_name, "mono_class_get_name");
            look(m, g_api.class_get_namespace, "mono_class_get_namespace");
            look(m, g_api.class_get_parent, "mono_class_get_parent");
            look(m, g_api.class_get_image, "mono_class_get_image");
            look(m, g_api.class_get_nesting_type, "mono_class_get_nesting_type");
            look(m, g_api.class_get_type_token, "mono_class_get_type_token");
            look(m, g_api.class_instance_size, "mono_class_instance_size");
            look(m, g_api.class_is_valuetype, "mono_class_is_valuetype");
            look(m, g_api.class_is_enum, "mono_class_is_enum");
            look(m, g_api.class_enum_basetype, "mono_class_enum_basetype");
            look(m, g_api.class_get_fields, "mono_class_get_fields");
            look(m, g_api.class_get_methods, "mono_class_get_methods");
            look(m, g_api.class_vtable, "mono_class_vtable");
            look(m, g_api.vtable_get_static_field_data, "mono_vtable_get_static_field_data");
            look(m, g_api.field_get_name, "mono_field_get_name");
            look(m, g_api.field_get_type, "mono_field_get_type");
            look(m, g_api.field_get_offset, "mono_field_get_offset");
            look(m, g_api.field_get_flags, "mono_field_get_flags");
            look(m, g_api.type_get_name, "mono_type_get_name");
            look(m, g_api.type_get_type, "mono_type_get_type");
            look(m, g_api.class_from_mono_type, "mono_class_from_mono_type");
            look(m, g_api.method_get_name, "mono_method_get_name");
            look(m, g_api.method_signature, "mono_method_signature");
            look(m, g_api.signature_get_desc, "mono_signature_get_desc");
            look(m, g_api.signature_get_param_count, "mono_signature_get_param_count");
            look(m, g_api.signature_get_return_type, "mono_signature_get_return_type");
            look(m, g_api.method_get_flags, "mono_method_get_flags");
            look(m, g_api.method_get_param_names, "mono_method_get_param_names");
            look(m, g_api.method_get_class, "mono_method_get_class");
            look(m, g_api.compile_method, "mono_compile_method");
            look(m, g_api.domain_assembly_open, "mono_domain_assembly_open");
            look(m, g_api.get_method, "mono_get_method");
            look(m, g_api.jit_info_table_find, "mono_jit_info_table_find");
            look(m, g_api.jit_info_get_method, "mono_jit_info_get_method");
            look(m, g_api.jit_info_get_code_start, "mono_jit_info_get_code_start");
            look(m, g_api.jit_info_get_code_size, "mono_jit_info_get_code_size");
            look(m, g_api.object_get_class, "mono_object_get_class");
            look(m, g_api.free, "mono_free");
            look(m, g_api.runtime_invoke, "mono_runtime_invoke");
            look(m, g_api.signature_get_params, "mono_signature_get_params");
            look(m, g_api.string_new, "mono_string_new");
            look(m, g_api.object_new, "mono_object_new");
            look(m, g_api.object_to_string, "mono_object_to_string");
            look(m, g_api.string_to_utf8, "mono_string_to_utf8");
            look(m, g_api.type_get_object, "mono_type_get_object");
            look(m, g_api.array_length, "mono_array_length");
            look(m, g_api.array_addr_with_size, "mono_array_addr_with_size");
            look(m, g_api.object_unbox, "mono_object_unbox");
            look(m, g_api.class_is_subclass_of, "mono_class_is_subclass_of");
            look(m, g_api.class_get_type, "mono_class_get_type");
            look(m, g_api.object_get_virtual_method, "mono_object_get_virtual_method");
        }
    }
    if (!g_api.module) {
        *error = GetModuleHandleA("GameAssembly.dll") ? "this is an IL2CPP Unity game; MMOD doesn't read those yet"
                                                       : "there's no Mono runtime in this game";
        return nullptr;
    }
    const void* required[] = {g_api.get_root_domain, g_api.thread_attach, g_api.thread_detach, g_api.assembly_foreach,
                              g_api.assembly_get_image, g_api.image_get_name, g_api.image_get_table_info,
                              g_api.table_info_get_rows, g_api.metadata_decode_row, g_api.metadata_string_heap,
                              g_api.class_get, g_api.class_get_name, g_api.class_get_namespace, g_api.class_get_parent,
                              g_api.class_get_fields, g_api.class_get_methods, g_api.field_get_name, g_api.field_get_type,
                              g_api.field_get_offset, g_api.field_get_flags, g_api.type_get_name, g_api.type_get_type,
                              g_api.method_get_name, g_api.free};
    for (const void* f : required) {
        if (!f) {
            *error = g_api.module_name + " is missing functions MMOD needs";
            return nullptr;
        }
    }
    if (!g_api.get_root_domain()) {
        *error = "Mono hasn't started in this game yet";
        return nullptr;
    }
    if (!t_thread) t_thread = g_api.thread_attach(g_api.get_root_domain());
    return g_api.module_name.c_str();
}

std::string hex(std::uint64_t v) {
    char text[24];
    std::snprintf(text, sizeof(text), "%llX", static_cast<unsigned long long>(v));
    return text;
}
std::string hex(const void* p) {
    return hex(reinterpret_cast<std::uintptr_t>(p));
}
// Names never contain tabs or line breaks in practice; make sure.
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

struct Images {
    std::vector<void*> list;
};
void collectImage(void* assembly, void* user) {
    if (void* image = g_api.assembly_get_image(assembly)) static_cast<Images*>(user)->list.push_back(image);
}
// Of several loaded assemblies with one name, the one the game's code uses. Mod loaders do this:
// BepInEx loads its patched copy of UnityEngine.CoreModule from memory, and the file's copy can be
// loaded as well; the game's objects are of the patched copy's classes, so a class from the other
// copy fails every cast (Camera.main, GameObject.Find: "Specified cast is not valid"). Which copy
// the game uses: a type its code refers to in that assembly, resolved by Mono as the game's code
// is (Assembly-CSharp first, then any other assembly referring to it). Null if none tells.
void* boundImage(const std::string& name, const std::vector<void*>& all, const std::vector<void*>& copies) {
    if (!g_api.class_get_image) return nullptr;
    std::vector<void*> users;
    for (void* image : all) {
        const std::string n = clean(g_api.image_get_name(image));
        if (n == "Assembly-CSharp") users.insert(users.begin(), image);
        else if (n != name) users.push_back(image);
    }
    for (void* user : users) {
        const void* refs = g_api.image_get_table_info(user, kTableAssemblyRef);
        const void* typeRefs = g_api.image_get_table_info(user, kTableTypeRef);
        if (!refs || !typeRefs) continue;
        U32 wanted = 0;  // the AssemblyRef row naming it
        for (int i = 0, n = g_api.table_info_get_rows(refs); i < n && !wanted; ++i) {
            U32 cols[kAssemblyRefColumns] = {};
            g_api.metadata_decode_row(refs, i, cols, kAssemblyRefColumns);
            if (clean(g_api.metadata_string_heap(user, cols[6])) == name) wanted = static_cast<U32>(i) + 1;
        }
        if (!wanted) continue;
        for (int i = 0, n = g_api.table_info_get_rows(typeRefs), tried = 0; i < n && tried < 8; ++i) {
            U32 cols[3] = {};
            g_api.metadata_decode_row(typeRefs, i, cols, 3);
            if ((cols[0] & 3) != 2 || (cols[0] >> 2) != wanted) continue;  // resolution scope: that AssemblyRef
            ++tried;
            void* klass = g_api.class_get(user, kTokenTypeRef | (static_cast<U32>(i) + 1));
            void* image = klass ? g_api.class_get_image(klass) : nullptr;
            if (std::find(copies.begin(), copies.end(), image) != copies.end()) return image;
        }
    }
    return nullptr;
}

std::mutex g_boundLock;
std::map<std::string, void*> g_bound;  // assembly name -> the copy the game uses (see boundImage)

std::vector<void*> images() {
    Images all;
    g_api.assembly_foreach(&collectImage, &all);
    for (void* i : all.list) g_images.insert(reinterpret_cast<std::uintptr_t>(i));
    // Several of one name: the one the game uses first, so classes are found in it.
    std::map<std::string, std::vector<void*>> byName;
    for (void* i : all.list) byName[clean(g_api.image_get_name(i))].push_back(i);
    for (const auto& [name, copies] : byName) {
        if (copies.size() < 2) continue;
        void* bound = nullptr;
        {
            std::lock_guard lock(g_boundLock);
            const auto known = g_bound.find(name);
            if (known != g_bound.end() && std::find(copies.begin(), copies.end(), known->second) != copies.end()) bound = known->second;
        }
        if (!bound) {
            bound = boundImage(name, all.list, copies);
            if (!bound) continue;
            std::lock_guard lock(g_boundLock);
            g_bound[name] = bound;
        }
        const auto at = std::find(all.list.begin(), all.list.end(), bound);
        const auto first = std::find(all.list.begin(), all.list.end(), copies.front());
        if (at > first) std::rotate(first, at, at + 1);  // before the other copies, otherwise in order
    }
    return all.list;
}

std::string typeName(void* type) {
    return type ? owned(g_api.type_get_name(type)) : "?";
}

// The type code to read a field by: an enum's underlying number type for enums.
int typeCode(void* type, void** klassOut) {
    int code = g_api.type_get_type(type);
    void* klass = g_api.class_from_mono_type ? g_api.class_from_mono_type(type) : nullptr;
    if (code == kTypeGenericInstance && klass) g_inflated.insert(reinterpret_cast<std::uintptr_t>(klass));
    if (code == kTypeValueType && klass && g_api.class_is_enum && g_api.class_is_enum(klass) && g_api.class_enum_basetype) {
        if (void* base = g_api.class_enum_basetype(klass)) code = g_api.type_get_type(base);
    }
    *klassOut = klass;
    return code;
}

// A class, as lines:
//   C\t<class>\t<image>\t<token>\t<namespace>\t<name>\t<enclosing class>\t<parent>\t<instance size>\t<value type>\t<vtable>\t<static data>\t<assembly>
//   F\t<name>\t<type name>\t<type code>\t<offset, FFFFFFFF if thread-static>\t<flags>\t<field's class>
//   M\t<method>\t<name>\t<signature>\t<flags>\t<parameters>\t<return type>\t<parameter names>
// Fields and methods are the class's own (MMOD asks for the parent separately).
std::string describe(void* klass) {
    g_classes.insert(reinterpret_cast<std::uintptr_t>(klass));
    void* image = g_api.class_get_image ? g_api.class_get_image(klass) : nullptr;
    if (image) g_images.insert(reinterpret_cast<std::uintptr_t>(image));
    void* parent = g_api.class_get_parent(klass);
    if (parent) g_classes.insert(reinterpret_cast<std::uintptr_t>(parent));
    void* outer = g_api.class_get_nesting_type ? g_api.class_get_nesting_type(klass) : nullptr;
    if (outer) g_classes.insert(reinterpret_cast<std::uintptr_t>(outer));
    const std::string name = clean(g_api.class_get_name(klass));
    // No vtable (and so no static data) for an open generic class (List`1 itself): it can't exist
    // as such. Filled-in ones (List<int>, met as a field's type) are real classes.
    void* vtable = nullptr;
    void* statics = nullptr;
    const bool open = name.find('`') != std::string::npos && !g_inflated.count(reinterpret_cast<std::uintptr_t>(klass));
    if (g_api.class_vtable && !open) {
        vtable = g_api.class_vtable(g_api.get_root_domain(), klass);
        if (vtable && g_api.vtable_get_static_field_data) statics = g_api.vtable_get_static_field_data(vtable);
    }
    std::string out = "ok\nC\t" + hex(klass) + "\t" + hex(image) + "\t" +
                      hex(g_api.class_get_type_token ? g_api.class_get_type_token(klass) : 0) + "\t" +
                      clean(g_api.class_get_namespace(klass)) + "\t" + name + "\t" + hex(outer) + "\t" + hex(parent) +
                      "\t" + hex(static_cast<U32>(g_api.class_instance_size ? g_api.class_instance_size(klass) : 0)) +
                      "\t" + (g_api.class_is_valuetype && g_api.class_is_valuetype(klass) ? "1" : "0") + "\t" +
                      hex(vtable) + "\t" + hex(statics) + "\t" + clean(image ? g_api.image_get_name(image) : "") + "\n";
    void* iter = nullptr;
    while (void* field = g_api.class_get_fields(klass, &iter)) {
        void* type = g_api.field_get_type(field);
        void* fieldClass = nullptr;
        const int code = type ? typeCode(type, &fieldClass) : 0;
        if (fieldClass) g_classes.insert(reinterpret_cast<std::uintptr_t>(fieldClass));
        out += "F\t" + clean(g_api.field_get_name(field)) + "\t" + typeName(type) + "\t" + hex(static_cast<U32>(code)) +
               "\t" + hex(g_api.field_get_offset(field)) + "\t" + hex(g_api.field_get_flags(field)) + "\t" +
               hex(fieldClass) + "\n";
    }
    iter = nullptr;
    while (void* method = g_api.class_get_methods(klass, &iter)) {
        g_methods.insert(reinterpret_cast<std::uintptr_t>(method));
        void* signature = g_api.method_signature ? g_api.method_signature(method) : nullptr;
        U32 implementation = 0;
        const U32 flags = g_api.method_get_flags ? g_api.method_get_flags(method, &implementation) : 0;
        const U32 count = signature && g_api.signature_get_param_count ? g_api.signature_get_param_count(signature) : 0;
        std::string names;
        if (g_api.method_get_param_names && count > 0 && count < 256) {
            std::vector<const char*> list(count, nullptr);
            g_api.method_get_param_names(method, list.data());
            for (U32 i = 0; i < count; ++i) names += (i ? "," : "") + clean(list[i]);
        }
        out += "M\t" + hex(method) + "\t" + clean(g_api.method_get_name(method)) + "\t" +
               (signature && g_api.signature_get_desc ? owned(g_api.signature_get_desc(signature, 0)) : "") + "\t" +
               hex(flags) + "\t" + hex(count) + "\t" +
               (signature && g_api.signature_get_return_type ? typeName(g_api.signature_get_return_type(signature)) : "") +
               "\t" + names + "\n";
    }
    return out;
}

std::string assemblies() {
    std::string out = "ok\n";
    for (void* image : images()) {
        out += hex(image) + "\t" + clean(g_api.image_get_name(image)) + "\t" +
               clean(g_api.image_get_filename ? g_api.image_get_filename(image) : "") + "\n";
    }
    return out;
}

std::string types(void* image) {
    const void* table = g_api.image_get_table_info(image, kTableTypeDef);
    if (!table) return "error that assembly has no type table";
    const int rows = g_api.table_info_get_rows(table);
    std::vector<U32> enclosing(static_cast<std::size_t>(rows) + 1, 0);
    if (const void* nested = g_api.image_get_table_info(image, kTableNestedClass)) {
        const int n = g_api.table_info_get_rows(nested);
        for (int i = 0; i < n; ++i) {
            U32 cols[2] = {};
            g_api.metadata_decode_row(nested, i, cols, 2);
            if (cols[0] >= 1 && cols[0] <= static_cast<U32>(rows)) enclosing[cols[0]] = cols[1];
        }
    }
    std::string out = "ok\n";
    for (int i = 1; i < rows; ++i) {  // row 0 is <Module>
        U32 cols[kTypeDefColumns] = {};
        g_api.metadata_decode_row(table, i, cols, kTypeDefColumns);
        const U32 row = static_cast<U32>(i) + 1;
        out += hex(kTokenTypeDef | row) + "\t" + clean(g_api.metadata_string_heap(image, cols[2])) + "\t" +
               clean(g_api.metadata_string_heap(image, cols[1])) + "\t" +
               hex(enclosing[row] ? (kTokenTypeDef | enclosing[row]) : 0) + "\t" + hex(cols[0]) + "\n";
    }
    return out;
}

bool knownImage(std::uintptr_t image) {
    if (g_images.count(image)) return true;
    images();
    return g_images.count(image) != 0;
}


// ---- call: running a C# method on the game's main thread (see call.hpp) ----------------------

// Mono's functions for call::run (on the main thread: nothing here touches the helper's shared
// sets, which belong to the pipe threads).
class MonoCalls final : public call::Runtime {
public:
    std::vector<call::Param> params(void* method) override {
        std::vector<call::Param> out;
        void* signature = g_api.method_signature(method);
        void* iter = nullptr;
        while (void* type = g_api.signature_get_params(signature, &iter)) {
            call::Param p;
            p.code = plainTypeCode(type, &p.klass);
            p.type = typeName(type);
            out.push_back(std::move(p));
        }
        return out;
    }
    bool returnsVoid(void* method) override {
        void* returns = g_api.signature_get_return_type(g_api.method_signature(method));
        return !returns || g_api.type_get_type(returns) == kTypeVoid;
    }
    void* invoke(void* method, void* self, void** params, void** exception) override {
        return g_api.runtime_invoke(method, self, params, exception);
    }
    void* newString(const std::string& text) override { return g_api.string_new(g_api.get_root_domain(), text.c_str()); }
    std::string toText(void* object, bool* threw) override {
        void* exception = nullptr;
        void* string = g_api.object_to_string(object, &exception);
        *threw = exception || !string;
        return *threw ? std::string() : stringText(string);
    }
    std::string stringText(void* string) override {
        char* raw = g_api.string_to_utf8(string);
        std::string t = raw ? raw : "";
        if (raw) g_api.free(raw);
        return t;
    }
    void* classOf(void* object) override { return g_api.object_get_class(object); }
    bool isSubclass(void* klass, void* parent) override { return g_api.class_is_subclass_of(klass, parent, 1) != 0; }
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
    void* typeObject(void* klass) override {
        return g_api.type_get_object(g_api.get_root_domain(), g_api.class_get_type(klass));
    }
    void* newObject(void* klass) override { return g_api.object_new ? g_api.object_new(g_api.get_root_domain(), klass) : nullptr; }
    std::size_t arrayLength(void* array) override { return g_api.array_length(array); }
    void* arrayItem(void* array, std::size_t index) override {
        return *reinterpret_cast<void**>(g_api.array_addr_with_size(array, sizeof(void*), index));
    }
    void* virtualMethod(void* object, void* method) override {
        void* own = g_api.object_get_virtual_method ? g_api.object_get_virtual_method(object, method) : nullptr;
        return own ? own : method;
    }
    void* unbox(void* boxed) override {
        return g_api.object_unbox ? g_api.object_unbox(boxed) : static_cast<char*>(boxed) + 2 * sizeof(void*);
    }
    void* classByName(const std::string& ns, const std::string& name) override {
        for (void* image : images()) {
            if (void* klass = g_api.class_from_name(image, ns.c_str(), name.c_str())) return klass;
        }
        return nullptr;
    }

    // typeCode() without remembering anything.
    static int plainTypeCode(void* type, void** klassOut) {
        int code = g_api.type_get_type(type);
        void* klass = g_api.class_from_mono_type(type);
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
    MonoCalls runtime;
    std::string reply;  // what the main thread found
};

void* findClass(const std::string& ns, const std::string& name) {
    for (void* image : images()) {
        if (void* klass = g_api.class_from_name(image, ns.c_str(), name.c_str())) return klass;
    }
    return nullptr;
}

// A method by "Namespace.Class:Method[(parameters)]" taking `arguments` (when its parameters
// aren't given).
// Parameters as Mono writes them ("Object,Vector3,Quaternion", "string,Type"; some builds with
// namespaces), so "(UnityEngine.Object,UnityEngine.Vector3,UnityEngine.Quaternion)" and
// "(System.String,System.Type)" (IL2CPP's way, and the way MMOD's tools take them) match too.
std::string plainParameters(const std::string& text) {
    static const std::pair<const char*, const char*> kBuiltIn[] = {
        {"System.String", "string"}, {"System.Int32", "int"},    {"System.Single", "single"}, {"System.Boolean", "bool"},
        {"System.Double", "double"}, {"System.Int64", "long"},   {"System.Object", "object"}, {"System.Byte", "byte"},
        {"System.UInt32", "uint"},   {"System.Int16", "short"},  {"System.UInt16", "ushort"}, {"System.UInt64", "ulong"},
        {"System.SByte", "sbyte"},   {"System.Char", "char"},    {"System.IntPtr", "intptr"}, {"System.Void", "void"}};
    std::string out;
    std::size_t start = 0;
    const std::string inner = text.size() >= 2 && text.front() == '(' && text.back() == ')' ? text.substr(1, text.size() - 2) : text;
    while (start <= inner.size()) {
        const std::size_t comma = inner.find(',', start);
        std::string part = inner.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        for (const auto& [full, mono] : kBuiltIn) {
            if (part == full) part = mono;
        }
        if (const auto dot = part.rfind('.'); dot != std::string::npos) part = part.substr(dot + 1);
        out += (out.empty() && start == 0 ? "" : ",") + part;
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return "(" + out + ")";
}

void* findMethod(const std::string& text, std::size_t arguments, std::string* error) {
    call::MethodText m;
    if (!call::parse_method(text, &m, error)) return nullptr;
    void* klass = findClass(m.ns, m.klass);
    if (!klass) {
        *error = "no class " + text.substr(0, text.find(':'));
        return nullptr;
    }
    std::vector<void*> found;
    std::string seen;
    void* iter = nullptr;
    while (void* method = g_api.class_get_methods(klass, &iter)) {
        if (clean(g_api.method_get_name(method)) != m.method) continue;
        void* signature = g_api.method_signature(method);
        const std::string desc = "(" + (signature ? owned(g_api.signature_get_desc(signature, 0)) : std::string()) + ")";
        seen += (seen.empty() ? "" : ", ") + m.method + desc;
        if (!m.parameters.empty() ? desc == m.parameters || plainParameters(desc) == plainParameters(m.parameters)
                                  : signature && g_api.signature_get_param_count(signature) == arguments) {
            found.push_back(method);
        }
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

// "call <method>\t<argument>..." (or with `on`, "call-on <object>\t<method>\t<argument>..."):
// checked and found here (under the lock), run on the main thread.
std::string prepare(std::vector<std::string> args, Call* c, bool on) {
    if (on) {
        if (args.empty() || args[0].empty()) return "error call-on needs the object to call the method on";
        c->self = args[0];
        args.erase(args.begin());
    }
    if (args.empty() || args[0].empty()) return "error call needs a method";
    const void* needed[] = {g_api.runtime_invoke, g_api.signature_get_params, g_api.string_new, g_api.object_to_string,
                            g_api.string_to_utf8, g_api.type_get_object, g_api.array_length, g_api.array_addr_with_size,
                            g_api.class_is_subclass_of, g_api.class_get_type, g_api.class_from_name,
                            g_api.method_signature, g_api.signature_get_desc, g_api.signature_get_param_count,
                            g_api.signature_get_return_type, g_api.method_get_flags, g_api.object_get_class,
                            g_api.class_from_mono_type};
    for (const void* f : needed) {
        if (!f) return "error " + g_api.module_name + " can't call methods";
    }
    c->arguments.assign(args.begin() + 1, args.end());
    if (c->arguments.size() > call::kMaxArguments) return "error too many arguments";
    std::string error;
    c->method = findMethod(args[0], c->arguments.size(), &error);
    if (!c->method) return "error " + error;
    U32 implementation = 0;
    const bool isStatic = (g_api.method_get_flags(c->method, &implementation) & kMethodStatic) != 0;
    if (!on && !isStatic) return "error " + args[0] + " belongs to an object: say which one to call it on";
    if (on && isStatic) return "error " + args[0] + " is static: it isn't called on an object";
    c->klass = g_api.method_get_class(c->method);

    c->runtime.systemType = findClass("System", "Type");
    c->runtime.unityObject = findClass("UnityEngine", "Object");
    if (c->runtime.unityObject) {
        std::string why;
        c->runtime.findAll = findMethod("UnityEngine.Resources:FindObjectsOfTypeAll", 1, &why);
        c->runtime.getName = findMethod("UnityEngine.Object:get_name", 0, &why);
        c->runtime.gameObjectClass = findClass("UnityEngine", "GameObject");
        c->runtime.componentClass = findClass("UnityEngine", "Component");
        c->runtime.activeInHierarchy = findMethod("UnityEngine.GameObject:get_activeInHierarchy", 0, &why);
        c->runtime.gameObjectOf = findMethod("UnityEngine.Component:get_gameObject", 0, &why);
    }
    return "";  // found: the caller runs it on the main thread (without holding the lock)
}

std::string answerLocked(const std::string& request) {
    std::string error;
    const char* runtime = load(&error);
    if (!runtime) return "error " + error;
    const auto space = request.find(' ');
    const std::string command = request.substr(0, space);
    const std::vector<std::string> args = space == std::string::npos ? std::vector<std::string>{} : split(request.substr(space + 1));

    if (command == "info") return "ok " + g_api.module_name + " " + hex(g_api.get_root_domain());
    if (command == "assemblies") return assemblies();
    std::uintptr_t a = 0;
    std::uintptr_t b = 0;
    if (command == "types") {
        if (args.size() != 1 || !parse(args[0], &a) || !knownImage(a)) return "error unknown assembly image";
        return types(reinterpret_cast<void*>(a));
    }
    if (command == "class") {
        if (args.size() != 2 || !parse(args[0], &a) || !knownImage(a)) return "error unknown assembly image";
        if (!parse(args[1], &b) || (b >> 24) != 0x02) return "error that isn't a type token";
        const void* table = g_api.image_get_table_info(reinterpret_cast<void*>(a), kTableTypeDef);
        const U32 row = static_cast<U32>(b & 0xFFFFFF);
        if (!table || row < 2 || row > static_cast<U32>(g_api.table_info_get_rows(table))) return "error no such type";
        void* klass = g_api.class_get(reinterpret_cast<void*>(a), static_cast<U32>(b));
        if (!klass) return "error Mono couldn't load that class";
        return describe(klass);
    }
    if (command == "find") {
        // find <namespace>\t<name>[\t<image>]: nested classes as Outer/Inner.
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
        if (!g_api.compile_method) return "error " + g_api.module_name + " can't compile methods";
        void* method = reinterpret_cast<void*>(a);
        U32 implementation = 0;
        const U32 flags = g_api.method_get_flags ? g_api.method_get_flags(method, &implementation) : 0;
        if (flags & kMethodAbstract) return "error that method is abstract: it has no code";
        if (g_api.method_get_class) {
            const std::string owner = clean(g_api.class_get_name(g_api.method_get_class(method)));
            if (owner.find('`') != std::string::npos) return "error methods of generic classes have no single address";
        }
        void* code = g_api.compile_method(method);
        if (!code) return "error Mono couldn't compile that method";
        return "ok " + hex(code);
    }
    if (command == "method") {
        if (args.size() != 2 || !parse(args[0], &a) || !knownImage(a)) return "error unknown assembly image";
        if (!parse(args[1], &b) || (b >> 24) != 0x06) return "error that isn't a method token";
        if (!g_api.get_method) return "error not available in this Mono";
        const void* table = g_api.image_get_table_info(reinterpret_cast<void*>(a), kTableMethodDef);
        const U32 row = static_cast<U32>(b & 0xFFFFFF);
        if (!table || row < 1 || row > static_cast<U32>(g_api.table_info_get_rows(table))) return "error no such method";
        void* method = g_api.get_method(reinterpret_cast<void*>(a), static_cast<U32>(b), nullptr);
        if (!method) return "error Mono couldn't load that method";
        g_methods.insert(reinterpret_cast<std::uintptr_t>(method));
        // Named, so MMOD can tell it's the method it means (a mod loader's copy of an assembly in
        // memory may not match the file's tokens).
        void* owner = g_api.method_get_class ? g_api.method_get_class(method) : nullptr;
        return "ok " + hex(method) + "\t" + clean(owner ? g_api.class_get_name(owner) : "") + "\t" +
               clean(g_api.method_get_name(method));
    }
    if (command == "load") {
        // The path can have spaces: everything after "load ".
        if (space == std::string::npos || !g_api.domain_assembly_open) return "error load needs a file";
        const std::string path = request.substr(space + 1);
        const auto dot = path.find_last_of('.');
        if (dot == std::string::npos || _stricmp(path.c_str() + dot, ".dll") != 0) return "error only .dll files are loaded";
        void* assembly = g_api.domain_assembly_open(g_api.get_root_domain(), path.c_str());
        if (!assembly) return "error Mono couldn't load " + path;
        void* image = g_api.assembly_get_image(assembly);
        if (!image) return "error Mono couldn't load " + path;
        g_images.insert(reinterpret_cast<std::uintptr_t>(image));
        return "ok " + hex(image);
    }
    if (command == "method-at") {
        if (args.size() != 1 || !parse(args[0], &a)) return "error method-at needs an address";
        if (!g_api.jit_info_table_find || !g_api.jit_info_get_method) return "error not available in this Mono";
        void* info = g_api.jit_info_table_find(g_api.get_root_domain(), reinterpret_cast<void*>(a));
        if (!info) return "error that isn't in C# code";
        void* method = g_api.jit_info_get_method(info);
        if (!method) return "error that isn't in C# code";
        g_methods.insert(reinterpret_cast<std::uintptr_t>(method));
        void* klass = g_api.method_get_class ? g_api.method_get_class(method) : nullptr;
        if (klass) g_classes.insert(reinterpret_cast<std::uintptr_t>(klass));
        return "ok " + hex(method) + "\t" + hex(klass) + "\t" + clean(klass ? g_api.class_get_namespace(klass) : "") + "\t" +
               clean(klass ? g_api.class_get_name(klass) : "") + "." + clean(g_api.method_get_name(method)) + "\t" +
               hex(g_api.jit_info_get_code_start ? g_api.jit_info_get_code_start(info) : nullptr) + "\t" +
               hex(static_cast<U32>(g_api.jit_info_get_code_size ? g_api.jit_info_get_code_size(info) : 0));
    }
    if (command == "object-class") {
        if (args.size() != 1 || !parse(args[0], &a) || a < 0x10000) return "error object-class needs an object address";
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
            return "error there's no object there";
        }
        // A Mono object starts with its vtable, whose first field is the class.
        void* vtable = *reinterpret_cast<void**>(a);
        if (!vtable || !VirtualQuery(vtable, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
            return "error there's no object there";
        }
        void* klass = *reinterpret_cast<void**>(vtable);
        void* image = klass && g_api.class_get_image ? g_api.class_get_image(klass) : nullptr;
        if (!image || !knownImage(reinterpret_cast<std::uintptr_t>(image))) return "error there's no object there";
        return describe(klass);
    }
    return "error unknown mono command: " + command;
}

}  // namespace

bool present() {
    for (const char* name : {"mono-2.0-bdwgc.dll", "mono-2.0-sgen.dll", "mono-2.0.dll", "mono.dll"}) {
        if (GetModuleHandleA(name)) return true;
    }
    return false;
}

struct SceneRequest {
    call::SceneMethods methods;
    std::vector<std::string> request;
    MonoCalls runtime;
    std::string reply;
};

void sceneOnMainThread(void* context) {
    auto* s = static_cast<SceneRequest*>(context);
    s->reply = call::scene(s->runtime, s->methods, s->request);
}

void findSceneMethods(call::SceneMethods* m, MonoCalls* runtime) {
    std::string why;
    auto need = [&](const char* text, std::size_t arguments, bool optional = false) -> void* {
        void* method = findMethod(text, arguments, &why);
        if (!method && !optional && m->missing.empty()) m->missing = text;
        return method;
    };
    m->gameObject = findClass("UnityEngine", "GameObject");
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
    m->component = findClass("UnityEngine", "Component");
    m->components = need("UnityEngine.GameObject:GetComponentsInternal", 6, true);
    m->newGameObject = need("UnityEngine.GameObject:.ctor", 1, true);
    m->addComponent = need("UnityEngine.GameObject:AddComponent", 1, true);
    m->camera = findClass("UnityEngine", "Camera");
    m->renderTexture = findClass("UnityEngine", "RenderTexture");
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

std::string answer(const std::string& request) {
    if (request.rfind("scene ", 0) == 0) {
        SceneRequest s;
        {
            std::lock_guard lock(g_lock);
            try {
                std::string error;
                if (!load(&error)) return "error " + error;
                if (!g_api.runtime_invoke || !g_api.class_is_subclass_of || !g_api.array_length ||
                    !g_api.string_to_utf8 || !g_api.object_get_class) {
                    return "error " + g_api.module_name + " can't call methods";
                }
                findSceneMethods(&s.methods, &s.runtime);
                s.request = split(request.substr(6));
            } catch (...) {
                return "error Mono failed on that request";
            }
        }
        std::string error;
        if (!main_thread::run(&sceneOnMainThread, &s, 2500, &error)) return "error " + error;
        return s.reply.empty() ? "error the scene request didn't finish" : s.reply;
    }
    const bool on = request.rfind("call-on", 0) == 0 && (request.size() == 7 || request[7] == ' ');
    if (on || (request.rfind("call", 0) == 0 && (request.size() == 4 || request[4] == ' '))) {
        // Checked and found under the lock; run on the game's main thread without it (that thread
        // may be waiting for the lock itself, e.g. for another request).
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
                return "error Mono failed on that request";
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
        // /EHa: an access violation inside Mono lands here instead of crashing the game.
        return "error Mono failed on that request";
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

}  // namespace mono
