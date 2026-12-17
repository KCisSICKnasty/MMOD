#include "mmod/core/mono.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <set>

namespace mmod::mono {
namespace {

std::string lower(std::string_view text) {
    std::string out(text);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::wstring lowerWide(std::wstring text) {
    for (wchar_t& c : text) c = static_cast<wchar_t>(std::towlower(c));
    return text;
}

std::vector<std::string> splitOn(std::string_view text, char separator) {
    std::vector<std::string> parts;
    std::size_t at = 0;
    while (at <= text.size()) {
        const auto next = text.find(separator, at);
        parts.emplace_back(text.substr(at, next == std::string_view::npos ? std::string_view::npos : next - at));
        if (next == std::string_view::npos) break;
        at = next + 1;
    }
    return parts;
}

// IL2CPP names assemblies by their file ("Assembly-CSharp.dll"), Mono without the ".dll".
std::string assemblyName(std::string name) {
    if (name.size() > 4 && lower(name.substr(name.size() - 4)) == ".dll") name.resize(name.size() - 4);
    return name;
}

std::uint64_t hexNumber(const std::string& text) {
    return std::strtoull(text.c_str(), nullptr, 16);
}

std::string hex(std::uint64_t value) {
    char text[24];
    std::snprintf(text, sizeof(text), "%llX", static_cast<unsigned long long>(value));
    return text;
}

// The element type of an array or List type name: "System.Single[]" / "...List<System.Single>"
// -> "System.Single".
std::string elementTypeName(const std::string& type) {
    if (type.size() > 2 && type.ends_with("[]")) return type.substr(0, type.size() - 2);
    const auto open = type.find('<');
    if (open != std::string::npos && type.back() == '>') return type.substr(open + 1, type.size() - open - 2);
    return {};
}

// Built-in C# types by name: their type code and size.
std::optional<std::pair<int, int>> primitive(const std::string& name) {
    static const std::map<std::string, std::pair<int, int>> known = {
        {"System.Boolean", {type_code::Boolean, 1}}, {"System.Byte", {type_code::U1, 1}},
        {"System.SByte", {type_code::I1, 1}},        {"System.Char", {type_code::Char, 2}},
        {"System.Int16", {type_code::I2, 2}},        {"System.UInt16", {type_code::U2, 2}},
        {"System.Int32", {type_code::I4, 4}},        {"System.UInt32", {type_code::U4, 4}},
        {"System.Int64", {type_code::I8, 8}},        {"System.UInt64", {type_code::U8, 8}},
        {"System.Single", {type_code::R4, 4}},       {"System.Double", {type_code::R8, 8}},
        {"System.IntPtr", {type_code::IntPtr, 8}},   {"System.UIntPtr", {type_code::UIntPtr, 8}},
        {"bool", {type_code::Boolean, 1}},           {"byte", {type_code::U1, 1}},
        {"sbyte", {type_code::I1, 1}},               {"char", {type_code::Char, 2}},
        {"short", {type_code::I2, 2}},               {"ushort", {type_code::U2, 2}},
        {"int", {type_code::I4, 4}},                 {"uint", {type_code::U4, 4}},
        {"long", {type_code::I8, 8}},                {"ulong", {type_code::U8, 8}},
        {"single", {type_code::R4, 4}},              {"float", {type_code::R4, 4}},
        {"double", {type_code::R8, 8}},
    };
    const auto it = known.find(name);
    if (it == known.end()) return std::nullopt;
    return it->second;
}

// Where readable_type() splits a type name: the parts between these are names.
bool typeSeparator(char c) {
    return c == '.' || c == '+' || c == '<' || c == '>' || c == '[' || c == ']' || c == ',' || c == '`' || c == ' ' ||
           c == '*' || c == '&';
}

// Calls `part(name, followedByDot, precededBy)` for each name in a type name and joins what it
// returns (precededBy: the separator before it, 0 at the start).
template <typename Fn>
std::string mapTypeParts(std::string_view raw, Fn&& part) {
    std::string out;
    std::size_t i = 0;
    char before = 0;
    while (i < raw.size()) {
        if (typeSeparator(raw[i])) {
            before = raw[i];
            out += raw[i++];
            continue;
        }
        std::size_t end = i;
        while (end < raw.size() && !typeSeparator(raw[end])) ++end;
        out += part(raw.substr(i, end - i), end < raw.size() && raw[end] == '.', before);
        i = end;
    }
    return out;
}

// A word in free text: letters, digits, '_' and anything outside ASCII (obfuscated names).
bool wordByte(unsigned char c) {
    return std::isalnum(c) || c == '_' || c >= 0x80;
}

template <typename Fn>
std::string mapWords(std::string_view text, Fn&& word) {
    std::string out;
    std::size_t i = 0;
    while (i < text.size()) {
        if (!wordByte(static_cast<unsigned char>(text[i]))) {
            out += text[i++];
            continue;
        }
        std::size_t end = i;
        while (end < text.size() && wordByte(static_cast<unsigned char>(text[end]))) ++end;
        out += word(text.substr(i, end - i));
        i = end;
    }
    return out;
}

// The first part of a field's stand-in, from its readable type: "float", "list", "obj", ...
std::string fieldPrefix(std::string_view type) {
    if (type.ends_with("[]")) return "array";
    std::string base(type.substr(0, type.find('<')));
    if (const auto cut = base.find_last_of(".+"); cut != std::string::npos) base = base.substr(cut + 1);
    base = base.substr(0, base.find('`'));
    static const std::map<std::string, std::string> known = {
        {"Single", "float"}, {"Double", "double"}, {"Int32", "int"},    {"UInt32", "uint"},   {"Int64", "long"},
        {"UInt64", "ulong"}, {"Int16", "short"},   {"UInt16", "ushort"}, {"Byte", "byte"},    {"SByte", "sbyte"},
        {"Boolean", "bool"}, {"String", "string"}, {"Char", "char"},    {"Object", "object"}, {"List", "list"},
        {"Dictionary", "dict"}, {"HashSet", "set"},
    };
    if (const auto it = known.find(base); it != known.end()) return it->second;
    if (base.starts_with("Class_")) return "obj";
    std::string out;
    for (const char c : base) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_') out += c;
    }
    if (out.empty()) return "field";
    out[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(out[0])));
    return out;
}

// "Class_PJCZG692", "float_PJCZG692", ... (also "argN" for parameters, not made here).
bool looksLikeStandIn(std::string_view word) {
    const auto under = word.rfind('_');
    if (under == std::string_view::npos || word.size() - under - 1 != 8 || under == 0) return false;
    for (const char c : word.substr(under + 1)) {
        if (!(std::isdigit(static_cast<unsigned char>(c)) || (c >= 'A' && c <= 'Z'))) return false;
    }
    return true;
}

}  // namespace

bool looks_generated(std::string_view raw) {
    if (raw.size() >= 8) {
        return std::all_of(raw.begin(), raw.end(), [](char c) { return c >= 'A' && c <= 'Z'; });
    }
    // a, b, aB: lower case first (T, U are generic type parameters).
    return !raw.empty() && raw.size() <= 2 && raw[0] >= 'a' && raw[0] <= 'z' &&
           std::all_of(raw.begin(), raw.end(), [](char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0; });
}

bool ascii_obfuscated(const std::vector<std::string>& class_names) {
    std::size_t generated = 0, total = 0;
    for (const auto& name : class_names) {
        if (name.empty() || name.starts_with('<')) continue;
        ++total;
        if (looks_generated(name)) ++generated;
    }
    return generated >= 20 && generated * 4 >= total;
}

bool is_obfuscated(std::string_view raw, const NameRules& rules) {
    bool otherAlphabet = false;
    for (const char ch : raw) {
        const auto c = static_cast<unsigned char>(ch);
        if (c == 0x7F || c <= 0x20) return true;
        if (c >= 0x80) otherAlphabet = true;
    }
    if (otherAlphabet) return rules.other_alphabets;
    if (!rules.ascii_gibberish) return false;
    // <Name>k__BackingField: the property's name.
    if (raw.starts_with('<')) {
        if (const auto end = raw.find('>'); end != std::string_view::npos) raw = raw.substr(1, end - 1);
    }
    return looks_generated(raw);
}

std::string name_code(std::string_view raw) {
    std::uint64_t h = 0xcbf29ce484222325ull;
    for (const char c : raw) {
        h ^= static_cast<unsigned char>(c);
        h *= 0x100000001b3ull;
    }
    static constexpr char kAlphabet[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";  // Crockford: no I, L, O, U
    std::string out;
    for (int i = 0; i < 8; ++i) out += kAlphabet[(h >> (35 - 5 * i)) & 31];
    return out;
}

std::string stand_in(std::string_view raw, NameKind kind, std::string_view type, const NameRules& rules) {
    if (!is_obfuscated(raw, rules)) return std::string(raw);
    // A property's compiler-made field keeps its shape: <float_X>k__BackingField.
    constexpr std::string_view kBacking = ">k__BackingField";
    if (kind == NameKind::Field && raw.starts_with('<') && raw.ends_with(kBacking)) {
        const auto inner = raw.substr(1, raw.size() - 1 - kBacking.size());
        return "<" + fieldPrefix(type) + "_" + name_code(inner) + std::string(kBacking);
    }
    switch (kind) {
        case NameKind::Namespace: return "Ns_" + name_code(raw);
        case NameKind::Class: return "Class_" + name_code(raw);
        case NameKind::Method: return "Method_" + name_code(raw);
        case NameKind::Field: break;
    }
    return fieldPrefix(type) + "_" + name_code(raw);
}

std::string readable_type(std::string_view raw, const NameRules& rules) {
    return mapTypeParts(raw, [&rules](std::string_view part, bool dot, char) {
        return stand_in(part, dot ? NameKind::Namespace : NameKind::Class, {}, rules);
    });
}

bool present(const ModuleMap& modules) {
    for (const auto& m : modules.modules()) {
        const std::wstring name = lowerWide(m.name);
        if (name == L"mono-2.0-bdwgc.dll" || name == L"mono-2.0-sgen.dll" || name == L"mono-2.0.dll" || name == L"mono.dll") {
            return true;
        }
    }
    return false;
}

bool is_il2cpp(const ModuleMap& modules) {
    for (const auto& m : modules.modules()) {
        if (lowerWide(m.name) == L"gameassembly.dll") return true;
    }
    return false;
}

bool supported(const ModuleMap& modules) {
    return present(modules) || is_il2cpp(modules);
}

bool Field::is_reference() const noexcept {
    switch (type_code) {
        case type_code::String:
        case type_code::Class:
        case type_code::Object:
        case type_code::SzArray:
        case type_code::Array:
        case type_code::GenericInstance:  // mostly classes (List<T>, Dictionary<K,V>); see resolve_path
            return true;
        default:
            return false;
    }
}

// ---- Client ---------------------------------------------------------------------------------------

std::unique_ptr<Client> Client::attach(const Process& process, const ModuleMap& modules,
                                       const std::filesystem::path& helper_dll, std::string* error) {
    std::string ignored;
    std::string& problem = error ? *error : ignored;
    if (!supported(modules)) {
        problem = "This isn't a Unity game (neither a Mono runtime nor GameAssembly.dll is loaded).";
        return nullptr;
    }
    auto helper = HelperConnection::load(process, modules, helper_dll, &problem);
    if (!helper) return nullptr;
    auto client = std::make_unique<Client>(std::move(helper));
    const auto info = client->ask("info", &problem);
    if (!info) return nullptr;
    client->runtime_ = info->substr(0, info->find(' '));
    client->il2cpp_ = info->ends_with(" il2cpp");
    client->pointerSize_ = process.pointer_size();
    // Obfuscated into ASCII gibberish? Judged from the game's own classes before anything is named.
    if (const auto all = client->assemblies(nullptr)) {
        std::vector<std::string> names;
        for (const auto& a : *all) {
            if (!a.name.starts_with("Assembly-CSharp")) continue;
            if (const auto reply = client->ask("types " + hex(a.image), nullptr)) {
                for (const auto& line : splitOn(*reply, '\n')) {
                    const auto cols = splitOn(line, '\t');
                    if (cols.size() >= 3) names.push_back(cols[2]);
                }
            }
        }
        client->rules_.ascii_gibberish = ascii_obfuscated(names);
    }
    return client;
}

std::string Client::show(const std::string& raw, NameKind kind, std::string_view type, std::string_view classKey) {
    const std::string stand = stand_in(raw, kind, type, rules_);
    if (stand == raw) return raw;
    std::string readable = stand;
    if (kind == NameKind::Class && !classKey.empty()) {
        if (const auto it = renames_.find(std::string(classKey)); it != renames_.end()) readable = it->second;
    }
    rawOf_.emplace(stand, raw);
    if (readable != stand) rawOf_[readable] = raw;
    shown_[raw] = readable;
    return readable;
}

namespace {

// A namespace with each part as its stand-in (never renamed).
std::string namespaceKey(const std::string& raw, const NameRules& rules) {
    std::string out;
    std::size_t start = 0;
    while (start <= raw.size() && !raw.empty()) {
        const auto dot = raw.find('.', start);
        if (start) out += '.';
        out += stand_in(raw.substr(start, dot == std::string::npos ? std::string::npos : dot - start), NameKind::Namespace, {}, rules);
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    return out;
}

bool identifier(std::string_view name) {
    if (name.empty() || std::isdigit(static_cast<unsigned char>(name[0]))) return false;
    return std::all_of(name.begin(), name.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; });
}

// A class's rename key ("Ns_X.Class_Y", "Outer+Class_Y"), not a field's or method's.
bool isClassKey(const std::string& key) {
    const auto cut = key.find_last_of(".+");
    const std::string last = cut == std::string::npos ? key : key.substr(cut + 1);
    return last.starts_with("Class_") && looksLikeStandIn(last);
}

}  // namespace

void Client::set_renames(std::map<std::string, std::string> renames) {
    if (renames == renames_) return;
    renames_ = std::move(renames);
    forgetNames();
}

void Client::set_other_alphabets(bool on) {
    if (rules_.other_alphabets == on) return;
    rules_.other_alphabets = on;
    rawOf_.clear();
    forgetNames();
}

void Client::forgetNames() {
    // Everything named is named again, and names given before no longer lead anywhere.
    types_.clear();
    classes_.clear();
    found_.clear();
    shown_.clear();
    for (auto it = rawOf_.begin(); it != rawOf_.end();) {
        it = looksLikeStandIn(it->first) ? std::next(it) : rawOf_.erase(it);
    }
}

std::string Client::memberName(const std::string& classKey, const std::string& memberKey, const std::string& raw) {
    std::string name = memberKey;
    if (memberKey != raw) {
        if (const auto it = renames_.find(classKey + "." + memberKey); it != renames_.end()) name = it->second;
        shown_[raw] = name;
    }
    return name;
}

std::optional<Client::RenameTarget> Client::rename_target(std::string_view text, std::string* error) {
    std::string t = is_path(text) ? path_body(text) : std::string(text);
    while (!t.empty() && t.back() == ' ') t.pop_back();
    while (!t.empty() && t.front() == ' ') t.erase(0, 1);
    auto fail = [&](const std::string& why) -> std::optional<RenameTarget> {
        if (error) *error = why;
        return std::nullopt;
    };
    RenameTarget target;
    if (const auto colon = t.rfind(':'); colon != std::string::npos) {
        const auto klass = find(t.substr(0, colon), error);
        if (!klass) return std::nullopt;
        ClassInfo owner;
        const auto m = method(*klass, t.substr(colon + 1), &owner);
        if (!m) return fail(klass->full_name + " has no method " + t.substr(colon + 1) + ".");
        if (m->key == m->raw_name) return fail(m->name + " isn't obfuscated: only obfuscated names can be renamed.");
        const ClassInfo& home = owner.handle ? owner : *klass;
        target = {home.key + "." + m->key, NameKind::Method, m->name, m->key, m->raw_name, home.handle};
        return target;
    }
    if (const auto klass = find(t, nullptr)) {
        const std::string stand = stand_in(klass->raw_name, NameKind::Class, {}, rules_);
        if (stand == klass->raw_name) return fail(klass->full_name + " isn't obfuscated: only obfuscated names can be renamed.");
        target = {klass->key, NameKind::Class, klass->name, stand, klass->raw_name, klass->handle};
        return target;
    }
    const auto dot = t.rfind('.');
    if (dot == std::string::npos) return fail("There's no class called " + t + " in the game.");
    const auto klass = find(t.substr(0, dot), error);
    if (!klass) return std::nullopt;
    ClassInfo owner;
    const auto f = field(*klass, t.substr(dot + 1), &owner);
    if (!f) return fail(klass->full_name + " has no field " + t.substr(dot + 1) + ".");
    if (f->key == f->raw_name) return fail(f->name + " isn't obfuscated: only obfuscated names can be renamed.");
    const ClassInfo& home = owner.handle ? owner : *klass;
    target = {home.key + "." + f->key, NameKind::Field, f->name, f->key, f->raw_name, home.handle};
    return target;
}

bool Client::check_new_name(const RenameTarget& target, std::string_view name, std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    if (name.empty()) return true;
    if (!identifier(name)) return fail("A name has letters, digits and _ only, and doesn't start with a digit.");
    if (looksLikeStandIn(name)) return fail(std::string(name) + " looks like one of MMOD's stand-ins; pick another name.");
    if (target.kind == NameKind::Class) {
        if (const auto all = assemblies(nullptr)) {
            for (const auto& a : *all) {
                const auto list = types(a.image, nullptr);
                if (!list) continue;
                for (const auto& t : *list) {
                    if (t.raw_name == target.raw) continue;
                    if (t.name == name || t.raw_name == name) return fail("There's already a class called " + std::string(name) + " (" + t.full_name + ").");
                }
            }
        }
        return true;
    }
    const auto klass = describe(target.klass, error);
    if (!klass) return false;
    for (const auto& f : klass->fields) {
        if (f.key != target.stand_in && (f.name == name || f.raw_name == name)) {
            return fail(klass->full_name + " already has a field called " + std::string(name) + ".");
        }
    }
    for (const auto& m : klass->methods) {
        if (m.key != target.stand_in && (m.name == name || m.raw_name == name)) {
            return fail(klass->full_name + " already has a method called " + std::string(name) + ".");
        }
    }
    return true;
}

std::string Client::showType(const std::string& raw) {
    // The key of the name so far ("Ns_X.Class_Y"), to find a class's new name.
    std::string key;
    return mapTypeParts(raw, [this, &key](std::string_view part, bool dot, char before) {
        const std::string stand = stand_in(part, dot ? NameKind::Namespace : NameKind::Class, {}, rules_);
        key = before == '.' || before == '+' ? key + before + stand : stand;
        if (dot) return show(std::string(part), NameKind::Namespace);
        std::string classKey = key;
        if (!renames_.contains(classKey)) {
            // IL2CPP writes nested classes Outer.Inner; their keys are Outer+Inner.
            if (const auto lastDot = classKey.rfind('.'); lastDot != std::string::npos) classKey[lastDot] = '+';
        }
        return show(std::string(part), NameKind::Class, {}, classKey);
    });
}

std::string Client::showNamespace(const std::string& raw) {
    if (raw.empty()) return {};
    std::string out;
    const auto parts = splitOn(raw, '.');
    for (std::size_t i = 0; i < parts.size(); ++i) out += (i ? "." : "") + show(parts[i], NameKind::Namespace);
    return out;
}

std::string Client::readable_text(std::string_view text) const {
    if (shown_.empty()) return std::string(text);
    return mapWords(text, [this](std::string_view word) {
        const auto it = shown_.find(std::string(word));
        return it == shown_.end() ? std::string(word) : it->second;
    });
}

std::string Client::readable_text(std::string_view text, const ClassInfo& klass) {
    // Member names are per class (obfuscators reuse them): this class's and its parents' first.
    std::map<std::string, std::string> members;
    std::optional<ClassInfo> c = klass;
    for (int depth = 0; c && depth < 32; ++depth) {
        for (const auto& f : c->fields) members.emplace(f.raw_name, f.name);
        for (const auto& m : c->methods) members.emplace(m.raw_name, m.name);
        c = c->parent ? describe(c->parent) : std::nullopt;
    }
    return mapWords(text, [&](std::string_view word) {
        const std::string w(word);
        if (const auto it = members.find(w); it != members.end()) return it->second;
        const auto it = shown_.find(w);
        return it == shown_.end() ? w : it->second;
    });
}

bool Client::rawParts(std::string_view text, std::string* out) const {
    bool known = true;
    *out = mapWords(text, [&](std::string_view word) {
        if (const auto it = rawOf_.find(std::string(word)); it != rawOf_.end()) return it->second;
        // A class's new name: back to its stand-in, then to the game's name.
        for (const auto& [key, name] : renames_) {
            if (name != word || !isClassKey(key)) continue;
            const auto cut = key.find_last_of(".+");
            const std::string stand = cut == std::string::npos ? key : key.substr(cut + 1);
            if (const auto it = rawOf_.find(stand); it != rawOf_.end()) return it->second;
            known = false;
        }
        if (looksLikeStandIn(word)) known = false;
        return std::string(word);
    });
    return known;
}

std::string Client::raw_class_name(std::string_view text) {
    std::string raw;
    if (rawParts(text, &raw)) return raw;
    // A stand-in from an earlier session: list every class, which names them all.
    if (const auto all = assemblies(nullptr)) {
        for (const auto& a : *all) types(a.image, nullptr);
    }
    rawParts(text, &raw);
    return raw;
}

std::optional<std::string> Client::ask(const std::string& request, std::string* error) {
    std::string problem;
    const auto reply = helper_->request("mono " + request, &problem, std::chrono::seconds(30));
    if (!reply) {
        if (error) *error = problem;
        return std::nullopt;
    }
    if (reply->starts_with("error ")) {
        if (error) {
            std::string text = reply->substr(6);
            if (!text.empty()) text[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(text[0])));
            *error = text + ".";
        }
        return std::nullopt;
    }
    if (reply->starts_with("ok\n")) return reply->substr(3);
    if (reply->starts_with("ok ")) return reply->substr(3);
    if (*reply == "ok") return std::string();
    if (error) *error = "Unexpected answer from the helper: " + reply->substr(0, 80);
    return std::nullopt;
}

namespace {

// "N\t<id>\t<name>\t<active>\t<children>\t<position>\t<scale>" lines (and "S\t<scene>", "+\t<more>").
std::vector<SceneNode> sceneNodes(const std::string& text, int* more) {
    std::vector<SceneNode> out;
    std::string scene;
    std::size_t at = 0;
    while (at < text.size()) {
        auto end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(at, end - at);
        at = end + 1;
        std::vector<std::string> f;
        for (std::size_t p = 0;;) {
            const auto tab = line.find('\t', p);
            f.push_back(line.substr(p, tab == std::string::npos ? std::string::npos : tab - p));
            if (tab == std::string::npos) break;
            p = tab + 1;
        }
        if (f[0] == "S" && f.size() >= 2) {
            scene = f[1];
        } else if (f[0] == "+" && f.size() >= 2) {
            if (more) *more = std::atoi(f[1].c_str());
        } else if (f[0] == "N" && f.size() >= 7) {
            SceneNode n;
            n.id = static_cast<std::int32_t>(std::strtol(f[1].c_str(), nullptr, 10));
            n.name = f[2];
            n.active = f[3] == "1";
            n.children = std::atoi(f[4].c_str());
            n.position = f[5] == "-" ? std::string() : f[5];
            n.scale = f[6] == "-" ? std::string() : f[6];
            n.scene = scene;
            out.push_back(std::move(n));
        }
    }
    return out;
}

}  // namespace

std::optional<std::vector<SceneNode>> Client::scene_roots(std::string* error, int* more) {
    if (more) *more = 0;
    const auto reply = ask("scene roots", error);
    if (!reply) return std::nullopt;
    return sceneNodes(*reply, more);
}

std::optional<std::vector<SceneNode>> Client::scene_children(std::int32_t id, std::string* error) {
    const auto reply = ask("scene children\t" + std::to_string(id), error);
    if (!reply) return std::nullopt;
    return sceneNodes(*reply, nullptr);
}

std::optional<std::vector<SceneNode>> Client::scene_walk(int levels, int most, int ms, std::string* error, bool* cut) {
    const auto reply = ask("scene walk\t" + std::to_string(levels) + "\t" + std::to_string(most) + "\t" + std::to_string(ms), error);
    if (!reply) return std::nullopt;
    int more = 0;
    auto nodes = sceneNodes(*reply, &more);
    if (cut) *cut = more > 0;
    return nodes;
}

std::optional<std::vector<SceneNode>> Client::scene_tagged(std::string_view tag, std::string* error) {
    if (tag.empty() || tag.find_first_of("\t\r\n") != std::string_view::npos) {
        if (error) *error = "Give a tag.";
        return std::nullopt;
    }
    const auto reply = ask("scene tagged\t" + std::string(tag), error);
    if (!reply) return std::nullopt;
    return sceneNodes(*reply, nullptr);
}

std::optional<SceneNode> Client::scene_main_camera(std::string* error) {
    const auto reply = ask("scene maincamera", error);
    if (!reply) return std::nullopt;
    auto nodes = sceneNodes(*reply, nullptr);
    if (nodes.empty()) {
        if (error) *error = "There's no main camera.";
        return std::nullopt;
    }
    return nodes.front();
}

std::optional<SceneNode> Client::scene_root(std::int32_t id, std::string* error) {
    const auto reply = ask("scene root\t" + std::to_string(id), error);
    if (!reply) return std::nullopt;
    auto nodes = sceneNodes(*reply, nullptr);
    if (nodes.empty()) {
        if (error) *error = "That object can't be read.";
        return std::nullopt;
    }
    return nodes.front();
}

std::optional<SceneNode> Client::scene_player(std::string* error) {
    std::string e;
    // Games often tag their player "Player".
    if (const auto tagged = scene_tagged("Player", &e)) {
        std::vector<SceneNode> shown;
        for (const auto& n : *tagged) {
            if (n.active) shown.push_back(n);
        }
        if (shown.size() == 1) return shown.front();
    }
    // Otherwise what the main camera is part of (first-person and many third-person games keep the
    // camera inside the player).
    if (const auto camera = scene_main_camera(&e)) {
        const auto root = scene_root(camera->id, &e);
        if (root && root->id != camera->id) return root;
        // A camera of its own that follows the player (first person): the top-level object right
        // under it, within 2 m to the side and 3 m down.
        double cx = 0, cy = 0, cz = 0;
        if (std::sscanf(camera->position.c_str(), "%lf,%lf,%lf", &cx, &cy, &cz) == 3) {
            std::optional<SceneNode> best;
            double bestDistance = 0;
            if (const auto roots = scene_roots(&e)) {
                for (const auto& n : *roots) {
                    double x = 0, y = 0, z = 0;
                    if (n.id == camera->id || !n.active || std::sscanf(n.position.c_str(), "%lf,%lf,%lf", &x, &y, &z) != 3) continue;
                    const double side = std::hypot(x - cx, z - cz);
                    if (side > 2 || y > cy + 0.3 || y < cy - 3) continue;
                    if (!best || side < bestDistance) {
                        best = n;
                        bestDistance = side;
                    }
                }
            }
            if (best) return best;
        }
    }
    if (error) {
        *error = "MMOD couldn't tell which object is the player here (nothing is tagged Player and the camera isn't part "
                 "of anything).";
    }
    return std::nullopt;
}

std::optional<std::array<double, 3>> Client::scene_ray(const std::array<double, 3>& from, const std::array<double, 3>& direction,
                                                       double most, std::string* error, bool* missed) {
    if (missed) *missed = false;
    char text[256];
    std::snprintf(text, sizeof text, "scene ray\t%.9g,%.9g,%.9g\t%.9g,%.9g,%.9g\t%.9g", from[0], from[1], from[2], direction[0],
                  direction[1], direction[2], most);
    const auto reply = ask(text, error);
    if (!reply) return std::nullopt;
    std::array<double, 3> at{};
    if (*reply == "none" || std::sscanf(reply->c_str(), "%lf,%lf,%lf", &at[0], &at[1], &at[2]) != 3) {
        if (missed) *missed = true;
        if (error) *error = "Nothing solid there.";
        return std::nullopt;
    }
    return at;
}

std::optional<Client::MapCamera> Client::map_camera_start(int width, int height, std::string_view at, double fov,
                                                          double far_clip, std::string* error) {
    char numbers[64];
    std::snprintf(numbers, sizeof numbers, "%.6g\t%.6g", fov, far_clip);
    const auto reply = ask("scene camera\t" + std::to_string(width) + "\t" + std::to_string(height) + "\t" + std::string(at) +
                               "\t" + numbers,
                           error);
    if (!reply) return std::nullopt;
    MapCamera camera;
    if (std::sscanf(reply->c_str(), "%d %d %d", &camera.object, &camera.picture, &camera.camera) != 3 || !camera.object) {
        if (error) *error = "The helper's answer wasn't understood: " + *reply;
        return std::nullopt;
    }
    return camera;
}

bool Client::map_camera_draw(const MapCamera& camera, bool raw, std::string* error) {
    return ask("scene camdraw\t" + std::to_string(camera.camera) + (raw ? "\traw" : ""), error).has_value();
}

bool Client::map_camera_enable(const MapCamera& camera, bool on, std::string* error) {
    return ask("scene camenable\t" + std::to_string(camera.camera) + "\t" + (on ? "1" : "0"), error).has_value();
}

std::optional<Client::FreeCamera> Client::free_camera_start(bool pause, std::string* error) {
    const auto reply = ask(std::string("scene freecam\ton") + (pause ? "\tpause" : ""), error);
    if (!reply) return std::nullopt;
    FreeCamera camera;
    char scale[32] = {};
    const int read = std::sscanf(reply->c_str(), "%d %lf,%lf,%lf %lf,%lf,%lf,%lf %31s %d %lf", &camera.object, &camera.at[0],
                                 &camera.at[1], &camera.at[2], &camera.rotation[0], &camera.rotation[1], &camera.rotation[2],
                                 &camera.rotation[3], scale, &camera.camera, &camera.fov);
    if (read < 9 || !camera.object) {
        if (error) *error = "The helper's answer wasn't understood: " + *reply;
        return std::nullopt;
    }
    camera.time_scale = scale;
    return camera;
}

bool Client::free_camera_move(const FreeCamera& camera, const std::array<double, 3>& at, const std::array<double, 4>& rotation,
                              std::string* error) {
    char text[256];
    std::snprintf(text, sizeof text, "scene freecam\tmove\t%d\t%.9g,%.9g,%.9g\t%.9g,%.9g,%.9g,%.9g", camera.object, at[0], at[1], at[2],
                  rotation[0], rotation[1], rotation[2], rotation[3]);
    return ask(text, error).has_value();
}

bool Client::free_camera_stop(const FreeCamera& camera, std::string* error) {
    if (!camera.dof_profile.empty()) {
        // The volume goes with the camera's object; its profile (an asset MMOD made) on its own.
        std::string ignored;
        call("UnityEngine.Object:Destroy(UnityEngine.Object)", {camera.dof_profile}, &ignored);
    }
    return ask("scene freecam\toff\t" + std::to_string(camera.object) + "\t" + camera.time_scale, error).has_value();
}

bool Client::free_camera_fov(const FreeCamera& camera, double degrees, std::string* error) {
    if (!camera.camera) {
        if (error) *error = "This free camera's view can't be changed (MMOD's helper in the game is older).";
        return false;
    }
    char text[96];
    std::snprintf(text, sizeof text, "scene freecam\tfov\t%d\t%.9g", camera.camera, degrees);
    return ask(text, error).has_value();
}

namespace {

constexpr const char* kUrpCameraData = "UnityEngine.Rendering.Universal.UniversalAdditionalCameraData";
constexpr const char* kFreeCameraName = "MMOD free camera";  // the helper's name for its object

Address objectIn(const std::string& text) {
    return text.starts_with("object:") ? std::strtoull(text.c_str() + 7, nullptr, 16) : 0;
}

}  // namespace

// Where an object's field (its own or inherited) is, 0 if it has none by that name.
static Address fieldOf(Client& client, const std::string& object, std::string_view name) {
    const Address o = objectIn(object);
    if (!o) return 0;
    std::string why;
    const auto k = client.object_class(o, &why);
    if (!k) return 0;
    for (const auto& f : client.all_fields(*k)) {
        if (!f.is_static() && f.name == name) return o + f.offset;
    }
    return 0;
}

bool Client::free_camera_match_pipeline(const Process& process, FreeCamera& camera, std::string* error) {
    if (!camera.pipeline.empty()) return true;
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    std::string why, mainCam, mainData, ours;
    if (!call("UnityEngine.Camera:get_main", {}, &why, &mainCam) || mainCam.empty()) {
        return fail("The game has no main camera to copy from" + (why.empty() ? std::string(".") : " (" + why + ")."));
    }
    if (!call_on(process, mainCam, "UnityEngine.Component:GetComponent(System.Type)", {kUrpCameraData}, &why, &mainData) ||
        mainData.empty()) {
        return fail("This game isn't drawn with URP (Unity's Universal Render Pipeline).");
    }
    if (!call_on(process, kFreeCameraName, "UnityEngine.GameObject:GetComponent(System.Type)", {kUrpCameraData}, &why, &ours) ||
        ours.empty()) {
        ours.clear();
        if (!call_on(process, kFreeCameraName, "UnityEngine.GameObject:AddComponent(System.Type)", {kUrpCameraData}, &why, &ours) ||
            ours.empty()) {
            return fail("The free camera's URP settings can't be added: " + why);
        }
    }
    const std::string cls = std::string(kUrpCameraData) + ":";
    // True/false settings, as the game's camera has them (each one only where this URP has it).
    for (const char* name : {"renderPostProcessing", "stopNaN", "dithering", "renderShadows"}) {
        const auto value = call_on(process, mainData, cls + "get_" + name, {}, &why);
        if (value && (*value == "True" || *value == "False")) {
            call_on(process, ours, cls + "set_" + name, {*value == "True" ? "true" : "false"}, &why);
        }
    }
    // Numbers kept in fields: anti-aliasing (and its quality), and the layers effects come from.
    for (const auto& [field, setter] : {std::pair{"m_Antialiasing", "set_antialiasing"},
                                        std::pair{"m_AntialiasingQuality", "set_antialiasingQuality"}}) {
        if (const Address at = fieldOf(*this, mainData, field)) {
            if (const auto v = process.read<std::int32_t>(at)) call_on(process, ours, cls + setter, {std::to_string(*v)}, &why);
        }
    }
    std::int32_t mask = 1;  // URP's default: the Default layer
    if (const Address at = fieldOf(*this, mainData, "m_VolumeLayerMask")) mask = process.read<std::int32_t>(at).value_or(1);
    call_on(process, ours, cls + "set_volumeLayerMask", {std::to_string(mask)}, &why);
    camera.pipeline = ours;
    camera.volume_mask = mask;
    return true;
}

bool Client::free_camera_depth_of_field(Process& process, FreeCamera& camera, double focus, double fstop,
                                        std::string* error) {
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    std::string why;
    auto setMode = [&](std::int32_t mode) {  // DepthOfFieldMode: 0 off, 1 Gaussian, 2 Bokeh
        const Address param = process.read_pointer(fieldOf(*this, camera.dof, "mode")).value_or(0);
        char text[32];
        std::snprintf(text, sizeof text, "object:%llX", static_cast<unsigned long long>(param));
        const Address value = param ? fieldOf(*this, text, "m_Value") : 0;
        return value && process.write(value, mode);
    };
    if (focus <= 0) {
        if (camera.dof.empty()) return true;
        return setMode(0) || fail("The depth of field can't be switched off.");
    }
    if (camera.dof.empty()) {
        std::string urp;
        if (!free_camera_match_pipeline(process, camera, &urp)) {
            return fail("Depth of field for Unity's free camera works in games drawn with URP (Unity's Universal "
                        "Render Pipeline): " + urp);
        }
        if (camera.volume_mask == 0) return fail("The game's camera takes no effects (volumes) from any layer.");
        // The volume goes on the free camera's own object, on a layer the camera takes effects from
        // (a camera object's layer doesn't change what it draws).
        int layer = 0;
        while (!(camera.volume_mask & (1 << layer))) ++layer;
        call_on(process, kFreeCameraName, "UnityEngine.GameObject:set_layer", {std::to_string(layer)}, &why);
        std::string volume, profile, dof;
        // A step that fails takes out what was made before it (so the next try starts clean).
        auto undo = [&](const std::string& why) {
            std::string ignored;
            for (const std::string* made : {&volume, &profile}) {
                if (!made->empty()) call("UnityEngine.Object:Destroy(UnityEngine.Object)", {*made}, &ignored);
            }
            camera.dof_volume.clear();
            camera.dof_profile.clear();
            return fail(why);
        };
        if (!call_on(process, kFreeCameraName, "UnityEngine.GameObject:AddComponent(System.Type)",
                     {"UnityEngine.Rendering.Volume"}, &why, &volume) || volume.empty()) {
            return fail("Can't add a volume to the free camera: " + why);
        }
        if (!call("UnityEngine.ScriptableObject:CreateInstance(System.Type)", {"UnityEngine.Rendering.VolumeProfile"}, &why, &profile) ||
            profile.empty()) {
            profile.clear();
            return undo("Can't make a volume profile: " + why);
        }
        camera.dof_volume = volume;
        camera.dof_profile = profile;
        if (!call_on(process, volume, "UnityEngine.Rendering.Volume:set_profile", {profile}, &why)) {
            return undo("Can't give the volume its profile: " + why);
        }
        if (!call_on(process, profile, "UnityEngine.Rendering.VolumeProfile:Add(System.Type,System.Boolean)",
                     {"UnityEngine.Rendering.Universal.DepthOfField", "true"}, &why, &dof) || dof.empty()) {
            return undo("Can't add depth of field to the profile: " + why);
        }
        camera.dof = dof;
        // Everywhere, and ahead of the game's own volumes (which may switch depth of field off).
        if (const Address global = fieldOf(*this, volume, "isGlobal")) process.write(global, std::uint8_t{1});
        if (!call_on(process, volume, "UnityEngine.Rendering.Volume:set_priority", {"1000"}, &why)) {
            if (const Address priority = fieldOf(*this, volume, "priority")) process.write(priority, 1000.0f);
        }
    }
    if (!setMode(2)) return fail("The depth of field's mode can't be set.");
    auto set = [&](const char* field, double value) {
        const Address param = process.read_pointer(fieldOf(*this, camera.dof, field)).value_or(0);
        if (!param) return false;
        char at[32], text[32];
        std::snprintf(at, sizeof at, "object:%llX", static_cast<unsigned long long>(param));
        std::snprintf(text, sizeof text, "%.6g", value);
        // The parameter's own class (MinFloatParameter, ClampedFloatParameter) has its value setter.
        const auto k = object_class(param, &why);
        return k && call_on(process, at, k->full_name + ":set_value", {text}, &why).has_value();
    };
    if (!set("focusDistance", focus) || !set("aperture", std::clamp(fstop, 1.0, 32.0)) || !set("focalLength", 85)) {
        return fail("The depth of field can't be set: " + why);
    }
    return true;
}

std::optional<std::array<double, 4>> Client::sun_rotation(std::string* error) {
    const auto reply = ask("scene sun\tget", error);
    if (!reply) return std::nullopt;
    std::array<double, 4> q{};
    if (std::sscanf(reply->c_str(), "%lf,%lf,%lf,%lf", &q[0], &q[1], &q[2], &q[3]) != 4) {
        if (error) *error = "The helper's answer wasn't understood: " + *reply;
        return std::nullopt;
    }
    return q;
}

bool Client::set_sun_rotation(const std::array<double, 4>& q, std::string* error) {
    char text[160];
    std::snprintf(text, sizeof text, "scene sun\tset\t%.9g,%.9g,%.9g,%.9g", q[0], q[1], q[2], q[3]);
    return ask(text, error).has_value();
}

bool Client::map_camera_stop(const MapCamera& camera, std::string* error) {
    return ask("scene uncamera\t" + std::to_string(camera.object) + "\t" + std::to_string(camera.picture), error).has_value();
}

std::optional<SceneNode> Client::scene_object(std::int32_t id, std::string* error) {
    const auto reply = ask("scene get\t" + std::to_string(id), error);
    if (!reply) return std::nullopt;
    auto nodes = sceneNodes(*reply, nullptr);
    if (nodes.empty()) {
        if (error) *error = "That object can't be read.";
        return std::nullopt;
    }
    return nodes.front();
}

std::optional<std::vector<SceneNode>> Client::scene_prefabs(std::string_view text, int most, std::string* error) {
    std::string clean(text);
    for (char& c : clean) {
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    }
    const auto reply = ask("scene prefabs\t" + clean + "\t" + std::to_string(most), error);
    if (!reply) return std::nullopt;
    return sceneNodes(*reply, nullptr);
}

std::optional<SceneNode> Client::scene_spawn(std::int32_t id, double metres, std::string* error) {
    char distance[32];
    std::snprintf(distance, sizeof distance, "%.3f", metres);
    const auto reply = ask("scene spawn\t" + std::to_string(id) + "\t" + distance, error);
    if (!reply) return std::nullopt;
    auto nodes = sceneNodes(*reply, nullptr);
    if (nodes.empty()) {
        if (error) *error = "The copy can't be read.";
        return std::nullopt;
    }
    return nodes.front();
}

std::optional<SceneNode> Client::scene_load(std::string_view path, std::string* error) {
    if (path.empty() || path.find_first_of("\t\r\n") != std::string_view::npos) {
        if (error) *error = "That isn't a Resources path.";
        return std::nullopt;
    }
    const auto reply = ask("scene load\t" + std::string(path), error);
    if (!reply) return std::nullopt;
    auto nodes = sceneNodes(*reply, nullptr);
    if (nodes.empty()) {
        if (error) *error = "The loaded prefab can't be read.";
        return std::nullopt;
    }
    return nodes.front();
}

bool Client::scene_destroy(std::int32_t id, std::string* error) {
    return ask("scene destroy\t" + std::to_string(id), error).has_value();
}

std::optional<std::vector<std::pair<Address, std::string>>> Client::scene_components(std::int32_t id, std::string* error) {
    const auto reply = ask("scene components\t" + std::to_string(id), error);
    if (!reply) return std::nullopt;
    std::vector<std::pair<Address, std::string>> out;
    std::size_t at = 0;
    while (at < reply->size()) {
        auto end = reply->find('\n', at);
        if (end == std::string::npos) end = reply->size();
        const std::string line = reply->substr(at, end - at);
        at = end + 1;
        if (line.rfind("C\t", 0) != 0) continue;
        const auto tab = line.find('\t', 2);
        if (tab == std::string::npos) continue;
        out.emplace_back(static_cast<Address>(std::strtoull(line.substr(2, tab - 2).c_str(), nullptr, 16)), line.substr(tab + 1));
    }
    return out;
}

std::optional<std::string> Client::scene_set(std::int32_t id, std::string_view field, std::string_view value,
                                             std::string* error) {
    const auto plain = [](std::string_view t) { return !t.empty() && t.find_first_of("\t\r\n") == std::string_view::npos; };
    if (!plain(field) || !plain(value)) {
        if (error) *error = "Give a field and a value.";
        return std::nullopt;
    }
    return ask("scene set\t" + std::to_string(id) + "\t" + std::string(field) + "\t" + std::string(value), error);
}

std::optional<std::vector<Assembly>> Client::assemblies(std::string* error) {
    if (assemblies_) return assemblies_;
    const auto reply = ask("assemblies", error);
    if (!reply) return std::nullopt;
    std::vector<Assembly> list;
    for (const auto& line : splitOn(*reply, '\n')) {
        const auto cols = splitOn(line, '\t');
        if (cols.size() < 3) continue;
        list.push_back({hexNumber(cols[0]), assemblyName(cols[1]), cols[2]});
    }
    // The game's own code first, then the rest by name.
    std::stable_sort(list.begin(), list.end(), [](const Assembly& a, const Assembly& b) {
        const bool ga = a.name.starts_with("Assembly-CSharp");
        const bool gb = b.name.starts_with("Assembly-CSharp");
        if (ga != gb) return ga;
        return lower(a.name) < lower(b.name);
    });
    assemblies_ = std::move(list);
    return assemblies_;
}

std::optional<Assembly> Client::assembly(std::string_view name, std::string* error) {
    const auto all = assemblies(error);
    if (!all) return std::nullopt;
    const std::string wanted = lower(name);
    for (const auto& a : *all) {
        if (lower(a.name) == wanted) return a;
    }
    if (error) *error = "There's no assembly called " + std::string(name) + " in the game.";
    return std::nullopt;
}

std::optional<std::vector<TypeEntry>> Client::types(Address image, std::string* error) {
    if (const auto it = types_.find(image); it != types_.end()) return it->second;
    const auto reply = ask("types " + hex(image), error);
    if (!reply) return std::nullopt;
    std::vector<TypeEntry> list;
    std::map<std::uint32_t, std::size_t> byToken;
    for (const auto& line : splitOn(*reply, '\n')) {
        const auto cols = splitOn(line, '\t');
        if (cols.size() < 5) continue;
        TypeEntry t;
        t.token = static_cast<std::uint32_t>(hexNumber(cols[0]));
        t.raw_ns = cols[1];
        t.raw_name = cols[2];
        t.ns = showNamespace(t.raw_ns);
        t.key = stand_in(t.raw_name, NameKind::Class, {}, rules_);  // the simple name for now
        t.enclosing = static_cast<std::uint32_t>(hexNumber(cols[3]));
        t.flags = static_cast<std::uint32_t>(hexNumber(cols[4]));
        byToken[t.token] = list.size();
        list.push_back(std::move(t));
    }
    // Keys, then names (a class's new name is found by its key): nested classes as Outer+Inner,
    // in the outer class's namespace.
    std::vector<std::string> simpleKeys;
    for (const auto& t : list) simpleKeys.push_back(t.key);
    auto chain = [&](const TypeEntry& t, auto&& part, std::string* ns, std::string* rawNs) {
        std::string out = part(t);
        *ns = t.ns;
        *rawNs = t.raw_ns;
        std::uint32_t outer = t.enclosing;
        for (int depth = 0; outer && depth < 16; ++depth) {
            const auto it = byToken.find(outer);
            if (it == byToken.end()) break;
            out = part(list[it->second]) + "+" + out;
            *ns = list[it->second].ns;
            *rawNs = list[it->second].raw_ns;
            outer = list[it->second].enclosing;
        }
        return out;
    };
    std::vector<std::string> keys;
    for (const auto& t : list) {
        std::string ns, rawNs;
        const std::string keyName = chain(t, [&](const TypeEntry& e) { return simpleKeys[&e - list.data()]; }, &ns, &rawNs);
        keys.push_back(rawNs.empty() ? keyName : namespaceKey(rawNs, rules_) + "." + keyName);
    }
    for (std::size_t i = 0; i < list.size(); ++i) list[i].name = show(list[i].raw_name, NameKind::Class, {}, keys[i]);
    for (std::size_t i = 0; i < list.size(); ++i) {
        auto& t = list[i];
        std::string ns, rawNs;
        const std::string name = chain(t, [](const TypeEntry& e) { return e.name; }, &ns, &rawNs);
        const std::string rawName = chain(t, [](const TypeEntry& e) { return e.raw_name; }, &ns, &rawNs);
        t.full_name = ns.empty() ? name : ns + "." + name;
        t.raw_full_name = rawNs.empty() ? rawName : rawNs + "." + rawName;
    }
    for (std::size_t i = 0; i < list.size(); ++i) list[i].key = keys[i];
    types_[image] = list;
    return list;
}

std::optional<ClassInfo> Client::parseClass(const std::string& reply, std::string* error) {
    ClassInfo c;
    bool header = false;
    for (const auto& line : splitOn(reply, '\n')) {
        const auto cols = splitOn(line, '\t');
        if (cols.empty()) continue;
        if (cols[0] == "C" && cols.size() >= 13) {
            header = true;
            c.handle = hexNumber(cols[1]);
            c.image = hexNumber(cols[2]);
            c.token = static_cast<std::uint32_t>(hexNumber(cols[3]));
            c.raw_ns = cols[4];
            c.raw_name = cols[5];
            c.ns = showNamespace(c.raw_ns);
            c.name = c.raw_name;  // named below, once its key is known
            c.outer = hexNumber(cols[6]);
            c.parent = hexNumber(cols[7]);
            c.instance_size = static_cast<std::uint32_t>(hexNumber(cols[8]));
            c.value_type = cols[9] == "1";
            c.vtable = hexNumber(cols[10]);
            c.static_data = hexNumber(cols[11]);
            c.assembly = assemblyName(cols[12]);
        } else if (cols[0] == "F" && cols.size() >= 7) {
            Field f;
            f.raw_name = cols[1];
            f.type_name = showType(cols[2]);
            f.key = stand_in(f.raw_name, NameKind::Field, readable_type(cols[2], rules_), rules_);  // named below
            f.type_code = static_cast<int>(hexNumber(cols[3]));
            // IntPtr/UIntPtr are 4 bytes in 32-bit games: read and written as such.
            if (pointerSize_ == 4 && f.type_code == type_code::IntPtr) f.type_code = type_code::I4;
            if (pointerSize_ == 4 && f.type_code == type_code::UIntPtr) f.type_code = type_code::U4;
            f.offset = static_cast<std::uint32_t>(hexNumber(cols[4]));
            f.flags = static_cast<std::uint32_t>(hexNumber(cols[5]));
            f.type_class = hexNumber(cols[6]);
            c.fields.push_back(std::move(f));
        } else if (cols[0] == "M" && cols.size() >= 7) {
            Method m;
            m.handle = hexNumber(cols[1]);
            m.raw_name = cols[2];
            m.key = stand_in(m.raw_name, NameKind::Method, {}, rules_);  // named below
            m.signature = showType(cols[3]);
            m.flags = static_cast<std::uint32_t>(hexNumber(cols[4]));
            m.params = static_cast<std::uint32_t>(hexNumber(cols[5]));
            m.return_type = showType(cols[6]);
            if (cols.size() >= 8 && !cols[7].empty()) m.param_names = splitOn(cols[7], ',');
            for (std::size_t i = 0; i < m.param_names.size(); ++i) {
                if (is_obfuscated(m.param_names[i], rules_)) m.param_names[i] = "arg" + std::to_string(i + 1);
            }
            c.methods.push_back(std::move(m));
        }
    }
    if (!header) {
        if (error) *error = "Unexpected answer from the helper about a class.";
        return std::nullopt;
    }
    std::optional<ClassInfo> outer;
    if (c.outer && c.outer != c.handle) {
        classes_[c.handle] = c;  // (in case of a loop)
        outer = describe(c.outer);
    }
    const std::string keyName = stand_in(c.raw_name, NameKind::Class, {}, rules_);
    c.key = outer ? outer->key + "+" + keyName : c.raw_ns.empty() ? keyName : namespaceKey(c.raw_ns, rules_) + "." + keyName;
    c.name = show(c.raw_name, NameKind::Class, {}, c.key);
    if (outer) {
        c.full_name = outer->full_name + "+" + c.name;
        c.raw_full_name = outer->raw_full_name + "+" + c.raw_name;
    } else {
        c.full_name = c.ns.empty() ? c.name : c.ns + "." + c.name;
        c.raw_full_name = c.raw_ns.empty() ? c.raw_name : c.raw_ns + "." + c.raw_name;
    }
    for (auto& f : c.fields) f.name = memberName(c.key, f.key, f.raw_name);
    for (auto& m : c.methods) m.name = memberName(c.key, m.key, m.raw_name);
    classes_[c.handle] = c;
    return c;
}

std::optional<ClassInfo> Client::class_at(Address image, std::uint32_t token, std::string* error) {
    const auto reply = ask("class " + hex(image) + "\t" + hex(token), error);
    if (!reply) return std::nullopt;
    return parseClass(*reply, error);
}

std::optional<ClassInfo> Client::describe(Address klass, std::string* error) {
    // A class the game hadn't set up yet (no vtable, or static fields without their memory) is
    // asked about again; everything else comes from the cache.
    if (const auto it = classes_.find(klass); it != classes_.end()) {
        const ClassInfo& c = it->second;
        const bool open = c.raw_name.find('`') != std::string::npos;
        const bool statics = std::any_of(c.fields.begin(), c.fields.end(), [](const Field& f) {
            return f.is_static() && !f.is_const() && !f.is_thread_static();
        });
        if ((c.vtable || open) && (c.static_data || !statics)) return c;
    }
    const auto reply = ask("describe " + hex(klass), error);
    if (!reply) return std::nullopt;
    return parseClass(*reply, error);
}

std::optional<ClassInfo> Client::object_class(Address object, std::string* error) {
    const auto reply = ask("object-class " + hex(object), error);
    if (!reply) return std::nullopt;
    return parseClass(*reply, error);
}

std::optional<ClassInfo> Client::find(std::string_view full_name, std::string* error, std::string_view assembly_name) {
    std::string name(full_name);
    while (!name.empty() && name.back() == ' ') name.pop_back();
    while (!name.empty() && name.front() == ' ') name.erase(0, 1);
    if (name.empty()) {
        if (error) *error = "No class name given.";
        return std::nullopt;
    }
    const std::string asked = name;
    name = raw_class_name(name);  // stand-ins back to the game's own names
    const std::string key = std::string(assembly_name) + "|" + name;
    if (const auto it = found_.find(key); it != found_.end()) return describe(it->second, error);

    Address image = 0;
    if (!assembly_name.empty()) {
        const auto a = assembly(assembly_name, error);
        if (!a) return std::nullopt;
        image = a->image;
    }
    // Namespace.Name (nested: Namespace.Outer+Inner, which Mono calls Outer/Inner).
    const auto plus = name.find('+');
    const std::string outerPart = name.substr(0, plus);
    const auto dot = outerPart.rfind('.');
    if (dot != std::string::npos) {
        std::string ns = name.substr(0, dot);
        std::string simple = name.substr(dot + 1);
        std::replace(simple.begin(), simple.end(), '+', '/');
        std::string request = "find " + ns + "\t" + simple;
        if (image) request += "\t" + hex(image);
        if (const auto reply = ask(request, nullptr)) {
            auto c = parseClass(*reply, error);
            if (c) found_[key] = c->handle;
            return c;
        }
    }
    // Otherwise by its full name in the assemblies' lists (a class without a namespace, or a
    // name without its namespace if only one class has it).
    std::vector<std::pair<Assembly, TypeEntry>> exact;
    std::vector<std::pair<Assembly, TypeEntry>> bySimpleName;
    const auto all = assemblies(error);
    if (!all) return std::nullopt;
    for (const auto& a : *all) {
        if (image && a.image != image) continue;
        const auto list = types(a.image, nullptr);
        if (!list) continue;
        for (const auto& t : *list) {
            if (t.raw_full_name == name) exact.emplace_back(a, t);
            const auto lastDot = t.raw_full_name.rfind('.');
            const std::string simple = lastDot == std::string::npos ? t.raw_full_name : t.raw_full_name.substr(lastDot + 1);
            if (simple == name) bySimpleName.emplace_back(a, t);
        }
        // Stop at the game's own code if the class is there.
        if (!exact.empty() && a.name.starts_with("Assembly-CSharp")) break;
    }
    const auto& pick = !exact.empty() ? exact : bySimpleName;
    if (pick.empty()) {
        if (error) *error = "There's no class called " + asked + " in the game.";
        return std::nullopt;
    }
    if (pick.size() > 1 && exact.empty()) {
        std::string names;
        for (std::size_t i = 0; i < pick.size() && i < 5; ++i) names += (i ? ", " : "") + pick[i].second.full_name;
        if (error) *error = "More than one class is called " + asked + " (" + names + "); give the full name.";
        return std::nullopt;
    }
    auto c = class_at(pick[0].first.image, pick[0].second.token, error);
    if (c) found_[key] = c->handle;
    return c;
}

std::vector<std::pair<Assembly, TypeEntry>> Client::search(std::string_view text, std::size_t max,
                                                           std::string_view assembly_name) {
    std::vector<std::pair<Assembly, TypeEntry>> out;
    const std::string wanted = lower(text);
    const auto all = assemblies(nullptr);
    if (!all) return out;
    for (const auto& a : *all) {
        if (!assembly_name.empty() && lower(a.name) != lower(assembly_name)) continue;
        const auto list = types(a.image, nullptr);
        if (!list) continue;
        for (const auto& t : *list) {
            if (t.raw_name.starts_with('<')) continue;  // compiler-made (closures, iterators)
            if (lower(t.full_name).find(wanted) == std::string::npos &&
                lower(t.raw_full_name).find(wanted) == std::string::npos) {
                continue;
            }
            out.emplace_back(a, t);
            if (out.size() >= max) return out;
        }
    }
    return out;
}

bool Client::holds_reference(const Field& field) {
    if (field.type_code == type_code::GenericInstance && field.type_class) {
        if (const auto c = describe(field.type_class)) return !c->value_type;
    }
    return field.is_reference();
}

std::vector<Field> Client::all_fields(const ClassInfo& klass) {
    std::vector<const ClassInfo*> chain;
    std::vector<ClassInfo> parents;
    parents.reserve(32);
    Address parent = klass.parent;
    for (int depth = 0; parent && depth < 32; ++depth) {
        const auto p = describe(parent);
        if (!p) break;
        parents.push_back(*p);
        parent = p->parent;
    }
    std::vector<Field> out;
    for (auto it = parents.rbegin(); it != parents.rend(); ++it) out.insert(out.end(), it->fields.begin(), it->fields.end());
    out.insert(out.end(), klass.fields.begin(), klass.fields.end());
    return out;
}

std::optional<Field> Client::field(const ClassInfo& klass, std::string_view name, ClassInfo* owner) {
    ClassInfo current = klass;
    for (int depth = 0; depth < 32; ++depth) {
        for (const auto& f : current.fields) {
            if (f.name == name || f.raw_name == name || f.key == name) {
                if (owner) *owner = current;
                return f;
            }
        }
        // C# properties keep their value in "<Name>k__BackingField".
        const std::string backing = "<" + std::string(name) + ">k__BackingField";
        for (const auto& f : current.fields) {
            if (f.name == backing || f.raw_name == backing || f.key == backing) {
                if (owner) *owner = current;
                return f;
            }
        }
        if (!current.parent) break;
        const auto p = describe(current.parent);
        if (!p) break;
        current = *p;
    }
    return std::nullopt;
}

std::optional<Method> Client::method(const ClassInfo& klass, std::string_view name, ClassInfo* owner) {
    ClassInfo current = klass;
    for (int depth = 0; depth < 32; ++depth) {
        for (const auto& m : current.methods) {
            if (m.name == name || m.raw_name == name || m.key == name) {
                if (owner) *owner = current;
                return m;
            }
        }
        if (!current.parent) break;
        const auto p = describe(current.parent);
        if (!p) break;
        current = *p;
    }
    return std::nullopt;
}

namespace {
// A call's reply: the text, with "\x1Fobject:<hex>" (an object it returned) taken off into *object,
// or "\x1Fvalue:<text>" (a number or struct, written as an argument) into *value.
std::optional<std::string> splitObject(std::optional<std::string> reply, std::string* object, std::string* value = nullptr) {
    if (object) object->clear();
    if (value) value->clear();
    if (!reply) return reply;
    const std::size_t mark = reply->find('\x1F');
    if (mark == std::string::npos) return reply;
    const std::string tail = reply->substr(mark + 1);
    if (tail.starts_with("value:")) {
        if (value) *value = tail.substr(6);
    } else if (object) {
        *object = tail;
    }
    reply->resize(mark);
    return reply;
}
}  // namespace

std::optional<std::string> Client::call(std::string_view method, const std::vector<std::string>& arguments,
                                        std::string* error, std::string* object, std::string* value) {
    auto fail = [&](const std::string& why) -> std::optional<std::string> {
        if (error) *error = why;
        return std::nullopt;
    };
    auto plain = [](std::string_view t) { return t.find_first_of("\t\r\n") == std::string_view::npos; };
    if (method.empty() || !plain(method)) return fail("Give the method as Namespace.Class:Method.");
    std::string request = "call " + std::string(method);
    for (const std::string& a : arguments) {
        if (!plain(a)) return fail("Arguments can't contain tabs or line breaks.");
        request += "\t" + a;
    }
    return splitObject(ask(request, error), object, value);
}

std::optional<std::string> Client::call_on(const Process& process, std::string_view on, std::string_view method,
                                           const std::vector<std::string>& arguments, std::string* error,
                                           std::string* returned, std::string* value) {
    auto fail = [&](const std::string& why) -> std::optional<std::string> {
        if (error) *error = why;
        return std::nullopt;
    };
    std::string self(on);
    while (!self.empty() && std::isspace(static_cast<unsigned char>(self.back()))) self.pop_back();
    if (self.empty()) return fail("Say which object to call it on.");
    if (self.find_first_of("\t\r\n") != std::string::npos) return fail("The object can't contain tabs or line breaks.");
    // An object as MMOD writes it (mono:object:<hex>, no field after it): the object itself.
    if (is_path(self) && is_object_path(self) && path_body(self).find('.') == std::string::npos) self = path_body(self);
    if (is_path(self)) {
        // The field that holds the object: its value now.
        std::string why;
        const auto target = resolve_path(*this, process, self, &why);
        if (!target) return fail(why);
        auto at = resolve(process, ModuleMap(process.modules()), target->path);
        if (!holds_reference(target->field)) {
            // A struct (a Vector3 field): its methods run on it where it is, so they can change it.
            const bool isStruct = target->field.type_code == type_code::ValueType || target->field.type_code == type_code::GenericInstance;
            if (!isStruct) return fail(self + " isn't an object or a struct (it's a " + target->field.type_name + ").");
            if (!at) return fail(self + " can't be followed right now.");
            char text[32];
            std::snprintf(text, sizeof text, "struct:%llX", static_cast<unsigned long long>(*at));
            self = text;
            at.reset();
        }
        const auto object = !at ? std::optional<Address>{} : process.read_pointer(*at);
        if (!self.starts_with("struct:")) {
            if (!object) return fail(self + " can't be followed right now.");
            if (*object == 0) return fail(self + " is null right now.");
            char text[32];
            std::snprintf(text, sizeof text, "object:%llX", static_cast<unsigned long long>(*object));
            self = text;
        }
    }
    auto plain = [](std::string_view t) { return t.find_first_of("\t\r\n") == std::string_view::npos; };
    if (method.empty() || !plain(method)) return fail("Give the method as Namespace.Class:Method.");
    std::string request = "call-on " + self + "\t" + std::string(method);
    for (const std::string& a : arguments) {
        if (!plain(a)) return fail("Arguments can't contain tabs or line breaks.");
        request += "\t" + a;
    }
    return splitObject(ask(request, error), returned, value);
}

std::optional<Address> Client::compile(Address method, std::string* error) {
    const auto reply = ask("jit " + hex(method), error);
    if (!reply) return std::nullopt;
    const Address at = hexNumber(*reply);
    if (!at) {
        if (error) *error = "Mono didn't give an address for that method.";
        return std::nullopt;
    }
    return at;
}

std::optional<Address> Client::method_by_token(Address image, std::uint32_t token, std::string* error, std::string* names) {
    const auto reply = ask("method " + hex(image) + "\t" + hex(token), error);
    if (!reply) return std::nullopt;
    const Address at = hexNumber(*reply);
    if (names) {
        const auto tab = reply->find('\t');
        *names = tab == std::string::npos ? std::string() : reply->substr(tab + 1);
    }
    if (!at) {
        if (error) *error = "The helper didn't find that method.";
        return std::nullopt;
    }
    return at;
}

std::optional<Address> Client::load_assembly(const std::string& path, std::string* error) {
    const auto reply = ask("load " + path, error);
    if (!reply) return std::nullopt;
    const Address image = hexNumber(*reply);
    if (!image) {
        if (error) *error = "The game didn't load " + path + ".";
        return std::nullopt;
    }
    return image;
}

std::optional<Address> Client::method_address(std::string_view text, std::string* error) {
    const auto m = method_named(text, error);
    if (!m) return std::nullopt;
    return m->code;
}

std::optional<MethodAt> Client::method_named(std::string_view text, std::string* error) {
    std::string t = is_path(text) ? path_body(text) : std::string(text);
    auto split = t.rfind(':');
    if (split == std::string::npos) split = t.rfind('.');
    if (split == std::string::npos || split == 0 || split + 1 >= t.size()) {
        if (error) *error = "Write a method as Namespace.Class:Method.";
        return std::nullopt;
    }
    const auto klass = find(t.substr(0, split), error);
    if (!klass) return std::nullopt;
    const std::string name = t.substr(split + 1);
    ClassInfo owner;
    const auto m = method(*klass, name, &owner);
    if (!m) {
        if (error) *error = klass->full_name + " has no method " + name + ".";
        return std::nullopt;
    }
    const auto code = compile(m->handle, error);
    if (!code) return std::nullopt;
    MethodAt at;
    at.method = m->handle;
    at.klass = owner.handle ? owner.handle : klass->handle;
    at.name = (owner.handle ? owner.full_name : klass->full_name) + "." + m->name;
    at.raw_name = (owner.handle ? owner.raw_full_name : klass->raw_full_name) + "." + m->raw_name;
    at.code = *code;
    at.others = std::nullopt;
    return at;
}

std::string MethodAt::label() const {
    if (!shared()) return name;
    return name + " (code shared with " + std::to_string(*others) + "+ other method" + (*others == 1 ? "" : "s") + ")";
}

std::optional<MethodAt> Client::method_at(Address code, std::string* error) {
    const auto reply = ask("method-at " + hex(code), error);
    if (!reply) return std::nullopt;
    const auto cols = splitOn(*reply, '\t');
    if (cols.size() < 6) {
        if (error) *error = "Unexpected answer from the helper about a method.";
        return std::nullopt;
    }
    MethodAt m;
    m.method = hexNumber(cols[0]);
    m.klass = hexNumber(cols[1]);
    m.raw_name = cols[2].empty() ? cols[3] : cols[2] + "." + cols[3];
    {
        // Readable even if the class can't be described: the class part as a type, the method as a method.
        const auto dot = m.raw_name.rfind('.');
        m.name = dot == std::string::npos ? show(m.raw_name, NameKind::Method)
                                          : showType(m.raw_name.substr(0, dot)) + "." + show(m.raw_name.substr(dot + 1), NameKind::Method);
    }
    m.code = hexNumber(cols[4]);
    m.size = static_cast<std::uint32_t>(hexNumber(cols[5]));
    if (cols.size() >= 8) {  // IL2CPP: other methods with the same code, and whether that count is final
        const auto others = static_cast<std::uint32_t>(hexNumber(cols[6]));
        m.others = others > 0 || cols[7] == "1" ? std::optional<std::uint32_t>(others) : std::nullopt;
        m.others_unknown = !m.others && cols[7] == "2";
    }
    if (m.klass) {
        if (const auto c = describe(m.klass)) {
            const auto dot = cols[3].rfind('.');
            const std::string method = dot == std::string::npos ? cols[3] : cols[3].substr(dot + 1);
            std::string shown = stand_in(method, NameKind::Method, {}, rules_);
            for (const auto& own : c->methods) {
                if (own.handle == m.method) shown = own.name;  // the user's name, if they gave one
            }
            m.name = c->full_name + "." + shown;
            m.raw_name = c->raw_full_name + "." + method;
        }
    }
    return m;
}

// ---- Name suggestions -------------------------------------------------------------------------------

namespace {

// "System.Collections.Generic.List<Game.Player>" -> "List"; "Game.Outer+Inner[]" -> "Inner".
std::string simpleTypeName(std::string_view type) {
    std::string base(type.substr(0, std::min(type.find('<'), type.find('['))));
    if (const auto cut = base.find_last_of(".+"); cut != std::string::npos) base = base.substr(cut + 1);
    return base.substr(0, base.find('`'));
}

// What a collection holds: "X[]" and List<X>, HashSet<X>, ... -> "X"; anything else: empty.
std::string collectionElement(const std::string& type) {
    if (type.ends_with("[]")) return type.substr(0, type.size() - 2);
    static const std::set<std::string> lists = {"List", "HashSet", "Queue", "Stack", "IEnumerable", "IList", "ICollection", "LinkedList"};
    if (!lists.contains(simpleTypeName(type))) return {};
    const auto open = type.find('<');
    if (open == std::string::npos || type.back() != '>') return {};
    return type.substr(open + 1, type.size() - open - 2);
}

// "AudioSource" -> "audioSource", "UIManager" -> "uiManager", "GPS" -> "gps".
std::string lowerCamel(std::string s) {
    std::size_t upper = 0;
    while (upper < s.size() && std::isupper(static_cast<unsigned char>(s[upper]))) ++upper;
    const std::size_t lowerTo = upper > 1 && upper < s.size() ? upper - 1 : upper;
    for (std::size_t i = 0; i < lowerTo; ++i) s[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(s[i])));
    return s;
}

std::string upperFirst(std::string s) {
    if (!s.empty()) s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}

std::string plural(const std::string& s) {
    if (s.empty()) return s;
    if (s.ends_with("s") || s.ends_with("x") || s.ends_with("ch") || s.ends_with("sh")) return s + "es";
    if (s.size() > 1 && s.back() == 'y' && !std::strchr("aeiou", s[s.size() - 2])) return s.substr(0, s.size() - 1) + "ies";
    return s + "s";
}

std::string singular(const std::string& s) {
    if (s.size() > 3 && s.ends_with("ies")) return s.substr(0, s.size() - 3) + "y";
    if (s.size() > 1 && s.ends_with("s") && !s.ends_with("ss")) return s.substr(0, s.size() - 1);
    return s;
}

// A field's real name as a class name: "<GhostAI>k__BackingField" -> "GhostAI", "m_ghost" -> "Ghost".
std::string classNameFromField(std::string name, bool collection) {
    if (name.starts_with('<')) name = name.substr(1, name.find('>') - 1);
    if (name.starts_with("m_")) name = name.substr(2);
    while (name.starts_with('_')) name.erase(0, 1);
    if (collection) name = singular(name);
    return upperFirst(name);
}

// A short C string of printable ASCII with at least one letter (a game object's name), or nullopt.
std::optional<std::string> shortText(const Process& process, Address at) {
    if (at < 0x10000) return std::nullopt;
    char buffer[96] = {};
    const std::size_t got = process.read(at, buffer, sizeof(buffer));
    std::size_t length = 0;
    bool letter = false;
    for (; length < got && buffer[length]; ++length) {
        const auto c = static_cast<unsigned char>(buffer[length]);
        if (c < 0x20 || c >= 0x7F) return std::nullopt;
        letter = letter || std::isalpha(c);
    }
    if (length == 0 || length >= got || !letter) return std::nullopt;
    return std::string(buffer, length);
}

// "Ghost (Clone)", "ghost_ai (2)", "Main Camera" -> "Ghost", "GhostAi", "MainCamera".
std::string classNameFromObject(std::string name) {
    if (const auto clone = name.find("(Clone)"); clone != std::string::npos) name.erase(clone);
    while (!name.empty() && (name.back() == ' ' || name.back() == ')' || std::isdigit(static_cast<unsigned char>(name.back())))) {
        if (name.back() == ')') {
            const auto open = name.rfind('(');
            if (open == std::string::npos) break;
            name.erase(open);
        } else {
            name.pop_back();
        }
    }
    std::string out;
    bool up = true;
    for (const char ch : name) {
        if (std::isalnum(static_cast<unsigned char>(ch))) {
            out += up ? static_cast<char>(std::toupper(static_cast<unsigned char>(ch))) : ch;
            up = false;
        } else {
            up = true;
        }
    }
    if (!out.empty() && std::isdigit(static_cast<unsigned char>(out[0]))) out.clear();
    return out;
}

}  // namespace

Client::UnityState Client::unity_state(const Process& process, Address object) {
    const auto unityObject = find("UnityEngine.Object");
    if (!unityObject) return UnityState::NotUnity;
    const auto klass = object_class(object);
    if (!klass) return UnityState::NotAnObject;
    bool isUnity = false;
    for (Address c = klass->handle; c && !isUnity;) {
        if (c == unityObject->handle) isUnity = true;
        const auto info = describe(c);
        c = info ? info->parent : 0;
    }
    if (!isUnity) return UnityState::NotUnity;
    const auto cached = field(*unityObject, "m_CachedPtr");
    if (!cached) return UnityState::NotUnity;
    auto native = [&](Address o) { return process.read_pointer(o + cached->offset).value_or(0); };
    // A live native object points back to its C# object (directly, or through one pointer: a GC handle).
    auto pointsBack = [&](Address o) {
        const Address n = native(o);
        if (n < 0x10000) return false;
        const int step = static_cast<int>(process.pointer_size());
        for (int off = step; off <= 0x40; off += step) {
            const Address p = process.read_pointer(n + off).value_or(0);
            if (p == o || (p > 0x10000 && process.read_pointer(p).value_or(0) == o)) return true;
        }
        return false;
    };
    if (native(object) < 0x10000) return UnityState::Destroyed;  // Unity cleared it
    if (backPointers_ == 0) {
        // Not every Unity version keeps a pointer back (older ones keep only a handle number):
        // checked once on the engine's own Transforms and Cameras, which are live.
        backPointers_ = 2;
        for (const char* engine : {"UnityEngine.Transform", "UnityEngine.Camera"}) {
            const auto c = find(engine);
            if (!c) continue;
            const auto fields = all_fields(*c);
            for (const Address o : find_instances(process, *c, 8, &fields)) {
                if (pointsBack(o)) backPointers_ = 1;
            }
            if (backPointers_ == 1) break;
        }
    }
    if (backPointers_ != 1) return UnityState::Alive;  // has a native object; nothing tells more
    return pointsBack(object) ? UnityState::Alive : UnityState::MaybeStale;
}

std::vector<std::string> Client::game_object_names(const Process& process, const std::vector<Address>& objects) {
    std::vector<std::string> names(objects.size());
    // Every UnityEngine.Object keeps its native object in m_CachedPtr.
    const auto unityObject = find("UnityEngine.Object");
    if (!unityObject) return names;
    const auto cached = field(*unityObject, "m_CachedPtr");
    if (!cached) return names;
    auto native = [&](Address object) { return process.read_pointer(object + cached->offset).value_or(0); };

    if (!layoutTried_) {
        layoutTried_ = true;
        // Samples: these objects and a few engine components, each with its kind. Only real ones:
        // a live native object points back to its C# object (directly or through one pointer),
        // where a stale copy of a C# object in memory leads nowhere.
        std::vector<std::pair<Address, Address>> samples;  // native object, class
        auto add = [&](Address object, Address kind) {
            const Address n = native(object);
            if (n < 0x10000) return;
            const int step = static_cast<int>(process.pointer_size());
            for (int off = step; off <= 0x40; off += step) {
                const Address p = process.read_pointer(n + off).value_or(0);
                if (p == object || (p > 0x10000 && process.read_pointer(p).value_or(0) == object)) {
                    samples.emplace_back(n, kind);
                    return;
                }
            }
        };
        for (std::size_t i = 0; i < objects.size() && i < 6; ++i) {
            if (const auto c = object_class(objects[i])) add(objects[i], c->handle);
        }
        for (const char* engine : {"UnityEngine.Camera", "UnityEngine.Light", "UnityEngine.AudioListener", "UnityEngine.Canvas"}) {
            const auto c = find(engine);
            if (!c) continue;
            const auto fields = all_fields(*c);
            for (const Address o : find_instances(process, *c, 8, &fields)) add(o, c->handle);
        }
        // The (game object, name) offsets that give the most different names (then names for the
        // most samples), from at least two kinds of component, with one game object class (they
        // all point to GameObjects). Other text nearby is the same for every object.
        std::size_t bestScore = 1;
        const int step = static_cast<int>(process.pointer_size());
        for (int go = step; go <= 0x60; go += step) {
            for (int nm = 2 * step; nm <= 0x100; nm += step) {
                std::set<Address> kinds, vtables;
                std::set<std::string> seen;
                std::size_t found = 0;
                for (const auto& [n, kind] : samples) {
                    if (!n) continue;
                    const Address object = process.read_pointer(n + go).value_or(0);
                    if (object < 0x10000) continue;
                    const auto text = shortText(process, process.read_pointer(object + nm).value_or(0));
                    if (!text) continue;
                    vtables.insert(process.read_pointer(object).value_or(0));
                    kinds.insert(kind);
                    seen.insert(*text);
                    ++found;
                }
                const std::size_t score = seen.size() * 1000 + found;
                if (score > bestScore && kinds.size() >= 2 && vtables.size() == 1 && seen.size() >= 2) {
                    bestScore = score;
                    gameObjectAt_ = go;
                    nameAt_ = nm;
                }
            }
        }
    }
    if (gameObjectAt_ < 0) return names;
    for (std::size_t i = 0; i < objects.size(); ++i) {
        const Address n = native(objects[i]);
        if (!n) continue;
        const Address object = process.read_pointer(n + gameObjectAt_).value_or(0);
        if (object < 0x10000) continue;
        if (const auto text = shortText(process, process.read_pointer(object + nameAt_).value_or(0))) names[i] = *text;
    }
    return names;
}

std::vector<NameSuggestion> suggest_names(Client& client, const ClassInfo& klass, bool references, const Process* process) {
    std::vector<NameSuggestion> out;
    std::set<std::string> used;
    auto offer = [&](const std::string& target, const std::string& current, const std::string& name, const std::string& why) {
        if (name.empty() || name == current || used.contains(name)) return;
        const auto t = client.rename_target(target);
        if (!t || !client.check_new_name(*t, name)) return;
        used.insert(name);
        out.push_back({target, current, name, why});
    };

    const std::string classStand = stand_in(klass.raw_name, NameKind::Class, {}, client.rules());
    const bool nameable = classStand != klass.raw_name && klass.name == classStand;
    const std::vector<Field> fields = client.all_fields(klass);

    // The class, if it's a component: the names of the game objects its objects are on.
    const bool component = std::any_of(fields.begin(), fields.end(), [](const Field& f) { return f.name == "m_CachedPtr"; });
    if (process && nameable && component && !klass.value_type) {
        const auto objects = find_instances(*process, klass, 30, &fields);
        std::map<std::string, std::vector<std::string>> byName;
        const auto names = client.game_object_names(*process, objects);
        for (const auto& n : names) {
            if (const std::string name = classNameFromObject(n); !name.empty()) byName[name].push_back(n);
        }
        const auto best = std::max_element(byName.begin(), byName.end(), [](const auto& a, const auto& b) {
            return a.second.size() < b.second.size();
        });
        if (best != byName.end()) {
            offer(klass.full_name, klass.name, best->first,
                  std::to_string(best->second.size()) + " of its " + std::to_string(objects.size()) +
                      " object(s) in the game sit on game objects called \"" + best->second.front() + "\"");
        }
    }

    // The class: what other classes call their fields of its type.
    if (references && nameable && std::none_of(out.begin(), out.end(), [&](const NameSuggestion& s) { return s.target == klass.full_name; })) {
        std::map<std::string, std::vector<std::string>> byName;
        if (const auto a = client.assembly(klass.assembly)) {
            if (const auto list = client.types(a->image)) {
                for (const auto& t : *list) {
                    if (t.raw_name.starts_with('<')) continue;
                    const auto c = client.class_at(a->image, t.token);
                    if (!c || c->handle == klass.handle) continue;  // its own fields would name it after themselves
                    for (const auto& f : c->fields) {
                        if (f.key != f.raw_name) continue;  // an obfuscated name says nothing
                        const std::string element = collectionElement(f.type_name);
                        const bool collection = !element.empty() && element == klass.full_name;
                        if (f.type_name != klass.full_name && !collection) continue;
                        const std::string name = classNameFromField(f.name, collection);
                        if (!name.empty()) byName[name].push_back(c->full_name + "." + f.name);
                    }
                }
            }
        }
        const auto best = std::max_element(byName.begin(), byName.end(), [](const auto& a, const auto& b) {
            return a.second.size() < b.second.size();
        });
        if (best != byName.end()) {
            std::string why = std::to_string(best->second.size()) + " field" + (best->second.size() == 1 ? "" : "s") +
                              " of this type in other classes " + (best->second.size() == 1 ? "is" : "are") + " called that: ";
            for (std::size_t i = 0; i < best->second.size() && i < 3; ++i) why += (i ? ", " : "") + best->second[i];
            if (best->second.size() > 3) why += ", ...";
            offer(klass.full_name, klass.name, best->first, why);
        }
    }

    // Its fields, inherited ones too (a field is renamed in the class that declares it).
    std::map<std::string, int> typeCount;
    for (const auto& f : fields) ++typeCount[f.type_name];
    static const std::set<std::string> plain = {"Single", "Double", "Int32", "UInt32", "Int64", "UInt64", "Int16", "UInt16", "Byte",
                                                "SByte", "Boolean", "String", "Char", "Object", "IntPtr", "Vector2", "Vector3",
                                                "Vector4", "Quaternion", "Color", "Decimal"};
    for (const auto& f : fields) {
        if (f.key == f.raw_name || f.name != f.key) continue;  // a real name, or already named
        const std::string target = klass.full_name + "." + f.key;
        if (f.is_static() && f.type_name == klass.full_name) {
            offer(target, f.name, "Instance", "a static field holding an object of its own class: usually the one object of a singleton");
            continue;
        }
        if (typeCount[f.type_name] != 1) continue;
        const std::string element = collectionElement(f.type_name);
        const std::string base = simpleTypeName(element.empty() ? f.type_name : element);
        if (base.empty() || plain.contains(base) || looksLikeStandIn(base)) continue;
        const std::string name = element.empty() ? lowerCamel(base) : plural(lowerCamel(base));
        offer(target, f.name, name, "the class's only field of type " + f.type_name);
    }
    return out;
}

// ---- Paths ----------------------------------------------------------------------------------------

bool is_path(std::string_view text) {
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    return (text.size() > 5 && lower(text.substr(0, 5)) == "mono:") || (text.size() > 7 && lower(text.substr(0, 7)) == "il2cpp:");
}

std::string path_body(std::string_view text) {
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    while (!text.empty() && text.back() == ' ') text.remove_suffix(1);
    if (text.size() >= 5 && lower(text.substr(0, 5)) == "mono:") return std::string(text.substr(5));
    if (text.size() >= 7 && lower(text.substr(0, 7)) == "il2cpp:") return std::string(text.substr(7));
    return std::string(text);
}

bool is_object_path(std::string_view text) {
    return is_path(text) && lower(path_body(text)).starts_with("object:");
}

bool is_method_path(std::string_view text) {
    return is_path(text) && !is_object_path(text) && path_body(text).find(':') != std::string::npos;
}

namespace {

// One step of a path: a field name and the indexes after it ("items[2][0]" -> items, {2, 0}).
struct Step {
    std::string name;
    std::vector<std::int64_t> indexes;
};

std::optional<Step> parseStep(const std::string& text, std::string* error) {
    Step s;
    const auto bracket = text.find('[');
    s.name = text.substr(0, bracket);
    std::size_t at = bracket;
    while (at != std::string::npos && at < text.size()) {
        const auto close = text.find(']', at);
        if (text[at] != '[' || close == std::string::npos) {
            if (error) *error = "'" + text + "' has an unfinished [index].";
            return std::nullopt;
        }
        const std::string number = text.substr(at + 1, close - at - 1);
        char* end = nullptr;
        const long long value = std::strtoll(number.c_str(), &end, 0);
        if (number.empty() || *end != '\0' || value < 0) {
            if (error) *error = "'" + number + "' isn't an index (use a number, like [0]).";
            return std::nullopt;
        }
        s.indexes.push_back(value);
        at = close + 1;
    }
    return s;
}

// Adds `offset` to where the path leads (no pointer followed).
void addOffset(PointerPath& path, std::int64_t offset) {
    if (path.offsets.empty()) {
        path.base = static_cast<Address>(static_cast<std::int64_t>(path.base) + offset);
    } else {
        path.offsets.back() += offset;
    }
}

}  // namespace

std::optional<PathTarget> resolve_path(Client& client, const Process& process, std::string_view text,
                                       std::string* error) {
    std::string ignored;
    std::string& problem = error ? *error : ignored;
    std::string body(text);
    while (!body.empty() && body.front() == ' ') body.erase(0, 1);
    while (!body.empty() && body.back() == ' ') body.pop_back();
    if (!is_path(body)) {
        problem = "A Mono path starts with mono: (or il2cpp:), e.g. mono:Game.GameManager.instance.player.health.";
        return std::nullopt;
    }
    body = path_body(body);
    const auto parts = splitOn(body, '.');
    const ModuleMap noModules;
    PathTarget target;

    // [i] after a field holding an array (T[]) or a List<T>: into the element.
    auto enterElements = [&](const std::vector<std::int64_t>& indexes) -> bool {
        for (const auto index : indexes) {
            const Field& from = target.field;
            const std::string element = elementTypeName(from.type_name);
            if (element.empty() || !from.is_reference()) {
                problem = target.description + " isn't an array or List.";
                return false;
            }
            if (!from.type_name.ends_with("[]")) {  // a List<T>: its elements are in _items
                const auto list = from.type_class ? client.describe(from.type_class, nullptr) : std::nullopt;
                const auto items = list ? client.field(*list, "_items") : std::nullopt;
                if (!items) {
                    problem = target.description + " (" + from.type_name + ") isn't an array or List.";
                    return false;
                }
                target.path.offsets.push_back(items->offset);
            }
            Field e;
            e.name = from.name;
            e.type_name = element;
            e.type_code = type_code::Class;
            int size = static_cast<int>(process.pointer_size());
            if (const auto p = primitive(element)) {
                e.type_code = p->first;
                size = p->second;
                if (process.pointer_size() == 4 && (e.type_code == type_code::IntPtr || e.type_code == type_code::UIntPtr)) {
                    e.type_code = e.type_code == type_code::IntPtr ? type_code::I4 : type_code::U4;
                    size = 4;
                }
            } else if (element == "System.String") {
                e.type_code = type_code::String;
            } else if (element != "System.Object") {
                if (const auto c = client.find(element, nullptr)) {
                    e.type_class = c->handle;
                    if (c->value_type) {
                        e.type_code = type_code::ValueType;
                        size = static_cast<int>(c->instance_size - object_header(process));
                        // An enum: its number (the value__ field's type).
                        if (const auto value = client.field(*c, "value__")) {
                            if (const auto vt = value_type_of(*value)) {
                                e.type_code = value->type_code;
                                size = vt->second;
                            }
                        }
                    }
                }
            }
            // A MonoArray: {vtable, sync, bounds, length, elements...}, each pointer-sized.
            target.path.offsets.push_back(static_cast<std::int64_t>(4 * process.pointer_size()) + index * size);
            target.field = e;
            target.description += "[" + std::to_string(index) + "]";
        }
        return true;
    };

    std::size_t next = 0;
    if (lower(parts[0]).starts_with("object:")) {
        // An object at a fixed address (one found with find instances).
        const Address object = std::strtoull(parts[0].c_str() + 7, nullptr, 16);
        const auto c = client.object_class(object, &problem);
        if (!c) return std::nullopt;
        target.description = "object:" + hex(object);
        if (parts.size() < 2) {
            problem = "Name a field of the " + c->full_name + " after it, e.g. object:" + hex(object) + ".health.";
            return std::nullopt;
        }
        const auto step = parseStep(parts[1], &problem);
        if (!step) return std::nullopt;
        ClassInfo owner;
        const auto f = client.field(*c, step->name, &owner);
        if (!f || f->is_static()) {
            problem = c->full_name + " has no field " + step->name + ".";
            return std::nullopt;
        }
        target.path.base = object + f->offset;
        target.field = *f;
        target.owner = owner.full_name;
        target.description += "." + step->name;
        if (!enterElements(step->indexes)) return std::nullopt;
        next = 2;
    } else {
        // A class (the longest run of names that is one) and one of its static fields.
        std::optional<ClassInfo> root;
        std::string why;
        for (std::size_t k = parts.size(); k >= 1; --k) {
            std::string name;
            for (std::size_t i = 0; i < k; ++i) name += (i ? "." : "") + parts[i];
            if (name.find('[') != std::string::npos) continue;
            root = client.find(name, k == 1 ? &why : nullptr);
            if (root) {
                next = k;
                break;
            }
        }
        if (!root) {
            problem = "No class at the start of " + body + ": " + why;
            return std::nullopt;
        }
        target.description = root->full_name;
        if (next >= parts.size()) {
            problem = root->full_name + " is a class; name one of its static fields after it.";
            return std::nullopt;
        }
        const auto step = parseStep(parts[next], &problem);
        if (!step) return std::nullopt;
        ClassInfo owner;
        const auto f = client.field(*root, step->name, &owner);
        const std::string name = root->full_name + "." + step->name;
        if (!f) {
            problem = root->full_name + " has no field " + step->name + ".";
            return std::nullopt;
        }
        if (!f->is_static()) {
            problem = name + " isn't static: a path starts at a static field, or at object:<address> for an object found "
                             "with find instances.";
            return std::nullopt;
        }
        if (f->is_const()) {
            problem = name + " is a constant: it isn't stored in memory.";
            return std::nullopt;
        }
        if (f->is_thread_static()) {
            problem = name + " is [ThreadStatic]; MMOD can't follow those.";
            return std::nullopt;
        }
        if (!owner.static_data) {
            problem = owner.full_name + " has no static data yet (the game hasn't used the class).";
            return std::nullopt;
        }
        target.path.base = owner.static_data + f->offset;
        target.field = *f;
        target.owner = owner.full_name;
        target.description = name;
        if (!enterElements(step->indexes)) return std::nullopt;
        ++next;
    }

    // Each further step moves from the current field into one of its fields.
    for (; next < parts.size(); ++next) {
        const auto step = parseStep(parts[next], &problem);
        if (!step) return std::nullopt;
        const Field from = target.field;
        std::optional<ClassInfo> declared;
        if (from.type_class) declared = client.describe(from.type_class, nullptr);
        bool reference = from.is_reference();
        if (from.type_code == type_code::GenericInstance && declared) reference = !declared->value_type;
        if (!reference && from.type_code != type_code::ValueType && from.type_code != type_code::GenericInstance) {
            problem = target.description + " is a " + from.type_name + "; it has no fields.";
            return std::nullopt;
        }
        ClassInfo owner;
        std::optional<Field> f = declared ? client.field(*declared, step->name, &owner) : std::nullopt;
        if (!f && reference) {
            // Not in the declared class: look at the object's real class (a subclass).
            const auto at = resolve(process, noModules, target.path);
            const auto object = at ? process.read_pointer(*at) : std::nullopt;
            if (object && *object) {
                if (const auto actual = client.object_class(*object, nullptr)) f = client.field(*actual, step->name, &owner);
            }
        }
        if (!f || f->is_static()) {
            problem = target.description + " (" + from.type_name + ") has no field " + step->name + ".";
            return std::nullopt;
        }
        if (reference) {
            target.path.offsets.push_back(f->offset);
        } else {
            addOffset(target.path, static_cast<std::int64_t>(f->offset) - object_header(process));  // a struct has no header
        }
        target.field = *f;
        target.owner = owner.full_name;
        target.description += "." + step->name;
        if (!enterElements(step->indexes)) return std::nullopt;
    }
    problem.clear();
    return target;
}

std::optional<std::pair<ValueType, int>> value_type_of(const Field& field) {
    switch (field.type_code) {
        case type_code::Boolean:
            return std::pair{ValueType::Bool, 1};
        case type_code::I1:
        case type_code::U1:
            return std::pair{ValueType::Int8, 1};
        case type_code::Char:
        case type_code::I2:
        case type_code::U2:
            return std::pair{ValueType::Int16, 2};
        case type_code::I4:
        case type_code::U4:
            return std::pair{ValueType::Int32, 4};
        case type_code::I8:
        case type_code::U8:
        case type_code::IntPtr:
        case type_code::UIntPtr:
            return std::pair{ValueType::Int64, 8};
        case type_code::R4:
            return std::pair{ValueType::Float, 4};
        case type_code::R8:
            return std::pair{ValueType::Double, 8};
        default:
            return std::nullopt;
    }
}

std::optional<std::string> read_string(const Process& process, Address object, std::size_t max) {
    if (!object) return std::nullopt;
    // A string: {vtable, sync, int32 length, UTF-16 characters}.
    const Address header = object_header(process);
    const auto length = process.read<std::int32_t>(object + header);
    if (!length || *length < 0 || static_cast<std::size_t>(*length) > 1'000'000) return std::nullopt;
    const std::size_t count = std::min<std::size_t>(static_cast<std::size_t>(*length), max);
    std::wstring chars(count, L'\0');
    if (count && process.read(object + header + 4, chars.data(), count * 2) != count * 2) return std::nullopt;
    if (chars.empty()) return std::string();
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, chars.data(), static_cast<int>(chars.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, chars.data(), static_cast<int>(chars.size()), out.data(), bytes, nullptr, nullptr);
    return out;
}

namespace {

// Whether `value` (a reference field's contents) is null or leads to something shaped like an
// object: {vtable -> {class, ...}, ...} in Mono, {class -> {image, ...}, ...} in IL2CPP.
bool plausibleReference(const Process& process, Address value) {
    if (value == 0) return true;
    // Pointers in 64-bit games are 8-aligned and below 0x800000000000; in 32-bit ones, 4-aligned.
    const Address align = process.pointer_size() - 1;
    const Address top = process.pointer_size() == 4 ? 0x100000000ull : 0x800000000000ull;
    if ((value & align) != 0 || value < 0x10000 || value >= top) return false;
    const auto vtable = process.read_pointer(value);
    if (!vtable || (*vtable & align) != 0 || *vtable < 0x10000 || *vtable >= top) return false;
    // Mono: vtable -> class; IL2CPP: class -> its first field (the image). Either way a pointer.
    const auto next = process.read_pointer(*vtable);
    return next && *next >= 0x10000 && *next < top;
}

bool plausibleObject(const Process& process, Address object, const ClassInfo& klass, const std::vector<Field>& fields) {
    const std::size_t pointer = process.pointer_size();
    const std::size_t size = std::clamp<std::size_t>(klass.instance_size, object_header(process), 0x10000);
    std::vector<std::uint8_t> bytes(size);
    if (process.read(object, bytes.data(), size) != size) return false;
    // IL2CPP: objects start with their class, which IL2CPP's own data points at all over the
    // place. An object's monitor (lock) is almost always empty; in that data the next field isn't.
    if (klass.vtable == klass.handle) {
        Address monitor = 0;
        std::memcpy(&monitor, bytes.data() + pointer, pointer);
        if (monitor != 0) return false;
    }
    for (const auto& f : fields) {
        if (f.is_static() || f.offset + pointer > size) continue;
        if (f.type_code == type_code::Boolean && bytes[f.offset] > 1) return false;
        // Certain references only (a generic field may be a struct, e.g. Nullable<int>).
        const bool reference = f.type_code == type_code::Class || f.type_code == type_code::String ||
                               f.type_code == type_code::SzArray || f.type_code == type_code::Object ||
                               f.type_code == type_code::Array;
        if (reference) {
            Address value = 0;
            std::memcpy(&value, bytes.data() + f.offset, pointer);
            if (!plausibleReference(process, value)) return false;
        }
    }
    return true;
}

}  // namespace

std::vector<Address> find_instances(const Process& process, const ClassInfo& klass, std::size_t max,
                                    const std::vector<Field>* fields) {
    std::vector<Address> found;
    if (!klass.vtable) return found;
    constexpr std::size_t kChunk = 1 << 20;
    // Objects start with their vtable (Mono) or class (IL2CPP), a pointer as big as the game's.
    auto search = [&]<class Word>(Word) {
        std::vector<Word> buffer(kChunk / sizeof(Word));
        for (const auto& region : process.regions()) {
            if (!region.readable() || !region.writable() || region.type != MEM_PRIVATE) continue;
            for (std::size_t at = 0; at < region.size; at += kChunk) {
                const std::size_t size = std::min(kChunk, region.size - at);
                const std::size_t got = process.read(region.base + at, buffer.data(), size);
                for (std::size_t i = 0; i < got / sizeof(Word); ++i) {
                    if (buffer[i] != klass.vtable) continue;
                    const Address object = region.base + at + i * sizeof(Word);
                    if (fields && !plausibleObject(process, object, klass, *fields)) continue;
                    found.push_back(object);
                    if (found.size() >= max) return;
                }
            }
        }
    };
    if (process.pointer_size() == 4) {
        search(std::uint32_t{});
    } else {
        search(std::uint64_t{});
    }
    return found;
}

std::string describe_field(const Field& field) {
    std::string where;
    if (field.is_const()) {
        where = "constant";
    } else if (field.is_thread_static()) {
        where = "thread-static";
    } else if (field.is_static()) {
        where = "static +0x" + hex(field.offset);
    } else {
        where = "+0x" + hex(field.offset);
    }
    return field.name + ": " + field.type_name + " (" + where + ")";
}

}  // namespace mmod::mono
