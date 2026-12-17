#include "toolbox.hpp"

#include "target_text.hpp"

#include <cstdio>
#include <cstring>

#include <QHash>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QJsonDocument>
#include <QThread>
#include <QStringList>

#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>
#include <vector>

#include <mmod/core/unreal_call.hpp>
#include <mmod/core/unity_resources.hpp>
#include <mmod/core/debugger.hpp>
#include <mmod/core/disasm.hpp>
#include <mmod/core/helper.hpp>
#include <mmod/core/unreal_path.hpp>
#include <mmod/core/unreal_usmap.hpp>
#include <mmod/core/trainer.hpp>

#include <chrono>
#include <thread>

#include "../address_list.hpp"
#include "../cheat_library.hpp"
#include "../mod_manager.hpp"
#include "../usmap_file.hpp"
#include "../save_container.hpp"
#include "../save_fields.hpp"
#include "../game_clock.hpp"
#include "../lua_runtime.hpp"
#include "../analysis.hpp"
#include "../csharp_source.hpp"
#include "../class_outlines.hpp"
#include "../game_dump.hpp"
#include "../decompile_panel.hpp"
#include "../function_notes.hpp"
#include "../csharp_names.hpp"
#include "../mono_link.hpp"
#include "../format.hpp"
#include "file_tools.hpp"

namespace mmod::app::ai {
namespace {

constexpr std::size_t kHitsInline = 20;     // results shown after a scan
constexpr std::size_t kMaxHits = 200;       // most results one call returns
constexpr int kMaxObjects = 200;
constexpr int kDefaultFields = 150;
constexpr int kMaxValueChars = 100;

// A C# type's name the same however it's written ("System.Single", "Single", "single" -> "single").
QString plainType(QString t) {
    t = t.trimmed();
    if (const int dot = t.lastIndexOf('.'); dot >= 0) t = t.mid(dot + 1);
    t = t.toLower();
    static const QHash<QString, QString> kAlias{{"int32", "int"},   {"boolean", "bool"},  {"int64", "long"},  {"uint32", "uint"},
                                                {"int16", "short"}, {"uint16", "ushort"}, {"uint64", "ulong"}};
    return kAlias.value(t, t);
}

QStringList plainTypes(const QString& signature) {
    QStringList out;
    for (const QString& p : signature.split(',', Qt::SkipEmptyParts)) out << plainType(p);
    return out;
}

// What MMOD knows about a mono_call: a getter (get_X with no arguments) only reads; a setter
// (set_X(v), SetX(..., v)) whose getter (get_X(), GetX(...)) gives back what it takes has that
// getter, so the value can be read first and set back on undo.
struct CallPair {
    bool getterOnly = false;
    QString getter;  // "Namespace.Class:GetX" (with its parameters if there are several), or ""
    QString valueType;  // what it gives back, as plainType() writes it
};

CallPair callPair(mmod::mono::Client& client, const QString& target, const QStringList& args) {
    CallPair out;
    const int colon = target.indexOf(':');
    if (colon <= 0) return out;
    const QString cls = target.left(colon);
    QString name = target.mid(colon + 1);
    QString given;  // the parameters, if given
    bool hasGiven = false;
    if (const int open = name.indexOf('('); open >= 0) {
        hasGiven = true;
        given = name.mid(open + 1);
        given.chop(given.endsWith(')') ? 1 : 0);
        name = name.left(open);
    }
    if ((name.startsWith("get_") && args.isEmpty()) || (name.size() > 3 && name.startsWith("Get") && name.at(3).isUpper())) {
        out.getterOnly = true;
        return out;
    }
    QString getterName;
    if (name.startsWith("set_")) getterName = "get_" + name.mid(4);
    else if (name.size() > 3 && name.startsWith("Set") && name.at(3).isUpper()) getterName = "Get" + name.mid(3);
    if (getterName.isEmpty() || args.isEmpty()) return out;
    const auto klass = client.find(cls.toStdString());
    if (!klass) return out;
    const auto n = static_cast<std::uint32_t>(args.size());
    std::vector<const mmod::mono::Method*> setters;
    std::vector<const mmod::mono::Method*> getters;
    for (const auto& m : klass->methods) {
        const QString mName = QString::fromStdString(m.name);
        if (mName == name && m.params == n &&
            (!hasGiven || plainTypes(QString::fromStdString(m.signature)) == plainTypes(given))) {
            setters.push_back(&m);
        }
        if (mName == getterName && m.params == n - 1) getters.push_back(&m);
    }
    if (setters.size() != 1) return out;
    QStringList setterTypes = plainTypes(QString::fromStdString(setters.front()->signature));
    if (setterTypes.size() != static_cast<int>(n)) return out;
    const QString valueType = setterTypes.takeLast();
    const mmod::mono::Method* match = nullptr;
    for (const auto* g : getters) {
        if (plainTypes(QString::fromStdString(g->signature)) == setterTypes && plainType(QString::fromStdString(g->return_type)) == valueType) {
            if (match) return out;  // two that fit: not sure which
            match = g;
        }
    }
    if (!match) return out;
    out.getter = cls + ":" + getterName;
    out.valueType = valueType;
    if (getters.size() > 1) out.getter += "(" + QString::fromStdString(match->signature) + ")";
    return out;
}

// A scene object for the unity_ tools: its ID (a number, from unity_scene) or its name (a
// GameObject's; one switched on in the scene first, if several have it).
std::optional<std::int32_t> sceneObjectId(mmod::mono::Client& client, const mmod::Process& process, const QJsonValue& given,
                                          QString* error) {
    if (given.isDouble()) return given.toInt();
    const QString text = given.toVariant().toString().trimmed();
    if (text.isEmpty()) {
        *error = "Give the object: its ID from unity_scene, or its name.";
        return std::nullopt;
    }
    bool number = false;
    const int id = text.toInt(&number);
    if (number) return id;
    std::string why;
    std::string object;
    if (!client.call_on(process, text.toStdString(), "UnityEngine.GameObject:get_gameObject", {}, &why, &object) || object.empty()) {
        *error = QStringLiteral("No game object called \"%1\": %2").arg(text, QString::fromStdString(why));
        return std::nullopt;
    }
    const auto idText = client.call_on(process, object, "UnityEngine.Object:GetInstanceID", {}, &why);
    if (!idText) {
        *error = QString::fromStdString(why);
        return std::nullopt;
    }
    return QString::fromStdString(*idText).toInt();
}

QJsonObject schema(const QJsonObject& properties, const QStringList& required = {}) {
    QJsonObject s{{"type", "object"}, {"properties", properties}};
    if (!required.isEmpty()) s["required"] = QJsonArray::fromStringList(required);
    return s;
}

QJsonObject stringProp(const QString& description) {
    return {{"type", "string"}, {"description", description}};
}

QJsonObject enumProp(const QStringList& values, const QString& description) {
    return {{"type", "string"}, {"enum", QJsonArray::fromStringList(values)}, {"description", description}};
}

QJsonObject boolProp(const QString& description) {
    return {{"type", "boolean"}, {"description", description}};
}

QJsonObject intProp(const QString& description) {
    return {{"type", "integer"}, {"description", description}};
}

QJsonObject tool(const QString& name, const QString& description, const QJsonObject& inputSchema) {
    return {{"name", name}, {"description", description}, {"input_schema", inputSchema}};
}

const QStringList kNumberTypes{"int8", "int16", "int32", "int64", "float", "double", "bool"};
const QStringList kScanValueTypes{"int8", "int16", "int32", "int64", "float", "double", "text", "text16", "bytes", "bool"};

const QString kTargetHelp =
    "Either an Unreal path (player.PlayerInventory.CurrentHealth, MovementSpeeds[Sprinting], world..., object:N...), "
    "a Mono path in Unity games after mono_connect (mono:Namespace.Class.staticField.field..., mono:object:<hex>.field; "
    "il2cpp: works the same), a Godot path in Godot 4 games (godot:main/Player.health), "
    "or an address: hex (1F2A3B4C5D0), Module.exe+1A2B0, or a pointer chain like Module.exe+1A2B0 -> 30 -> 8.";

std::optional<mmod::ScanType> scanTypeFrom(const QString& text) {
    for (int i = 0; i <= static_cast<int>(mmod::ScanType::Unchanged); ++i) {
        const auto t = static_cast<mmod::ScanType>(i);
        if (QString::fromUtf8(mmod::to_string(t).data()) == text) return t;
    }
    return std::nullopt;
}

bool isUnrealPath(const QString& text) {
    const QString t = text.trimmed().toLower();
    return t == "player" || t == "world" || t.startsWith("player.") || t.startsWith("world.") || t.startsWith("object:");
}

QString clip(QString text) {
    if (text.size() > kMaxValueChars) text = text.left(kMaxValueChars) + QStringLiteral("…");
    return text;
}

QString shortType(const mmod::unreal::Property& p, const mmod::unreal::Reader& reader) {
    QString t = QString::fromStdString(p.type);
    if (t.endsWith(QLatin1String("Property"))) t.chop(8);
    if (p.is_object() && p.object_class) t += QStringLiteral("<%1>").arg(QString::fromStdString(reader.object_name(p.object_class)));
    if (p.is_struct() && p.struct_type) t = QStringLiteral("Struct<%1>").arg(QString::fromStdString(reader.object_name(p.struct_type)));
    return t;
}

QString pathText(const mmod::PointerPath& path) {
    AddressEntry e;
    e.setPath(path);
    return addressText(e);
}

}  // namespace

QString Change::summary() const {
    switch (kind) {
        case Kind::Write: return QObject::tr("Change %1 from %2 to %3").arg(target, currentText, valueText);
        case Kind::Freeze: return QObject::tr("Freeze %1 at %2 (it is %3 now)").arg(target, valueText, currentText);
        case Kind::Patch:
            return QObject::tr("Disable the instruction at %1 (%2) by replacing it with %3 NOPs")
                .arg(target, currentText)
                .arg(bytes.size());
        case Kind::Script:
            return QObject::tr("Run the %1 part of the script \"%2\" (%3)")
                .arg(enable ? QStringLiteral("[ENABLE]") : QStringLiteral("[DISABLE]"), scriptName, currentText);
        case Kind::Lua: return QObject::tr("Run the Lua script \"%1\" (%2)").arg(scriptName, currentText);
        case Kind::Clock:
            return QObject::tr("Make %1's clocks run at %2x (the speedhack: MMOD's helper goes into the game; it's %3x now)")
                .arg(target, valueText, currentText);
        case Kind::Helper:
            return QObject::tr("Load MMOD's helper (MMOD-Helper.dll) into %1, check that it answers, and remove it again")
                .arg(target);
        case Kind::Mono:
            return QObject::tr("Connect to %1's C# code (loads MMOD's helper into the game; it leaves when MMOD detaches)")
                .arg(target);
        case Kind::Fly:
            return QObject::tr("Set the player to %1 (undo puts it back)").arg(valueText);
        case Kind::Spawn:
            return QObject::tr("Put a new %1 in the world %2 m in front of the player (undo takes it out)").arg(target, valueText);
        case Kind::UnitySpawn:
            return QObject::tr("Put a copy of %1 where the camera looks, up to %2 m away (undo takes it out)").arg(target, valueText);
        case Kind::Teleport:
            if (target == QLatin1String("where")) return QObject::tr("Read where the player is (a call into the game)");
            return target == QLatin1String("by") ? QObject::tr("Move the player by %1 (undo moves it back)").arg(valueText)
                                                  : QObject::tr("Move the player to %1 (undo moves it back)").arg(valueText);
        case Kind::UnrealCall:
            return QObject::tr("Call the game's function %1(%2) on %3 (through the engine, on the game thread; undo can't "
                               "take it back)")
                .arg(target, arguments.join(QStringLiteral(", ")), on);
        case Kind::Console:
            return QObject::tr("Run the console command \"%1\" in %2 (through the engine; undo can't take it back)")
                .arg(target, currentText);
        case Kind::ConsoleUnlock:
            return QObject::tr("Make %1's in-game console (the game left it out; MMOD's helper calls the engine to create "
                               "it)")
                .arg(currentText);
        case Kind::Scene:
            return QObject::tr("Set %1's %2 to %3 (it's %4 now; undo puts it back)").arg(target, sceneField, valueText, currentText);
        case Kind::Trainer:
            return QObject::tr("Write the trainer %1 (a program) for %2 with these cheats: %3").arg(target, currentText, valueText);
        case Kind::PutBack:
            return QObject::tr("Put these edited files from %1 back into the game in %2 (its own files are backed up first; "
                               "restore_game_files puts them back): %3")
                .arg(target, currentText, arguments.join(QStringLiteral(", ")));
        case Kind::Restore:
            return QObject::tr("Put back the game's own files that MMOD changed in %1").arg(target);
        case Kind::Mods:
            return enable ? QObject::tr("Switch the mod \"%1\" on in %2 (the game's own files it replaces are backed up; "
                                        "switching it off puts them back): %3")
                                .arg(scriptName, target, valueText)
                          : QObject::tr("Switch the mod \"%1\" off in %2 (the game's own files go back): %3")
                                .arg(scriptName, target, valueText);
        case Kind::Call: {
            // currentText: what undo can do, as callUndoNote() put it.
            const QString note = currentText.isEmpty() ? QObject::tr("undo can't take this back") : currentText;
            if (on.isEmpty()) {
                return QObject::tr("Run the game's C# method %1(%2) on its main thread (%3)")
                    .arg(target, arguments.join(QStringLiteral(", ")), note);
            }
            return QObject::tr("Run the game's C# method %1(%2) on %3, on the game's main thread (%4)")
                .arg(target, arguments.join(QStringLiteral(", ")), on, note);
        }
    }
    return {};
}

// ---- Definitions ----------------------------------------------------------------------------

QJsonArray Toolbox::definitions() {
    QJsonArray tools;
    tools.append(tool("unreal_changes",
                      "Unreal Engine games: what changed? `snapshot` reads every number and bool of the player and of "
                      "the objects its fields point to (two steps on: components, inventory, controller, stats); after "
                      "the user does something in the game, `compare` lists which of them changed (path, before, after). "
                      "A quick way to find what a game action touches (ammo after a shot, a counter after picking "
                      "something up). Reads only.",
                      schema({{"action", stringProp("snapshot or compare")},
                              {"filter", stringProp("compare: only paths containing this text")}},
                             {"action"})));
    tools.append(tool("unreal_save_usmap",
                      "Unreal Engine games: saves a mappings file (.usmap) of the game: every class, struct and enum "
                      "with each property's name and type, as FModel and other asset tools need to open the files of "
                      "games that save their assets without property names (most Unreal 5 games). Reads the game "
                      "only; writes the file (an existing file is replaced).",
                      schema({{"path", stringProp("Where to save it, e.g. C:/Users/me/Desktop/Game.usmap")}}, {"path"})));
    tools.append(tool("cheat_library",
                      "The cheat library: ready-made Lua cheats (MMOD's own for Unreal games, such as Fly, Slow motion, "
                      "Super jump, and for Unity games, such as Slow motion (Unity) and Gravity (Unity), and the user's own .lua files in their Cheats folder), each with its name, what it "
                      "does and its script. Put them in a trainer with export_trainer library=[names], or run one with "
                      "run_lua. A line like `local times = 0.33  -- setting: Gravity (times the game's)` is a setting "
                      "the user changes in the Scripts tab; to run one with another value, change that number in the "
                      "script first. Reads only.",
                      schema({{"name", stringProp("One cheat's name: its whole script")}})));
    tools.append(tool("diagnose",
                      "A report on what MMOD can do in the attached game and, for what it can't, why: the engine and "
                      "version, anti-cheat, the graphics it draws with (the map's live view), whether the player and "
                      "its parts were found (fly, character speed), and the engine calls MMOD needs (console, teleport, "
                      "the map's ground and camera). Reads only. Use it when a feature doesn't work in a game.",
                      schema({})));
    tools.append(tool("get_context",
                      "What MMOD is attached to right now: the game process, whether it's an Unreal Engine game "
                      "(and the player's class), the user's address list with current values, and the scanner state. "
                      "Call this first.",
                      schema({})));
    tools.append(tool("unreal_find_objects",
                      "Unreal Engine games only. Finds live objects whose name contains `query` (case-insensitive), "
                      "e.g. 'Inventory', 'Health'. Returns object numbers usable as object:N paths.",
                      schema({{"query", stringProp("Part of the object name")},
                              {"max_results", intProp("Default 50, at most 200")}},
                             {"query"})));
    tools.append(tool("unreal_describe",
                      "Unreal Engine games only. Lists the fields of whatever an Unreal path leads to, with types, "
                      "offsets and live values. Paths: 'player' (the local player's character), 'world', 'object:N', "
                      "followed by field names, e.g. 'player.PlayerInventory'; 'Field[2]' picks an array element and 'Map[Key]' a map entry (keys as describe lists them). "
                      "Use `filter` to show only fields whose name contains a word (e.g. 'health').",
                      schema({{"path", stringProp("e.g. player, player.PlayerInventory, world.GameState")},
                              {"filter", stringProp("Only fields whose name or type contains this (case-insensitive)")},
                              {"max_fields", intProp("Default 150")}},
                             {"path"})));
    tools.append(tool("read_value", "Reads a value right now. " + kTargetHelp,
                      schema({{"target", stringProp("What to read")},
                              {"type", enumProp(kNumberTypes, "Needed for addresses; Unreal paths know their type")}},
                             {"target"})));
    tools.append(tool("scan_first",
                      "Starts a new memory scan of the game's writable memory (replaces earlier results). Use it to "
                      "find a value shown on screen when there's no Unreal path. 'unknown' remembers everything to "
                      "compare later. 'group' finds several values that sit near each other (e.g. health 100, ammo "
                      "30 and speed 1.5 as value \"4:100 4:30 f:1.5\"): the results are where the first one is. "
                      "Returns the match count and the first matches.",
                      schema({{"value_type", enumProp(kScanValueTypes, "How the value is stored; games mostly use int32 or float (group: ignored)")},
                              {"scan_type", enumProp({"exact", "bigger", "smaller", "between", "unknown", "group"}, "How to compare")},
                              {"value", stringProp("The value (not needed for unknown). Group: values with a type prefix "
                                                   "each, 1: 2: 4: 8: f: d:, separated by spaces")},
                              {"value2", stringProp("Upper bound for between")},
                              {"within", intProp("Group: how many bytes apart the values may be, default 64")}},
                             {"value_type", "scan_type"})));
    tools.append(tool("scan_next",
                      "Narrows the current scan after the value changed in the game. Ask the user to change it first "
                      "(e.g. take damage), then compare: exact, increased, decreased, increased_by, decreased_by, "
                      "changed, unchanged, bigger, smaller, between.",
                      schema({{"scan_type", enumProp({"exact", "bigger", "smaller", "between", "increased", "increased_by",
                                                       "decreased", "decreased_by", "changed", "unchanged"},
                                                      "How to compare with the previous scan")},
                              {"value", stringProp("Needed for exact, bigger, smaller, between, *_by")},
                              {"value2", stringProp("Upper bound for between")}},
                             {"scan_type"})));
    tools.append(tool("scan_results", "Lists current scan results (address and current value).",
                      schema({{"max_results", intProp("Default 50, at most 200")}})));
    tools.append(tool("add_to_address_list",
                      "Adds a value to the user's address list with a description, so they can watch, edit and "
                      "freeze it. Unreal paths are saved as stable pointer chains. " + kTargetHelp,
                      schema({{"target", stringProp("What to add")},
                              {"type", enumProp(kNumberTypes, "Needed for addresses; Unreal paths know their type")},
                              {"description", stringProp("Short label, e.g. Health")},
                              {"backups", QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "string"}}},
                                                      {"description", "Optional: more pointer chains to the same value "
                                                                      "(e.g. from pointer_scan); the address most "
                                                                      "chains agree on is used, also in trainers"}}},
                              {"survive_updates", boolProp("Chains starting in a module (Game.exe+...): also find their start "
                                                           "by the game's code that uses it, so they keep working after a "
                                                           "game update moves it (also in trainers)")}},
                             {"target", "description"})));
    tools.append(tool("write_value",
                      "Changes a value in the game. The user is asked to approve it first; read the current value "
                      "before proposing a change. " + kTargetHelp,
                      schema({{"target", stringProp("What to change")},
                              {"type", enumProp(kNumberTypes, "Needed for addresses; Unreal paths know their type")},
                              {"value", stringProp("The new value")},
                              {"reason", stringProp("One sentence for the user explaining the change")}},
                             {"target", "value", "reason"})));
    tools.append(tool("freeze_value",
                      "Adds the value to the address list and freezes it (MMOD keeps writing it back, e.g. infinite "
                      "health). The user is asked to approve it first. " + kTargetHelp,
                      schema({{"target", stringProp("What to freeze")},
                              {"type", enumProp(kNumberTypes, "Needed for addresses; Unreal paths know their type")},
                              {"value", stringProp("Value to hold; default is the current value")},
                              {"description", stringProp("Address list label, e.g. Health")},
                              {"reason", stringProp("One sentence for the user explaining the change")}},
                             {"target", "description", "reason"})));
    tools.append(tool("read_memory",
                      "Hex dump of memory at an address or Unreal path (objects and fields of any type), with text. "
                      + kTargetHelp,
                      schema({{"target", stringProp("Where to start")},
                              {"length", intProp("Bytes to show; default 64, at most 512")}},
                             {"target"})));
    tools.append(tool("disassemble",
                      "Shows the game's machine code at an address as x86-64 instructions (Intel syntax), with "
                      "module+offset for each. Use it on addresses found by watch_access.",
                      schema({{"target", stringProp("Code address, e.g. Game.exe+1A2B0 or 7FF61234ABCD")},
                              {"count", intProp("Instructions; default 20, at most 80")}},
                             {"target"})));
    tools.append(tool("decompile",
                      "Decompiles the game's function containing an address to C (Ghidra's decompiler): easier to "
                      "follow than disassembly, e.g. for the code watch_access found writing a value. The function's "
                      "start is found by itself (C# methods in Unity games, the module's function table, or the "
                      "padding before small functions). Names are guesses (param_1, iVar1); calls are named by C# "
                      "method, export or import where known.",
                      schema({{"target", stringProp("Any address in the function: Game.exe+1A2B0, 7FF61234ABCD, "
                                                    "mono:Namespace.Class:Method")},
                              {"max_lines", intProp("Default 300")}},
                             {"target"})));
    tools.append(tool("find_references",
                      "Finds the game's code that refers to an address: what calls or jumps to a function, and what "
                      "reads, writes or takes the address of a global value or a string (find_strings gives string "
                      "addresses). Searches one module's code: by default the one containing the address (calls "
                      "through its import table count, e.g. who calls Sleep when target is Sleep's address and "
                      "module is the game's EXE). Each hit shows where it is (module+offset or C# method).",
                      schema({{"target", stringProp("The function or data, e.g. Game.exe+1A2B0 or mono:Class:Method")},
                              {"module", stringProp("Which module's code to search, e.g. Game.exe (default: the target's)")},
                              {"max_results", intProp("Default 100, at most 1000")}},
                             {"target"})));
    tools.append(tool("name_function",
                      "Gives a function of the game a name and an optional note, saved with the project (not a change "
                      "to the game). The name is used when decompiling it and code that calls it, and in addresses "
                      "shown by the tools. An empty name and note remove it. Use it to keep track of what you've "
                      "worked out, e.g. name the function that drains hunger.",
                      schema({{"target", stringProp("Any address in the function, e.g. Game.exe+1A2B0 or mono:Class:Method")},
                              {"name", stringProp("e.g. DrainHunger")},
                              {"note", stringProp("Optional: what it does, how you found it")}},
                             {"target", "name"})));
    tools.append(tool("find_strings",
                      "Lists text strings (ASCII or UTF-16) in a module of the game that contain `text` "
                      "(case-insensitive), with their addresses; find_references on an address shows the code "
                      "that uses it. Good for finding the code behind a message, a menu item or a setting name.",
                      schema({{"text", stringProp("Part of the text (empty: all strings)")},
                              {"module", stringProp("Module to search, e.g. Game.exe or UnityPlayer.dll (default: the game's EXE)")},
                              {"max_results", intProp("Default 100, at most 2000")}},
                             {})));
    tools.append(tool("define_types",
                      "Defines types in C for the decompiler (struct, union, enum, typedef), saved with the project: the "
                      "game's objects as you work them out. A struct field with a trailing comment giving its offset "
                      "(int health; // 0x9E8) is put there, so a struct can list just the fields you know. Definitions "
                      "with the name of one already defined replace it. Then give a function a signature that uses them "
                      "(set_function_signature) and its code reads player->health instead of *(int *)(param_1 + 0x9e8).",
                      schema({{"c", stringProp("C declarations, one per line, e.g. struct Player { int health; // 0x9E8 (new "
                                               "line) float speed; // 0x9F0 (new line) };")},
                              {"replace", boolProp("Replace all the types defined so far with these (default: add to them)")}},
                             {"c"})));
    tools.append(tool("list_types", "Shows the types defined with define_types (as C) and the signatures given to functions.",
                      schema({}, {})));
    tools.append(tool("set_function_signature",
                      "Gives a function a signature in C, saved with the project: its name, return type and parameters "
                      "(types from define_types or built in: int, uint, float, double, bool, char, byte, short, longlong, "
                      "void*, ...). The decompiler then shows the function, and calls to it, with these types. In the "
                      "attached game, or with `file` in an EXE or DLL from disk. An empty signature removes it.",
                      schema({{"target", stringProp("The function: an address in it, e.g. Game.exe+1A2B0 (with file: also +1A2B0 "
                                                    "or a function's name)")},
                              {"signature", stringProp("e.g. void TakeDamage(Player *this, float amount)")},
                              {"file", stringProp("Optional: an EXE or DLL from disk instead of the game")}},
                             {"target", "signature"})));
    // Programs from disk, studied without running them (no game needed), as Ghidra does.
    const QJsonObject fileProp = stringProp("Path of an EXE or DLL, e.g. C:\\Games\\Game\\Game.exe (64-bit or 32-bit)");
    const QString fileTarget = "An address (0x140001000), an offset in the file (+1A2B0 or Game.exe+1A2B0), FUN_140001000, "
                               "or a function's name (yours, or an export)";
    tools.append(tool("file_functions",
                      "Studies an EXE or DLL from disk without running it (no game needed): goes through the whole program "
                      "like Ghidra (from the entry point, exports, function table, the calls between functions and code "
                      "addresses in data), then lists its functions with how many functions call each and how many it "
                      "calls. 32-bit programs too. The first call on a file takes a moment; later ones are quick.",
                      schema({{"file", fileProp},
                              {"filter", stringProp("Only functions whose name or address contains this")},
                              {"sort", enumProp({"address", "callers", "size"}, "Order: address (default), most callers, or biggest")},
                              {"max_results", intProp("Default 200, at most 5000")}},
                             {"file"})));
    tools.append(tool("file_decompile",
                      "Decompiles a function of an EXE or DLL from disk to C (Ghidra's decompiler), without running it. "
                      "Starts with who calls it, what it calls (functions and imports) and the strings it uses.",
                      schema({{"file", fileProp}, {"target", stringProp(fileTarget)}, {"max_lines", intProp("Default 300")}},
                             {"file", "target"})));
    tools.append(tool("file_references",
                      "In an EXE or DLL from disk: the instructions that call, jump to, read, write or take the address of "
                      "something (a function, a global, a string from file_strings, or an import like Sleep), and, for a "
                      "function, what it calls and the strings it uses.",
                      schema({{"file", fileProp},
                              {"target", stringProp(fileTarget + ", or an import (Sleep, KERNEL32.dll!Sleep)")},
                              {"max_results", intProp("Default 100, at most 1000")}},
                             {"file", "target"})));
    tools.append(tool("file_strings",
                      "Text strings (ASCII or UTF-16) in an EXE or DLL from disk that contain `text` (case-insensitive), "
                      "each with the functions that use it.",
                      schema({{"file", fileProp},
                              {"text", stringProp("Part of the text (empty: all strings)")},
                              {"max_results", intProp("Default 100, at most 2000")}},
                             {"file"})));
    tools.append(tool("file_search_code",
                      "Searches the decompiled C of every function of an EXE or DLL from disk (or those `filter` picks) for "
                      "lines containing `text`, e.g. a constant, a call or a field offset. Decompiles everything the first "
                      "time, which takes a while for big programs (narrow it with filter); later searches are quick.",
                      schema({{"file", fileProp},
                              {"text", stringProp("Text to find in the C, e.g. 0x9e8 or Sleep(")},
                              {"filter", stringProp("Only functions whose name or address contains this")},
                              {"max_results", intProp("Default 100, at most 2000")}},
                             {"file", "text"})));
    tools.append(tool("file_name_function",
                      "Gives a function of an EXE or DLL from disk a name and an optional note, saved with the project. "
                      "It's used when decompiling it and code that calls it, in the file and in the running game (same "
                      "module, same offset). An empty name and note remove it.",
                      schema({{"file", fileProp},
                              {"target", stringProp(fileTarget)},
                              {"name", stringProp("e.g. DrainHunger")},
                              {"note", stringProp("Optional: what it does, how you found it")}},
                             {"file", "target", "name"})));
    tools.append(tool("export_decompiled",
                      "Writes every function of an EXE or DLL from disk (or those `filter` picks) as C into a new folder: "
                      "functions\\<name>.c each (with its callers, calls and strings), index.tsv (one line per function), "
                      "calls.tsv (who calls what) and strings.tsv (each string and the functions using it). Big programs "
                      "take a long time (tens of thousands of functions): narrow it with filter first if you can.",
                      schema({{"file", fileProp},
                              {"output", stringProp("A new or empty folder")},
                              {"filter", stringProp("Only functions whose name or address contains this")}},
                             {"file", "output"})));
    tools.append(tool("watch_access",
                      "Finds the game code that writes (or reads, or runs) a value: watches it with a CPU breakpoint "
                      "for a few seconds while the game runs and lists each instruction and how often it hit. Ask the "
                      "user to make the value change in the game during the watch (for hunger, just wait). Only one "
                      "watch per game at a time. Each instruction comes with where it was called from; when the "
                      "instruction is shared code (memcpy in a runtime DLL, common in Unreal Blueprint games) the "
                      "callers are the interesting part, and freeze_value is usually the better fix. In Unreal games each "
                      "instruction also lists the Blueprint functions that were running (e.g. BP_PlayerInventory_C.UpdateHunger). " + kTargetHelp,
                      schema({{"target", stringProp("The value (or, for executes, the code address)")},
                              {"kind", enumProp({"writes", "accesses", "executes"}, "Default writes")},
                              {"seconds", intProp("How long to watch; default 5, 1 to 30")},
                              {"type", enumProp(kNumberTypes, "Size of the value for addresses; Unreal paths know it")}},
                             {"target"})));
    tools.append(tool("dissect",
                      "Lays out the memory at a target as fields with live values (the data dissector): Unreal "
                      "objects and structs by their engine fields (names and types), anything else guessed from the "
                      "memory (pointers, doubles, floats, integers). Use it to understand an unknown structure. " + kTargetHelp,
                      schema({{"target", stringProp("What to dissect, e.g. player.PlayerInventory or 1F2A3B4C5D0")},
                              {"size", intProp("Bytes to lay out when guessing; default 256, at most 4096")},
                              {"layout", enumProp({"auto", "guess"}, "auto (default): the Unreal layout when there is one")},
                              {"changed_only", boolProp("Only fields whose value changed in the last 0.5 s")}},
                             {"target"})));
    tools.append(tool("watch_changes",
                      "Finds which fields of a structure change over a few seconds: snapshots it, waits while the game "
                      "runs (ask the user to do something, e.g. take damage), snapshots again and lists the fields "
                      "that differ, before and after. " + kTargetHelp,
                      schema({{"target", stringProp("The structure, e.g. player.PlayerInventory or an address")},
                              {"seconds", intProp("How long to wait between the snapshots; default 5, 1 to 30")},
                              {"size", intProp("Bytes to compare when there's no Unreal layout; default 256, at most 4096")}},
                             {"target"})));
    tools.append(tool("set_game_speed",
                      "Makes the whole game run faster or slower: 1 is normal, 2 twice as fast, 0.5 half speed; 0.01 "
                      "to 20. Everything speeds up, including timers such as hunger. Two ways: 'world' (Unreal Engine "
                      "games only) sets the world's time dilation, like Unreal's slomo command, and resets when a new "
                      "map loads; 'clock' (the speedhack, any game without anti-cheat) makes the game's clocks run "
                      "faster or slower through MMOD's in-game helper. 'auto' (default) uses world in Unreal games and "
                      "clock otherwise. 'character' (Unreal only) speeds up just the player character (its own time "
                      "dilation): it moves and animates faster while the rest of the world, timers included, stays "
                      "normal; use it for 'make me run faster'. The user is asked to approve it first; undo puts the "
                      "old speed back. Single-player only.",
                      schema({{"speed", QJsonObject{{"type", "number"}, {"description", "e.g. 2 or 0.5"}}},
                              {"reason", stringProp("One sentence for the user explaining the change")},
                              {"method", enumProp({"auto", "world", "clock", "character"}, "Default auto")}},
                             {"speed", "reason"})));
    tools.append(tool("assemble",
                      "Assembles x86-64 instructions (Intel syntax, one per line) as Auto Assembler code: numbers are "
                      "hex unless written #decimal, and symbols like Game.exe+1A2B0 work. Returns the bytes and how "
                      "they disassemble. Changes nothing.",
                      schema({{"code", stringProp("e.g. 'mov dword ptr [rcx], #100' or 'jmp Game.exe+3C80'")},
                              {"address", stringProp("Where the code would go (matters for jumps); default: the game's main module")}},
                             {"code"})));
    tools.append(tool("injection_template",
                      "A ready-to-edit Auto Assembler code injection script for the instruction(s) at an address "
                      "(find one with watch_access): jumps from there to new memory that runs your code, then the "
                      "original instructions. Fill in the '// Your code here' part, check it with check_script, then "
                      "run_script. With aob=true the place is found by a byte pattern, which survives small game updates.",
                      schema({{"address", stringProp("The instruction, e.g. Game.exe+1A2B0")},
                              {"aob", boolProp("Find the place by bytes (default false)")}},
                             {"address"})));
    tools.append(tool("check_script",
                      "Checks an Auto Assembler script without changing the game: parses it, assembles it, runs its "
                      "asserts and aobscans, and reports what it would write (or the problem and its line).",
                      schema({{"script", stringProp("The whole script, with [ENABLE] and [DISABLE] parts")},
                              {"section", enumProp({"enable", "disable"}, "Which part to check; default enable")}},
                             {"script"})));
    tools.append(tool("run_script",
                      "Runs the [ENABLE] (or [DISABLE]) part of an Auto Assembler script in the game, e.g. a code "
                      "injection. The user is asked to approve it first; undo runs the other part. Check it with "
                      "check_script first. `name` identifies the script (its memory is remembered under it, and it "
                      "shows in MMOD's Scripts tab).",
                      schema({{"script", stringProp("The whole script, with [ENABLE] and [DISABLE] parts")},
                              {"name", stringProp("A short name, e.g. 'Infinite stamina'")},
                              {"section", enumProp({"enable", "disable"}, "Default enable")},
                              {"reason", stringProp("One sentence for the user explaining the change")}},
                             {"script", "name", "reason"})));
    tools.append(tool("check_lua",
                      "Checks a Lua script's syntax without running it; reports the problem and its line.",
                      schema({{"code", stringProp("The Lua script")}}, {"code"})));
    tools.append(tool("run_lua",
                      "Runs a Lua 5.4 script in MMOD (the user is asked to approve it first). Scripts automate what "
                      "the other tools do one step at a time: loops, timers, hotkeys. Functions: readInteger/readFloat/"
                      "readDouble/readQword/readByte/readValue(addr, type) and the matching write functions, "
                      "readString/writeString, readBytes/writeBytes, getAddress(text), getModule(name), "
                      "aobScan(pattern[, module]), autoAssemble(script[, disable]), assemble, disassemble, "
                      "scan.first/next/results, unreal.read(path)/unreal.write(path, value), unreal.object(path) "
                      "(fields by name, e.g. unreal.object('player').PlayerInventory.CurrentHunger = 100), "
                      "unreal.find(name), unreal.setGameSpeed(x), unreal.console(cmd)/unreal.call(object, fn, args...)/unreal.position()/unreal.teleport(x, y, z)/unreal.fly(on), unity.scene()/unity.children(id)/unity.all()/unity.setPosition(id, x, y, z)/unity.setActive(id, on), mono.find(class)/mono.read(path)/mono.write(path, value)/"
                      "mono.instances(class)/mono.method('Class:Method')/mono.call('Class:Method', args...) (Unity Mono games; call runs a static C# method on the game's main thread), "
                      "addressList.get/getValue/setValue/setFrozen/add, "
                      "memory(addr):int32(off)/setFloat(off, v)/follow(off), createTimer(ms, fn), "
                      "createHotkey('F5', fn), sleep(ms), print. Addresses can be numbers or text (Game.exe+1A2B0, "
                      "pointer chains, Unreal paths, mono: paths). No file or program access. Returns what it printed. Timers and "
                      "hotkeys keep running after it returns (it shows in MMOD's Scripts tab); undo stops it and puts "
                      "back the memory it wrote and the Auto Assembler scripts it enabled. Check it with check_lua first.",
                      schema({{"code", stringProp("The Lua script")},
                              {"name", stringProp("A short name, e.g. 'Hunger top-up' (running it again replaces it)")},
                              {"reason", stringProp("One sentence for the user explaining the change")}},
                             {"code", "name", "reason"})));
    tools.append(tool("test_helper",
                      "Checks that MMOD can run code inside the game, which some features need (the speedhack): "
                      "loads MMOD's small helper DLL into the game, checks it answers, and removes it again. The "
                      "user is asked to approve it first. Refused if anti-cheat is running in the game (get_context "
                      "shows what anti-cheat MMOD found); MMOD is for single-player and offline games.",
                      schema({{"reason", stringProp("One sentence for the user explaining why")}}, {"reason"})));
    tools.append(tool("mono_connect",
                      "Unity games, Mono or IL2CPP (get_context says so): connects to the game's C# runtime so the "
                      "mono_ tools and mono: paths work. Loads MMOD's helper into the game; the user is asked to "
                      "approve it first. Refused if anti-cheat is running. The helper leaves when MMOD detaches.",
                      schema({{"reason", stringProp("One sentence for the user explaining why")}}, {"reason"})));
    tools.append(tool("mono_find_classes",
                      "Unity games (Mono or IL2CPP), after mono_connect. Finds C# classes whose full name contains `query` "
                      "(case-insensitive), e.g. 'Health', 'Player', 'Inventory'. The game's own code is in the "
                      "Assembly-CSharp assembly (the default); pass assembly='*' for every assembly.",
                      schema({{"query", stringProp("Part of the class name")},
                              {"assembly", stringProp("Default Assembly-CSharp; '*' for all")},
                              {"max_results", intProp("Default 50, at most 500")}},
                             {"query"})));
    tools.append(tool("mono_describe",
                      "Unity games (Mono or IL2CPP), after mono_connect. With a class name (Namespace.Class, or just Class if "
                      "unique; nested as Outer+Inner): its fields (static ones with live values) and methods. With a "
                      "Mono path (mono:Game.GameManager.instance.player, mono:object:<hex>): the fields of the object "
                      "or struct it leads to, with live values. Static fields start paths (look for singletons like "
                      "Instance or instance); for other objects use mono_find_objects.",
                      schema({{"target", stringProp("A class name or a mono: path")},
                              {"filter", stringProp("Only fields/methods whose name or type contains this (case-insensitive)")},
                              {"max_fields", intProp("Default 150")}},
                             {"target"})));
    tools.append(tool("unreal_functions",
                      "Unreal Engine games: the functions an object can run (Blueprint and C++), with their parameters, "
                      "e.g. to find SetHealth or AddItem. `target` is an Unreal path to an object (player, world..., "
                      "object:N). Static library functions are found on their class (object:N of the class).",
                      schema({{"target", stringProp("The object, e.g. player or object:1234")},
                              {"filter", stringProp("Only functions whose name contains this")}},
                             {"target"})));
    tools.append(tool("unreal_call",
                      "Unreal Engine games: calls one of an object's functions (from unreal_functions) through the "
                      "engine, on the game thread, as the game's own code would, and returns what it gave back. One "
                      "text per input parameter: numbers, true/false, enum values by name, text for strings, x,y,z for "
                      "Vectors, and object:N or null for objects. The user approves it first; undo can't take it back, so "
                      "prefer functions that only read, or ones the game uses for this (SetHealth, AddItem).",
                      schema({{"target", stringProp("The object to call it on (static functions: anything)")},
                              {"function", stringProp("The function's name")},
                              {"arguments", QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "string"}}},
                                                        {"description", "One text per input parameter, in order"}}},
                              {"reason", stringProp("One sentence for the user")}},
                             {"target", "function", "reason"})));
    tools.append(tool("unreal_teleport",
                      "Unreal Engine games: moves the player (K2_SetActorLocation, as a teleport) to a place (`to`, x,y,z) "
                      "or by an amount (`by`, x,y,z; Unreal units are centimetres, Z is up). Without either it just says "
                      "where the player is. The user approves a move first; undo moves the player back.",
                      schema({{"to", stringProp("x,y,z to go to")},
                              {"by", stringProp("x,y,z to move by, e.g. 0,0,500 for 5 m up")},
                              {"reason", stringProp("One sentence for the user (for a move)")}})));
    tools.append(tool("unreal_spawn_classes",
                      "Unreal Engine games: the actor classes that can be placed in the world now (loaded ones: native "
                      "and Blueprint), by part of their name, for unreal_spawn. With all, also every Blueprint class in "
                      "the game's list of assets, loaded or not, as paths (unreal_spawn loads one first; that's a call "
                      "into the game, which this reading also makes once). Reads only.",
                      schema({{"filter", stringProp("Part of the class name or path, e.g. Pickup, Vehicle, BP_ (empty: all)")},
                              {"all", QJsonObject{{"type", "boolean"}, {"description", "Also classes not loaded yet (default false)"}}}})));
    tools.append(tool("unreal_spawn",
                      "Unreal Engine games: puts a new actor of a class (from unreal_spawn_classes) in the world in "
                      "front of the player, the engine's own way (BeginDeferredActorSpawnFromClass). A class's path "
                      "(/Game/Items/BP_Torch.BP_Torch_C) is loaded first if the game hasn't loaded it. Some classes "
                      "need the game's own setup and do nothing. The user approves it first; undo takes it out again.",
                      schema({{"class", stringProp("A loaded class's name (BP_HealthPickup_C) or a class's path")},
                              {"distance", QJsonObject{{"type", "number"}, {"description", "Furthest metres along where the player looks (default 3); nearer if something is in the way"}}},
                              {"reason", stringProp("One sentence for the user")}},
                             {"class", "reason"})));
    tools.append(tool("unreal_fly",
                      "Unreal Engine games: lets the player fly (CharacterMovement's Flying mode; it flies where it "
                      "looks) and/or walk through walls (no collision), or puts it back to walking. The user approves it "
                      "first; undo puts the previous state back.",
                      schema({{"fly", QJsonObject{{"type", "boolean"}, {"description", "Fly (true) or walk (false)"}}},
                              {"through_walls", QJsonObject{{"type", "boolean"}, {"description", "Pass through walls"}}},
                              {"reason", stringProp("One sentence for the user")}},
                             {"fly", "reason"})));
    tools.append(tool("export_trainer",
                      "Writes a standalone trainer for the attached game: an EXE (MMOD-Trainer.exe with the cheats "
                      "added) that the player runs next to the game, each cheat switched on and off with a checkbox or "
                      "its hotkey. Cheats come from `cheats` (each an object: name, optional hotkey such as F1 or "
                      "Ctrl+H, and one of lua (a Lua script, as run_lua; its onDisable() runs when switched off), "
                      "auto_assembler (a script with [ENABLE] and [DISABLE]) or target + value (+ type) to keep a value, "
                      "as freeze_value; game paths become pointer chains, so they work after a restart) and/or from "
                      "`lua_files` (.lua files: one cheat each, named after the file, or by a '-- name: ...' line, with "
                      "a '-- hotkey: F1' line for its hotkey). The user approves it first. An existing file isn't "
                      "overwritten.",
                      schema({{"path", stringProp("Where to write it, ending in .exe")},
                              {"title", stringProp("The trainer window's title (default: '<game> trainer')")},
                              {"cheats", QJsonObject{{"type", "array"},
                                                     {"items", QJsonObject{{"type", "object"}}},
                                                     {"description", "Cheats: {name, hotkey, lua | auto_assembler | target + value + type}"}}},
                              {"lua_files", QJsonObject{{"type", "array"},
                                                        {"items", QJsonObject{{"type", "string"}}},
                                                        {"description", "Paths of .lua files, one cheat each"}}},
                              {"library", QJsonObject{{"type", "array"},
                                                      {"items", QJsonObject{{"type", "string"}}},
                                                      {"description", "Names of cheats from the cheat library (see cheat_library)"}}},
                              {"reason", stringProp("One sentence for the user")}},
                             {"path", "reason"})));
    tools.append(tool("unreal_console",
                      "Unreal Engine games: runs a console command in the game, as if typed into its console (through "
                      "the engine's ExecuteConsoleCommand on the game thread), e.g. 'stat fps' or 'slomo 0.5'. Shipping "
                      "games leave many commands out; those do nothing. Commands that go online (open <address>, "
                      "travel, connect) are refused. The user approves it first; undo can't take it back.",
                      schema({{"command", stringProp("The command, one line")},
                              {"reason", stringProp("One sentence for the user")}},
                             {"command", "reason"})));
    tools.append(tool("unreal_unlock_console",
                      "Unreal Engine games: says whether the game has its in-game console and which keys open it, and "
                      "if the game left the console out, makes it (the user approves that first).",
                      schema({{"reason", stringProp("One sentence for the user")}}, {"reason"})));
    tools.append(tool("unity_scene",
                      "Unity games, after mono_connect: the loaded scenes' objects, like Unity's hierarchy. Without "
                      "`object`: each scene's top-level objects; with an object's ID or name: that object and its children. "
                      "Each line: ID, name, active or not, how many children, position and scale; with an object, "
                      "also its components (Transform, the game's own scripts) as paths for mono_describe.",
                      schema({{"object", stringProp("An object's ID (from an earlier unity_scene) or a game object's name, to list its children")}})));
    tools.append(tool("unity_material",
                      "Unity games, after mono_connect: a material's shader properties (colours, numbers, vectors, "
                      "textures) with their values, read through Unity itself. `target` is a Renderer (its materials) or a "
                      "Material: object:<hex> (from mono_find_objects or unity_scene's components), a mono: path to a "
                      "field holding one, or its name. For a Renderer it also says whether it has override values "
                      "(a MaterialPropertyBlock): those win over the material's, and games often set them every frame, "
                      "so a change to the material wouldn't show. The answer says how to change a value with mono_call "
                      "(undo sets it back). Needs Unity 2019.3 or newer to list the properties. Reads only.",
                      schema({{"target", stringProp("The Renderer or Material")},
                              {"filter", stringProp("Only properties whose name contains this (case-insensitive)")}},
                             {"target"})));
    tools.append(tool("unity_scene_set",
                      "Unity games, after mono_connect: changes an object in the scene (from unity_scene) on the game's "
                      "main thread: `active` (true/false hides or shows it with its children), `position` (world, "
                      "x,y,z) or `scale` (local, x,y,z). The user approves it first; undo puts the old value back.",
                      schema({{"object", stringProp("The object's ID from unity_scene, or its name")},
                              {"field", enumProp({"active", "position", "scale"}, "What to change")},
                              {"value", stringProp("true/false for active; x,y,z for position and scale")},
                              {"reason", stringProp("One sentence for the user")}},
                             {"object", "field", "value", "reason"})));
    tools.append(tool("unity_prefabs",
                      "Unity games, after mono_connect: what the game has loaded but isn't in a scene (prefabs: the "
                      "templates it makes copies of, such as items, enemies or props), by part of their name, with IDs "
                      "for unity_spawn. With all, also every prefab in the game's Resources folders, loaded or not, "
                      "as paths (read from the game's files; unity_spawn loads one first). Reads only.",
                      schema({{"filter", stringProp("Part of the name, e.g. Crate, Enemy (empty: all)")},
                              {"all", QJsonObject{{"type", "boolean"}, {"description", "Also prefabs not loaded yet, from the Resources folders (default false)"}}}})));
    tools.append(tool("unity_spawn",
                      "Unity games, after mono_connect: puts a copy of an object (a prefab from unity_prefabs, or an "
                      "object in the scene from unity_scene) where the camera looks, on the floor (Object.Instantiate, "
                      "on the game's main thread). Some copies need the game's own setup and do nothing. The user "
                      "approves it first; undo takes it out again.",
                      schema({{"object", stringProp("The ID of what to copy (unity_prefabs or unity_scene), or its name")},
                              {"path", stringProp("Or a Resources path from unity_prefabs with all (loaded first)")},
                              {"distance", QJsonObject{{"type", "number"}, {"description", "Furthest metres along where the camera looks (default 3); nearer if something is in the way"}}},
                              {"reason", stringProp("One sentence for the user")}},
                             {"reason"})));
    tools.append(tool("mono_find_objects",
                      "Unity games (Mono or IL2CPP), after mono_connect. Lists the objects of a C# class in the game's memory, "
                      "as mono:object:<hex> paths (use them with mono_describe, read_value, write_value, "
                      "add_to_address_list; they're valid until the object goes away).",
                      schema({{"class", stringProp("Namespace.Class, or Class if unique")},
                              {"max_results", intProp("Default 20, at most 200")}},
                             {"class"})));
    tools.append(tool("csharp_source",
                      "Unity games that use Mono, after mono_connect: a class's (or one method's) real C# code, "
                      "decompiled from the game's assembly on disk by ILSpy's decompiler. The easiest way to understand "
                      "game logic in Mono games. Not for IL2CPP games (no C# is left there; use decompile on a method).",
                      schema({{"class", stringProp("Namespace.Class, or Class if unique")},
                              {"method", stringProp("Optional: one method or property")},
                              {"max_lines", intProp("Default 400")}},
                             {"class"})));
    tools.append(tool("dump_game",
                      "Copies what's in a game's files out into a new folder, readable (Unity, Godot 3 and 4, GameMaker, RPG Maker MV/MZ, Ren'Py and Unreal games): the C# "
                      "code as C# projects (Unity Mono games; every class of the game's own assemblies, decompiled by "
                      "ILSpy; IL2CPP games: outlines of their classes, when attached to the game and after mono_connect) or a Godot game's GDScript (compiled scripts turned back into text; a Godot C# game's "
                      "code as C# projects), textures as "
                      "PNG, meshes as OBJ, sounds as OGG/WAV/MP3, text assets, fonts and videos (`other`: for Godot, every file in its pack as it is), named by the game's own "
                      "asset paths where it keeps them; exact copies are written once, and what couldn't be dumped is "
                      "said. Unreal games: a list of the files in each .pak and .utoc container (Unreal file lists), and "
                      "the .pak files that aren't Oodle-compressed or encrypted, as they are (under Files); containers "
                      "whose list of files is encrypted are named. RPG Maker MV/MZ games: data/ as text, js/ as scripts, "
                      "images and sounds (encrypted ones decrypted with the game's key) and the rest under Files. Ren'Py games: the files "
                      "loose in game/ and in its .rpa archives (scripts as .rpy; compiled-only .rpyc as they are). GameMaker games: "
                      "data.win's strings and names (Text), texture pages as PNG, sounds by name (audiogroup files too), and the "
                      "game's loose files (which can go back); its GML bytecode isn't decompiled. Only the files on disk are read (the game isn't touched; attaching isn't needed when `game` "
                      "is given). Big games can take minutes and many GB: pick `kinds`. The output folder must be new or "
                      "empty.",
                      schema({{"output", stringProp("The folder to write into (new or empty)")},
                              {"game", stringProp("The game's folder or .exe (default: the attached game's)")},
                              {"kinds", stringProp("Comma-separated: scripts, textures, models, audio, text, other (default: all)")},
                              {"all_assemblies", QJsonObject{{"type", "boolean"},
                                                             {"description", "Unity Mono: also Unity's and .NET's own assemblies"}}}},
                             {"output"})));
    tools.append(tool("mono_outline_classes",
                      "Unity games (Mono or IL2CPP), after mono_connect: writes an outline of every class in the game's "
                      "own assemblies (or all with all_assemblies) as .cs files into `output` (<assembly>/<namespace>/"
                      "<class>.cs): fields with their offsets in an object, methods with their parameters and (IL2CPP) "
                      "where their compiled code is, as GameAssembly.dll+0x…; no method bodies. For IL2CPP games this "
                      "is the most of their C# there is (dump_game writes it too when connected). The output folder must "
                      "be new or empty.",
                      schema({{"output", stringProp("The folder to write into (new or empty)")},
                              {"all_assemblies", QJsonObject{{"type", "boolean"},
                                                             {"description", "Also Unity's and .NET's own assemblies"}}}},
                             {"output"})));
    tools.append(tool("put_back_game_files",
                      "Puts edited files back into a game: the files in a folder made by dump_game that were changed "
                      "since (found by their checksums in the folder's mmod-dump.json) go back into the game file they "
                      "came from. Godot 4 games' .pck packs so far: files dumped as they are (text, data, files under "
                      "Files), textures (a PNG or WebP, made into the game's texture again, without mipmaps) and "
                      "decompiled GDScript (the text goes in place of the compiled script). Unity games: text assets and "
                      "textures (a PNG, made into an uncompressed texture) in the game's .assets files, not yet those in "
                      "asset bundles. RPG Maker MV/MZ games: each changed file in place of the game's own (images and sounds "
                      "encrypted again where the game's are). Ren'Py games: each changed file goes in loose, in game/ "
                      "(Ren'Py reads it before its archives), and a changed script's compiled .rpyc is taken out of its archive. Converted sounds and models can't go back yet. The game must be closed. The game's own pack is backed up first (outside its "
                      "folder) and each time the new one is made from that backup, so files changed back to as dumped "
                      "go back to the game's own; restore_game_files undoes it all. Refused for games with anti-cheat, "
                      "encrypted packs, packs inside the .exe, and dumps made from another version of the game. "
                      "The user approves it first, with the list of files.",
                      schema({{"dump_folder", stringProp("The folder dump_game wrote (it has mmod-dump.json in it)")},
                              {"game", stringProp("The game's folder, only if it moved since the dump")},
                              {"reason", stringProp("One sentence for the user")}},
                             {"dump_folder", "reason"})));
    tools.append(tool("mods_list",
                      "The mods MMOD keeps for a game (Tools > Mods): each one's name, whether it's on, where in the "
                      "game's folder its files go and how many there are. With mod, also that mod's files. Mods are "
                      "added with mods_add and switched with mods_switch.",
                      schema({{"game", stringProp("The game's folder (where its .exe is)")},
                              {"mod", stringProp("A mod's name, to list its files")}},
                             {"game"})));
    tools.append(tool("save_values",
                      "The named values in a game's save file, as Tools > Edit a save file shows them: JSON, key = "
                      "value settings files, Godot's binary values, Unreal's .sav files (a SaveGame's properties, "
                      "lists, maps and structs) and RPG Maker MV/MZ saves (unpacked). Each line is a value's name, its value and its kind. Read-only; "
                      "the user changes values in the save editor (it keeps a backup).",
                      schema({{"path", stringProp("The save file")},
                              {"filter", stringProp("Only values whose name has this text in it")}},
                             {"path"})));
    tools.append(tool("mods_add",
                      "Adds a mod to a game's list in Tools > Mods from a folder or a .zip file: its files are copied "
                      "(a zip unpacked) into MMOD's own mod folder, not into the game; mods_switch puts it in the game. "
                      "install_to is where in the game's folder its files go (e.g. Mods, BepInEx/plugins, "
                      "Content/Paks/~mods); empty for the game's top folder. A zip or folder with one folder in it "
                      "named like it is unwrapped.",
                      schema({{"game", stringProp("The game's folder")},
                              {"source", stringProp("The mod's folder or .zip file")},
                              {"name", stringProp("Its name in the list (default: the folder's or zip's name)")},
                              {"install_to", stringProp("Where in the game's folder its files go (default: the top folder)")}},
                             {"game", "source"})));
    tools.append(tool("mods_switch",
                      "Switches a mod from mods_list on (its files copied into the game, the game's own files it "
                      "replaces backed up first) or off (those put back, the files it added taken out; files changed "
                      "since, e.g. by a game update, are left and said). Refused when another mod that's on has files "
                      "in the same places, and for games with anti-cheat. The game should be closed. The user "
                      "approves it first, with the files it changes.",
                      schema({{"game", stringProp("The game's folder")},
                              {"mod", stringProp("The mod's name")},
                              {"on", QJsonObject{{"type", "boolean"}, {"description", "true: on; false: off"}}},
                              {"reason", stringProp("One sentence for the user")}},
                             {"game", "mod", "on", "reason"})));
    tools.append(tool("restore_game_files",
                      "Undoes put_back_game_files: puts the game's own files back from MMOD's backups. Files that "
                      "changed since MMOD wrote them (the game was updated) are left alone and said. The game must be "
                      "closed. The user approves it first.",
                      schema({{"game", stringProp("The game's folder")},
                              {"reason", stringProp("One sentence for the user")}},
                             {"game", "reason"})));
    tools.append(tool("mono_method",
                      "Unity games (Mono or IL2CPP), after mono_connect. The address of a C# method's compiled code "
                      "(Mono compiles it first if it hasn't run yet), for disassemble, watch_access results or "
                      "Auto Assembler scripts (which can also write \"mono:Namespace.Class:Method\" as an address).",
                      schema({{"method", stringProp("Namespace.Class:Method, e.g. PlayerHealth:TakeDamage")}}, {"method"})));
    tools.append(tool("pointer_scan",
                      "Finds pointer chains from the game's files (Module.exe+offset -> offset -> ...) to an address: the "
                      "way to find a value again after the game restarts when it's in memory that moves, and to make "
                      "trainer entries that keep working. Then restart the game, find the value again (scan_first), and "
                      "pointer_rescan with its new address: only chains that lead to it again are kept. Do that two or "
                      "three times, also checking the value against what the game shows, and confirm a chain over time "
                      "(across loading screens) before relying on it. Results can be saved to a .mmodptr file (MMOD's "
                      "Pointer Scanner opens them). Takes seconds to a minute in big games.",
                      schema({{"target", stringProp("The value's address now (hex, Module.exe+offset, a pointer chain, or a "
                                                    "mono:/godot: path)")},
                              {"max_depth", intProp("Most pointers in a chain, 1 to 7; default 5")},
                              {"max_offset", intProp("Largest offset after each pointer, in bytes; default 4096")},
                              {"file", stringProp("Optional: save the chains to this .mmodptr file")},
                              {"type", stringProp("The value's type, noted in the file (default int32)")}},
                             {"target"})));
    tools.append(tool("pointer_rescan",
                      "After the game restarted (or later on, to weed out chains that only worked by chance): keeps the "
                      "chains from the last pointer_scan (or a .mmodptr file) that lead to the value's address now.",
                      schema({{"target", stringProp("The value's address now (find it again first)")},
                              {"file", stringProp("Optional: a .mmodptr file to rescan instead of the last results "
                                                  "(the kept chains are written back to it)")}},
                             {"target"})));
    tools.append(tool("mono_call",
                      "Unity games (Mono or IL2CPP), after mono_connect: runs one of the game's static C# methods on its "
                      "main thread, as the game itself would, e.g. a debug or console command the game has (find them "
                      "with mono_find_classes, mono_describe and csharp_source). The user is asked to approve it first; "
                      "undo can't take back what the method did, so read its code with csharp_source before proposing "
                      "it. Arguments, one per parameter: numbers, true/false, enums as numbers, text for strings (null "
                      "for none), 1,2,3 for structs of numbers (a Vector3), and for objects null, object:<hex address> "
                      "(from mono_find_objects), or for Unity objects (assets such as item prefabs, or things in the "
                      "scene) the name of one (one switched on in the scene first, if several have it); if no object "
                      "has that name, the error lists the names there are. A System.Type parameter takes a class's "
                      "full name (UnityEngine.Light, e.g. for GameObject:AddComponent(System.Type)). A "
                      "method that isn't static needs `on`, the object to call it on (virtual methods run that object's "
                      "own override); for a struct's method (a Vector3's), `on` is a mono: path to a field holding the struct "
                      "(the method runs on it there, so it can change it) or its fields as numbers (1,2,3: a copy). "
                      "Write the parameters as mono_describe shows them (IL2CPP games: System.Int32 and so on).",
                      schema({{"method", stringProp("Namespace.Class:Method, with the parameters as mono_describe shows "
                                                    "them if there are several with that name, e.g. Game.Shop:Buy(Item,int)")},
                              {"arguments", QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "string"}}},
                                                        {"description", "One text per parameter, in order"}}},
                              {"on", stringProp("For methods that aren't static: the object, as object:<hex address>, a "
                                                "mono: path to a field holding it (e.g. "
                                                "mono:Game.GameManager.instance.player), or a Unity object's name (one "
                                                "switched on in the scene first, if several have it); for a "
                                                "struct's method, a mono: path to the struct field or its fields as numbers")},
                              {"reason", stringProp("One sentence for the user explaining the call")}},
                             {"method", "reason"})));
    tools.append(tool("godot_tree",
                      "Godot 4 games (get_context says so): the scene tree, as node names with their class, from a node "
                      "down (the root's children by default). Nodes with a script show how many variables it has. Use "
                      "it to find the player or the game's state, then godot_describe a node.",
                      schema({{"path", stringProp("A node to start from, e.g. main or main/Player (default: the root)")},
                              {"depth", intProp("How many levels below it; default 2, at most 8")},
                              {"filter", stringProp("Only nodes whose name contains this (searches the whole tree below)")}},
                             {})));
    tools.append(tool("godot_describe",
                      "Godot 4 games: a node's class, parent, children and its GDScript's variables with live values, each "
                      "with its godot: path for read_value, write_value, freeze_value and add_to_address_list (bool, int "
                      "and float variables).",
                      schema({{"path", stringProp("The node, e.g. main/Player or godot:main/Player")}}, {"path"})));
    tools.append(tool("rename_csharp",
                      "Unity games (Mono or IL2CPP), after mono_connect. Gives an obfuscated class, field or method "
                      "(shown as a stand-in such as Class_SDM0EEAA, float_TV0A51PW or Method_NDK6YMDP) a name of your "
                      "own once you've worked out what it is, e.g. the class that holds the ghost's state -> Ghost. "
                      "Saved with the project (not a change to the game); the new name then shows everywhere and "
                      "works in paths, Lua and the other tools, and the stand-in keeps working too. Only obfuscated "
                      "names can be renamed. An empty name goes back to the stand-in.",
                      schema({{"target", stringProp("A class (Class_SDM0EEAA), a field (Class_SDM0EEAA.float_TV0A51PW) or a "
                                                    "method (Class_SDM0EEAA:Method_NDK6YMDP), by any of its names")},
                              {"name", stringProp("e.g. Ghost, huntSpeed, StartHunt: letters, digits and _")}},
                             {"target", "name"})));
    tools.append(tool("suggest_csharp_names",
                      "Unity games (Mono or IL2CPP), after mono_connect. Suggests names for an obfuscated class and its "
                      "obfuscated fields from clues in the game: the names of the game objects its objects are on (for "
                      "components), what other classes call their fields of its type, a "
                      "static field of its own type (a singleton's Instance), and fields whose type is unique in the "
                      "class. Nothing is renamed: check each suggestion against what you know, then use rename_csharp. "
                      "Looking for the class's name reads every class of its assembly (as opening each in the Unity "
                      "tab would), which takes a few seconds.",
                      schema({{"class", stringProp("The class, e.g. Class_SDM0EEAA or Ns_PJCZG692.Class_SDM0EEAA")}}, {"class"})));
    tools.append(tool("disable_instruction",
                      "Disables one instruction in the game's code by replacing it with NOPs, e.g. the one that "
                      "drains hunger (found with watch_access). The user is asked to approve it first; undo restores "
                      "the original bytes. Changes game behaviour until the game restarts. Refused for shared code in "
                      "Windows or C runtime DLLs (it would break the whole game).",
                      schema({{"address", stringProp("Address of the instruction, e.g. Game.exe+1A2B0")},
                              {"reason", stringProp("One sentence for the user explaining the change")}},
                             {"address", "reason"})));
    return tools;
}

bool Toolbox::needsApproval(const QString& name) {
    return name == QLatin1String("write_value") || name == QLatin1String("freeze_value") || name == QLatin1String("run_script") ||
           name == QLatin1String("set_game_speed") || name == QLatin1String("run_lua") ||
           name == QLatin1String("test_helper") || name == QLatin1String("mono_connect") ||
           name == QLatin1String("disable_instruction") || name == QLatin1String("mono_call") ||
           name == QLatin1String("unity_scene_set") || name == QLatin1String("unreal_console") ||
           name == QLatin1String("unreal_unlock_console") || name == QLatin1String("unreal_call") ||
           name == QLatin1String("unreal_teleport") || name == QLatin1String("unreal_fly") || name == QLatin1String("unreal_spawn") ||
           name == QLatin1String("unity_spawn") ||
           name == QLatin1String("export_trainer") || name == QLatin1String("put_back_game_files") ||
           name == QLatin1String("restore_game_files") || name == QLatin1String("mods_switch");
}

bool Toolbox::runsInBackground(const QString& name) {
    return name == QLatin1String("scan_first") || name == QLatin1String("scan_next") ||
           name == QLatin1String("unreal_find_objects") || name == QLatin1String("watch_access") ||
           name == QLatin1String("watch_changes") || name == QLatin1String("pointer_scan") ||
           name == QLatin1String("pointer_rescan") || name == QLatin1String("dump_game") ||
           name == QLatin1String("unreal_save_usmap") || name == QLatin1String("unreal_spawn_classes") ||
           name == QLatin1String("mono_outline_classes") || name == QLatin1String("unity_material") || (isFileTool(name) && name != QLatin1String("file_name_function"));
}

void Toolbox::setProcess(mmod::Process* process, const mmod::ModuleMap& modules) {
    process_ = process;
    modules_ = modules;
    godot_.reset();
    godotChecked_ = 0;
    scanner_ = process ? std::make_shared<mmod::Scanner>(*process) : nullptr;
    assembler_ = process ? std::make_shared<mmod::AutoAssembler>(*process) : nullptr;
    if (assembler_) {
        assembler_->set_modules(modules);
        assembler_->set_symbol_resolver(monoSymbols(process->pid()));
    }
    scanBusy_ = nullptr;
    if (!process) reader_.reset();
    undo_.clear();  // undo entries belong to that process
}

void Toolbox::shareScanner(std::shared_ptr<mmod::Scanner> scanner, std::function<QString()> busy) {
    scanner_ = std::move(scanner);
    scanBusy_ = std::move(busy);
}

// ---- Running --------------------------------------------------------------------------------

ToolResult Toolbox::run(const ToolCall& call) {
    const QString& n = call.name;
    if (n == "get_context") return getContext();
    if (n == "diagnose") return ToolResult{diagnose()};
    if (n == "cheat_library") {
        const QString wanted = call.input.value("name").toString().trimmed();
        QStringList lines;
        for (const auto& cheat : cheatLibrary()) {
            if (!wanted.isEmpty()) {
                if (cheat.name.compare(wanted, Qt::CaseInsensitive) == 0) {
                    return ToolResult{QStringLiteral("%1 (%2):\n%3").arg(cheat.name, cheat.description, cheat.script)};
                }
                continue;
            }
            lines << QStringLiteral("%1%2: %3").arg(cheat.name, cheat.builtIn ? QString() : QStringLiteral(" (the user's)"),
                                                     cheat.description.isEmpty() ? QStringLiteral("(no description)") : cheat.description);
        }
        if (!wanted.isEmpty()) return ToolResult{"No cheat named " + wanted + " in the library.", true};
        return ToolResult{QStringLiteral("The cheat library (%1):\n%2").arg(lines.size()).arg(lines.join('\n'))};
    }
    if (n == "unreal_changes") return unrealChanges(call.input);
    if (n == "unreal_save_usmap") return unrealSaveUsmap(call.input);
    if (n == "unreal_spawn_classes") {
        if (!process_ || !reader_) return {"This isn't an Unreal Engine game MMOD can read.", true};
        const QString filter = call.input.value("filter").toString().trimmed();
        const auto found = mmod::unreal::spawnable_classes(*reader_, filter.toStdString(), 300);
        QStringList names;
        for (const auto& f : found) names << QString::fromStdString(f);
        QString text = names.isEmpty() ? QStringLiteral("No loaded actor class has that in its name.")
                                       : QStringLiteral("%1 loaded class(es) that can be placed (unreal_spawn):\n%2").arg(names.size()).arg(names.join('\n'));
        if (call.input.value("all").toBool()) {
            std::string error;
            const auto pe = mmod::unreal::find_process_event(*reader_, *process_, &error);
            auto helper = pe ? mmod::HelperConnection::load(*process_, mmod::ModuleMap(process_->modules()), mmod::default_helper_path(), &error)
                             : nullptr;
            const auto all = helper ? mmod::unreal::registry_classes(*reader_, *process_, *helper, *pe, &error) : std::vector<std::string>{};
            QStringList paths;
            for (const auto& c : all) {
                const QString path = QString::fromStdString(c);
                if (filter.isEmpty() || path.contains(filter, Qt::CaseInsensitive)) paths << path;
            }
            if (all.empty()) {
                text += QStringLiteral("\nThe game's list of assets couldn't be read: %1").arg(QString::fromStdString(error));
            } else {
                const int total = static_cast<int>(paths.size());
                if (paths.size() > 300) paths = paths.mid(0, 300);
                text += QStringLiteral("\n%1 Blueprint class path(s) in the game's list of assets%2 (loaded first when placed):\n%3")
                            .arg(total)
                            .arg(total > 300 ? QStringLiteral(", the first 300") : QString())
                            .arg(paths.join('\n'));
            }
        }
        return {text};
    }
    if (n == "check_lua") return checkLua(call.input);
    if (n == "dump_game") return dumpGameTool(call.input);
    if (n == "save_values") return saveValuesTool(call.input);
    if (n == "mods_list" || n == "mods_add") {
        ModLibrary library(call.input.value("game").toString().trimmed());
        QString error;
        if (!library.open(&error)) return {error, true};
        QString recovered = library.recovered().join('\n');
        if (!recovered.isEmpty()) recovered += '\n';
        if (n == "mods_add") {
            QString added;
            if (!library.addMod(call.input.value("source").toString().trimmed(), call.input.value("name").toString(),
                                call.input.value("install_to").toString(), &error, &added)) {
                return {recovered + error, true};
            }
            const auto m = library.mod(added);
            return {recovered + QStringLiteral("Added \"%1\" (%2 file(s), going into %3). It's off: mods_switch puts it in the game.")
                                    .arg(added)
                                    .arg(m ? m->files : 0)
                                    .arg(m && !m->installTo.isEmpty() ? m->installTo : QStringLiteral("the game's top folder"))};
        }
        const QString wanted = call.input.value("mod").toString().trimmed();
        if (!wanted.isEmpty()) {
            const auto m = library.mod(wanted);
            if (!m) return {recovered + "There's no mod called " + wanted + ".", true};
            const QStringList files = library.filesOf(m->name);
            return {recovered + QStringLiteral("%1 (%2, going into %3), %4 file(s):\n%5")
                                    .arg(m->name, m->enabled ? QStringLiteral("on") : QStringLiteral("off"),
                                         m->installTo.isEmpty() ? QStringLiteral("the game's top folder") : m->installTo)
                                    .arg(files.size())
                                    .arg(files.mid(0, 500).join('\n'))};
        }
        QStringList lines;
        for (const ModInfo& m : library.mods()) {
            lines << QStringLiteral("%1: %2, %3 file(s), into %4")
                         .arg(m.name, m.enabled ? QStringLiteral("on") : QStringLiteral("off"))
                         .arg(m.files)
                         .arg(m.installTo.isEmpty() ? QStringLiteral("the game's top folder") : m.installTo);
        }
        if (lines.isEmpty()) return {recovered + "No mods yet for " + library.game() + " (mods_add adds one)."};
        return {recovered + QStringLiteral("Mods for %1 (MMOD keeps them in %2):\n%3")
                                .arg(QDir::toNativeSeparators(library.game()), QDir::toNativeSeparators(library.folder()),
                                     lines.join('\n'))};
    }
    if (isFileTool(n)) {
        if (runsInBackground(n)) scanProgress_.cancel = false;
        return runFileTool(n, call.input, &scanProgress_.cancel);
    }
    if (n == "define_types") return defineTypes(call.input);
    if (n == "list_types") return listTypes();
    if (n == "set_function_signature" && !call.input.value("file").toString().trimmed().isEmpty()) {
        return runFileTool("file_set_signature", call.input, nullptr);
    }
    if (!process_) {
        return {frontend_ == Frontend::Agent ? "Not attached to a game. Use attach with the game's process name or PID."
                                             : "Not attached to a game. Ask the user to pick their game in the Processes tab.",
                true};
    }
    try {
        if (n == "unreal_find_objects") return findObjects(call.input);
        if (n == "unreal_describe") return describe(call.input);
        if (n == "mono_find_classes") return monoFindClasses(call.input);
        if (n == "mono_outline_classes") return monoOutlineClasses(call.input);
        if (n == "mono_describe") return monoDescribe(call.input);
        if (n == "mono_find_objects") return monoFindObjects(call.input);
        if (n == "unity_scene") return unityScene(call.input);
        if (n == "unity_material") return unityMaterial(call.input);
        if (n == "unity_prefabs") {
            const auto client = MonoLink::instance().client(process_->pid());
            if (!client) return {"Not connected to the game's C# code yet: call mono_connect first.", true};
            std::string error;
            const auto found = client->scene_prefabs(call.input.value("filter").toString().trimmed().toStdString(), 500, &error);
            if (!found) return {QString::fromStdString(error), true};
            QStringList lines;
            for (const auto& p : *found) lines << QStringLiteral("  %1  %2").arg(p.id).arg(QString::fromStdString(p.name));
            QString text = found->empty() ? QStringLiteral("Nothing loaded (and not in a scene) has that in its name.")
                                          : QStringLiteral("%1 loaded prefab(s), ID and name (for unity_spawn):\n%2").arg(lines.size()).arg(lines.join('\n'));
            if (call.input.value("all").toBool()) {
                const QString filter = call.input.value("filter").toString().trimmed();
                const auto paths = mmod::unity::resource_prefabs(mmod::unity::data_folder(process_->path()), &error);
                QStringList matching;
                for (const auto& p : paths) {
                    const QString q = QString::fromStdString(p);
                    if (filter.isEmpty() || q.contains(filter, Qt::CaseInsensitive)) matching << q;
                }
                if (paths.empty() && !error.empty()) text += "\nThe Resources folders can't be read: " + QString::fromStdString(error);
                else text += QStringLiteral("\n%1 prefab(s) in the Resources folders, as paths (unity_spawn path=...):\n%2")
                                 .arg(matching.size())
                                 .arg(matching.mid(0, 500).join('\n'));
            }
            return {text};
        }
        if (n == "unreal_functions") return unrealFunctions(call.input);
        if (n == "mono_method") return monoMethod(call.input);
        if (n == "rename_csharp") return renameCSharp(call.input);
        if (n == "godot_tree") return godotTree(call.input);
        if (n == "godot_describe") return godotDescribe(call.input);
        if (n == "suggest_csharp_names") return suggestCSharpNames(call.input);
        if (n == "csharp_source") return csharpSourceTool(call.input);
        if (n == "read_value") return readValue(call.input);
        if (n == "scan_first") return scan(call.input, true);
        if (n == "scan_next") return scan(call.input, false);
        if (n == "scan_results") return scanResults(call.input);
        if (n == "add_to_address_list") return addToAddressList(call.input);
        if (n == "read_memory") return readMemory(call.input);
        if (n == "disassemble") return disassembleAt(call.input);
        if (n == "decompile") return decompileAt(call.input);
        if (n == "find_references") return findReferences(call.input);
        if (n == "find_strings") return findStrings(call.input);
        if (n == "name_function") return nameFunction(call.input);
        if (n == "set_function_signature") return setFunctionSignature(call.input);
        if (n == "watch_access") return watchAccess(call.input);
        if (n == "dissect") return dissect(call.input);
        if (n == "assemble") return assembleCode(call.input);
        if (n == "check_script") return checkScript(call.input);
        if (n == "injection_template") return injectionTemplate(call.input);
        if (n == "watch_changes") return watchChanges(call.input);
        if (n == "pointer_scan") return pointerScan(call.input, false);
        if (n == "pointer_rescan") return pointerScan(call.input, true);
    } catch (const std::exception& e) {
        return {QString::fromUtf8(e.what()), true};
    }
    return {QStringLiteral("Unknown tool %1.").arg(n), true};
}

std::optional<Toolbox::Target> Toolbox::resolveTarget(const QJsonObject& input, QString* error) const {
    const QString text = input.value("target").toString().trimmed();
    if (text.isEmpty()) {
        *error = "Missing target.";
        return std::nullopt;
    }
    Target t;
    if (mmod::godot::is_path(text.toStdString())) {
        const auto* godot = this->godot(error);
        if (!godot) return std::nullopt;
        std::string problem;
        const auto found = mmod::godot::resolve_path(*godot, text.toStdString(), &problem);
        if (!found) {
            *error = QString::fromStdString(problem);
            return std::nullopt;
        }
        if (!found->value_type) {
            *error = found->variable
                         ? QStringLiteral("%1 holds a %2 right now; only bool, int and float variables can be read or "
                                          "changed this way (godot_describe shows the value).")
                               .arg(text, QString::fromStdString(mmod::godot::variant_type_name(found->variable->type)))
                         : text + " is a node, not a value. Name one of its script's variables after a dot (godot_describe lists them).";
            return std::nullopt;
        }
        t.path = found->path;
        t.type = found->value_type->first;
        t.length = found->value_type->second;
        t.label = QString::fromStdString(found->description);
        return t;
    }
    if (mmod::mono::is_path(text.toStdString())) {
        const auto client = mono(error);
        if (!client) return std::nullopt;
        std::string problem;
        const auto found = mmod::mono::resolve_path(*client, *process_, text.toStdString(), &problem);
        if (!found) {
            *error = QString::fromStdString(problem);
            return std::nullopt;
        }
        const auto type = mmod::mono::value_type_of(found->field);
        if (!type) {
            *error = QStringLiteral("%1 is a %2; only numbers and booleans can be read or changed this way "
                                    "(mono_describe shows its fields).")
                         .arg(text, QString::fromStdString(found->field.type_name));
            return std::nullopt;
        }
        t.path = found->path;
        t.type = type->first;
        t.length = type->second;
        t.label = QString::fromStdString(found->description);
        if (!mmod::mono::is_object_path(text.toStdString())) t.source = text;
        return t;
    }
    if (isUnrealPath(text)) {
        if (!reader_) {
            *error = "This isn't an Unreal Engine game (or MMOD hasn't finished recognising it), so Unreal paths "
                     "don't work. Use an address instead.";
            return std::nullopt;
        }
        std::string problem;
        const auto found = mmod::unreal::resolve_path(*reader_, *process_, modules_, text.toStdString(), &problem);
        if (!found) {
            *error = QString::fromStdString(problem);
            return std::nullopt;
        }
        if (found->is_object) {
            *error = text + " is an object, not a value. Pick one of its fields (unreal_describe lists them).";
            return std::nullopt;
        }
        const auto type = mmod::unreal::value_type_of(found->property);
        if (!type) {
            *error = QStringLiteral("%1 is a %2; only numbers and booleans can be read or changed this way.")
                         .arg(text, QString::fromStdString(found->property.type));
            return std::nullopt;
        }
        t.path = mmod::unreal::value_path(*found);
        t.type = type->first;
        t.length = type->second;
        if (found->property.type == "BoolProperty") t.bitMask = found->property.bool_mask;
        t.label = QString::fromStdString(found->description);
        return t;
    }

    AddressEntry e;
    if (!parseAddressText(text, &e.module, &e.offset, &e.offsets)) {
        *error = "'" + text + "' isn't an Unreal path or an address. " + kTargetHelp;
        return std::nullopt;
    }
    const auto type = mmod::value_type_from_string(input.value("type").toString().toStdString());
    if (!type || !mmod::is_numeric(*type)) {
        *error = "Give a type (int8, int16, int32, int64, float, double or bool) for an address.";
        return std::nullopt;
    }
    t.path = e.path();
    t.type = *type;
    t.length = static_cast<int>(mmod::fixed_size(*type));
    t.label = addressText(e);
    return t;
}

QString Toolbox::readText(const Target& target) const {
    const auto at = mmod::resolve(*process_, modules_, target.path);
    if (!at) return QStringLiteral("(can't be followed right now)");
    std::vector<std::byte> bytes(static_cast<std::size_t>(target.length));
    if (process_->read(*at, bytes.data(), bytes.size()) != bytes.size()) return QStringLiteral("(unreadable)");
    if (target.type == mmod::ValueType::Bool) {
        return mmod::bool_in_byte(static_cast<std::uint8_t>(bytes[0]), target.bitMask) ? QStringLiteral("true") : QStringLiteral("false");
    }
    return QString::fromStdString(mmod::format_value(target.type, bytes));
}

ToolResult Toolbox::unrealSaveUsmap(const QJsonObject& input) const {
    if (!process_ || !reader_) return {"This isn't an Unreal Engine game MMOD can read.", true};
    QString path = input.value("path").toString().trimmed();
    if (path.isEmpty()) return {"Give the path to save the .usmap file to.", true};
    if (!path.endsWith(QLatin1String(".usmap"), Qt::CaseInsensitive)) path += QStringLiteral(".usmap");
    QString error;
    mmod::unreal::UsmapSummary summary;
    if (!save_usmap(*reader_, path, &summary, &error)) return {error, true};
    return {usmap_saved_text(path, summary)};
}

ToolResult Toolbox::unrealChanges(const QJsonObject& input) {
    if (!process_ || !reader_) return {"This isn't an Unreal Engine game MMOD can read.", true};
    const mmod::Address pawn = reader_->player_pawn();
    if (!pawn) return {"There's no player right now (is a level loaded?).", true};
    const QString action = input.value("action").toString().trimmed().toLower();
    auto now = mmod::unreal::snapshot_fields(*reader_, *process_, pawn, "player");
    if (action == "snapshot") {
        changesSnapshot_ = std::move(now);
        return {QStringLiteral("Snapshot taken: %1 values of the player and what it holds. Have the user do something in "
                               "the game, then call unreal_changes compare.")
                    .arg(changesSnapshot_.size())};
    }
    if (action != "compare") return {"action must be snapshot or compare.", true};
    if (changesSnapshot_.empty()) return {"Take a snapshot first (action snapshot).", true};
    const QString filter = input.value("filter").toString().trimmed();
    const auto changes = mmod::unreal::compare_fields(changesSnapshot_, now);
    QStringList lines;
    for (const auto& c : changes) {
        const QString path = QString::fromStdString(c.path);
        if (!filter.isEmpty() && !path.contains(filter, Qt::CaseInsensitive)) continue;
        lines << QStringLiteral("%1: %2 -> %3").arg(path, QString::fromStdString(c.before), QString::fromStdString(c.after));
        if (lines.size() >= 200) break;
    }
    if (lines.isEmpty()) return {QStringLiteral("Nothing changed%1 since the snapshot.").arg(filter.isEmpty() ? QString() : " matching " + filter)};
    return {QStringLiteral("%1 changed since the snapshot%2:\n%3")
                .arg(changes.size())
                .arg(lines.size() < static_cast<int>(changes.size()) ? QStringLiteral(" (first %1 shown)").arg(lines.size()) : QString())
                .arg(lines.join('\n'))};
}

// Whether `folder` (a game's .exe folder) or one of the two above it is a Ren'Py game's (renpy/ and
// game/ in it).
static bool renPyIn(QString folder) {
    for (int up = 0; up < 3 && !folder.isEmpty(); ++up) {
        if (QFileInfo(folder + QStringLiteral("/renpy")).isDir() && QFileInfo(folder + QStringLiteral("/game")).isDir()) return true;
        folder = QFileInfo(folder).path();
    }
    return false;
}

// "MV" or "MZ" when `folder` (a game's .exe folder) holds an RPG Maker MV/MZ game, else empty.
static QString rpgMakerIn(const QString& folder) {
    for (const QString& root : {folder, folder + QStringLiteral("/www")}) {
        if (!QFileInfo::exists(root + QStringLiteral("/data/System.json"))) continue;
        if (QFileInfo::exists(root + QStringLiteral("/js/rmmz_core.js"))) return QStringLiteral("MZ");
        if (QFileInfo::exists(root + QStringLiteral("/js/rpg_core.js"))) return QStringLiteral("MV");
    }
    return {};
}

QString Toolbox::diagnose() const {
    if (!process_) return QStringLiteral("Not attached to a game.");
    QStringList works, doesnt, facts;
    auto has = [&](const wchar_t* module) {
        for (const auto& m : process_->modules()) {
            if (_wcsicmp(m.name.c_str(), module) == 0) return true;
        }
        return false;
    };
    const QString game = QString::fromStdWString(process_->name());
    const bool is64 = process_->pointer_size() == 8;
    facts << QStringLiteral("%1 (PID %2), %3-bit.").arg(game).arg(process_->pid()).arg(is64 ? 64 : 32);

    // Anti-cheat: with it running, MMOD keeps its helper (and everything that runs in the game) out.
    const auto antiCheat = mmod::detect_anti_cheat(*process_, modules_);
    const bool blocked = mmod::anti_cheat_running(antiCheat);
    facts << QStringLiteral("Anti-cheat: %1").arg(QString::fromStdString(mmod::describe_anti_cheat(antiCheat)));
    if (blocked) {
        doesnt << QStringLiteral("Anything that runs inside the game (the helper: speedhack, Unity and Unreal calls, the "
                                 "console, teleport, fly, the map's game view): anti-cheat is running, and MMOD is for "
                                 "single-player and offline games.");
    }

    // Graphics.
    QStringList graphics;
    if (has(L"d3d12.dll")) graphics << QStringLiteral("Direct3D 12");
    if (has(L"d3d11.dll")) graphics << QStringLiteral("Direct3D 11");
    if (has(L"vulkan-1.dll")) graphics << QStringLiteral("Vulkan");
    if (has(L"d3d9.dll")) graphics << QStringLiteral("Direct3D 9");
    facts << QStringLiteral("Graphics libraries loaded: %1 (a game may load several; it draws with one).")
                 .arg(graphics.isEmpty() ? QStringLiteral("none found") : graphics.join(QStringLiteral(", ")));

    // The engine.
    if (reader_) {
        facts << QStringLiteral("Engine: %1, %2 objects, world %3.")
                     .arg(QString::fromStdString(reader_->engine_name()))
                     .arg(reader_->object_count())
                     .arg(QString::fromStdString(reader_->object_name(reader_->world())));
        works << QStringLiteral("Unreal paths (player.Health and so on), the Unreal tab, describe and find.");
        const auto pawn = reader_->player_pawn();
        if (!pawn) {
            doesnt << QStringLiteral("Anything about the player: no player was found right now (a menu or loading "
                                     "screen? GWorld -> GameInstance -> LocalPlayers[0] -> PlayerController -> "
                                     "AcknowledgedPawn is empty).");
        } else {
            const auto cls = reader_->class_of(pawn);
            facts << QStringLiteral("Player: %1 (class %2).")
                         .arg(QString::fromStdString(reader_->object_name(pawn)), QString::fromStdString(reader_->object_name(cls)));
            bool movement = false;
            for (const auto& p : reader_->properties(cls)) {
                if (p.type != "ObjectProperty") continue;
                const auto o = process_->read<mmod::Address>(pawn + static_cast<mmod::Address>(p.offset)).value_or(0);
                if (o && reader_->is_object(o) && reader_->is_a(o, "CharacterMovementComponent")) movement = true;
            }
            if (movement) {
                works << QStringLiteral("Fly, Through walls and Space/Ctrl up and down (the player has Unreal's "
                                        "CharacterMovementComponent).");
            } else {
                doesnt << QStringLiteral("Fly and up/down: the player (%1) has no Unreal CharacterMovementComponent; the "
                                         "game moves it its own way.")
                              .arg(QString::fromStdString(reader_->object_name(cls)));
            }
            if (reader_->find_property(cls, "CustomTimeDilation")) {
                works << QStringLiteral("Character speed (the player's CustomTimeDilation; a game that moves the player "
                                        "on its own clock may ignore it).");
            }
        }
        if (mmod::unreal::game_speed(*reader_, *process_, modules_)) works << QStringLiteral("World speed (WorldSettings.TimeDilation).");
        if (!is64) {
            doesnt << QStringLiteral("Calling the engine (console, teleport, fly, functions, the map's ground and game "
                                     "view): MMOD calls Unreal functions in 64-bit games only.");
        } else if (!blocked) {
            std::string why;
            if (const auto pe = mmod::unreal::find_process_event(*reader_, *process_, &why)) {
                works << QStringLiteral("Calling the engine (ProcessEvent found): functions, teleport, the console.");
                const auto state = mmod::unreal::console_state(*reader_, *process_);
                facts << QStringLiteral("Console: %1.")
                             .arg(state.console ? QStringLiteral("there") : QStringLiteral("left out (In-game console… can make it)"));
                if (mmod::unreal::find_ground_trace(*reader_, *process_, *pe, &why)) {
                    works << QStringLiteral("The map's teleport onto the ground (LineTraceSingle).");
                } else {
                    doesnt << QStringLiteral("The map's ground: ") + QString::fromStdString(why) +
                                  QStringLiteral(" (Shift+double-click goes there at your height).");
                }
                if (reader_->find_class("SceneCapture2D") && reader_->find_class("KismetRenderingLibrary")) {
                    if (has(L"d3d11.dll") || has(L"d3d12.dll")) {
                        works << QStringLiteral("The map's Game view, live (Direct3D 11 or 12).");
                    } else {
                        works << QStringLiteral("The map's Game view (saved pictures, a few a second: live pictures need "
                                                "Direct3D 11 or 12).");
                    }
                } else {
                    doesnt << QStringLiteral("The map's Game view: the game has no SceneCapture2D or render targets.");
                }
            } else {
                doesnt << QStringLiteral("Calling the engine (console, teleport, fly, functions, the map's ground and game "
                                         "view): ") + QString::fromStdString(why);
            }
        }
    } else if (mmod::mono::supported(modules_)) {
        const bool il2cpp = !mmod::mono::present(modules_);
        facts << QStringLiteral("Engine: Unity (%1).").arg(il2cpp ? QStringLiteral("IL2CPP") : QStringLiteral("Mono"));
        if (!blocked) {
            works << QStringLiteral("C# classes, objects and fields (Unity tab, mono: paths), the Scene page, calling C# "
                                    "methods, the speedhack.");
            works << QStringLiteral("The map: the scene's objects from above, double-click to teleport (Unity tab > Scene > "
                                    "Open map).");
            if (has(L"d3d11.dll") && !has(L"d3d12.dll")) {
                works << QStringLiteral("The map's Game view: the game's own picture from above (Direct3D 11).");
            } else {
                doesnt << QStringLiteral("The map's Game view: it copies the picture in Direct3D 11 games only.");
            }
        }
        doesnt << QStringLiteral("Unreal features (fly, the console): this is a Unity game.");
    } else if (QString why; godot(&why)) {
        facts << QStringLiteral("Engine: %1.").arg(QString::fromStdString(godot_->engine_name()));
        works << QStringLiteral("The scene tree and GDScript variables (Godot tab, godot: paths).");
    } else if (const QString rm = process_->path().empty()
                                      ? QString()
                                      : rpgMakerIn(QFileInfo(QString::fromStdWString(process_->path())).absolutePath());
               !rm.isEmpty()) {
        facts << QStringLiteral("Engine: RPG Maker %1 (a JavaScript game run by NW.js).").arg(rm);
        works << QStringLiteral("Tools > Dump game files (its data, scripts, images and sounds, decrypted) and Put edited "
                                "files back into a game; Tools > Edit a save file opens its saves (save/*.rpgsave, "
                                "*.rmmzsave) as named values, often the easiest way to change gold or items.");
        doesnt << QStringLiteral("Finding values by name: MMOD has no RPG Maker tab (its game runs as JavaScript).");
    } else if (!process_->path().empty() &&
               QFileInfo::exists(QFileInfo(QString::fromStdWString(process_->path())).absolutePath() + QStringLiteral("/data.win"))) {
        facts << QStringLiteral("Engine: GameMaker.");
        works << QStringLiteral("Tools > Dump game files (data.win's strings, names, textures and sounds, and the game's loose files, "
                                "which can go back in). GameMaker keeps numbers as 8-byte doubles: scan with Value type Double.");
        doesnt << QStringLiteral("Finding values by name: MMOD has no GameMaker tab.");
    } else if (!process_->path().empty() && renPyIn(QFileInfo(QString::fromStdWString(process_->path())).absolutePath())) {
        facts << QStringLiteral("Engine: Ren'Py (a Python game).");
        works << QStringLiteral("Tools > Dump game files (its scripts, images and sounds, from its .rpa archives too) and Put "
                                "edited files back into a game (as loose files, which Ren'Py reads first).");
        doesnt << QStringLiteral("Finding values by name: MMOD has no Ren'Py tab (its game runs as Python), and Python "
                                 "numbers move in memory each time they change, so scanning for them rarely works.");
    } else {
        facts << QStringLiteral("Engine: not one MMOD reads (Unreal 4.25+, Unity or Godot).");
        if (mmod::unreal::named_like_unreal(*process_)) {
            facts << QStringLiteral("It looks like an Unreal game, but MMOD can't read it (a custom engine build, or a "
                                    "version it doesn't know).");
        }
    }
    works << QStringLiteral("The memory scanner, pointer scans, the address list, the Memory tab, Auto Assembler and Lua.");
    if (!blocked) works << QStringLiteral("The speedhack (the helper slows or speeds up the game's clocks).");

    QString out = QStringLiteral("Diagnosis of %1\n\n").arg(game);
    for (const QString& f : facts) out += QStringLiteral("  %1\n").arg(f);
    out += QStringLiteral("\nWorks here:\n");
    for (const QString& w : works) out += QStringLiteral("  + %1\n").arg(w);
    if (!doesnt.isEmpty()) {
        out += QStringLiteral("\nDoesn't work here, and why:\n");
        for (const QString& d : doesnt) out += QStringLiteral("  - %1\n").arg(d);
    }
    return out;
}

ToolResult Toolbox::getContext() const {
    QStringList out;
    if (!process_) {
        out << (frontend_ == Frontend::Agent ? "Not attached to any game. Use attach with the game's process name or PID."
                                             : "Not attached to any game. The user picks their game in MMOD's Processes tab.");
    } else {
        out << QStringLiteral("Attached to %1 (PID %2).").arg(QString::fromStdWString(process_->name())).arg(process_->pid());
        if (reader_) {
            QString player = "no player right now";
            if (const auto pawn = reader_->player_pawn()) {
                player = QStringLiteral("player %1 (class %2)")
                             .arg(QString::fromStdString(reader_->object_name(pawn)),
                                  QString::fromStdString(reader_->class_name(pawn)));
            }
            out << QStringLiteral("%4 game: %1 objects, world %2, %3. Unreal paths work.")
                       .arg(reader_->object_count())
                       .arg(QString::fromStdString(reader_->object_name(reader_->world())), player,
                            QString::fromStdString(reader_->engine_name()));
            if (const auto speed = mmod::unreal::game_speed(*reader_, *process_, modules_)) {
                out << QStringLiteral("Game speed: %1x (set_game_speed changes it).").arg(*speed);
            }
            if (const auto speed = mmod::unreal::character_speed(*reader_, *process_, modules_)) {
                out << QStringLiteral("Character speed: %1x (set_game_speed method=character changes it).").arg(*speed);
            }
        }
        if (mmod::mono::supported(modules_)) {
            const bool il2cpp = !mmod::mono::present(modules_);
            const QString kind = il2cpp ? "IL2CPP" : "Mono";
            const QString prefix = il2cpp ? "il2cpp:" : "mono:";
            out << (MonoLink::instance().client(process_->pid())
                        ? QStringLiteral("Unity game (%1): connected to its C# code. mono_find_classes, mono_describe, "
                                         "mono_find_objects and %2 paths work.")
                              .arg(kind, prefix)
                        : QStringLiteral("Unity game (%1): call mono_connect (the user approves it) to read its C# "
                                         "classes; then mono_find_classes, mono_describe and %2 paths work.")
                              .arg(kind, prefix));
        } else if (QString why; !reader_ && godot(&why)) {
            out << QStringLiteral("%1 game: %2 objects; the scene tree and GDScript variables can be read "
                                  "(godot_tree, godot_describe, godot: paths such as godot:main/Player.health).")
                       .arg(QString::fromStdString(godot_->engine_name()))
                       .arg(godot_->object_count());
        } else if (!reader_ && godotChecked_ == 1) {
            out << "A Godot game, but MMOD can't read its scene tree yet: " + why;
        } else if (!reader_ && mmod::unreal::named_like_unreal(*process_)) {
            out << "It looks like an Unreal Engine game MMOD can't read (a custom engine build, or a version it doesn't know); MMOD's Unreal features don't work here: use the memory scanner.";
        } else if (!reader_) {
            out << "Not recognised as an Unreal Engine (4.25 or newer), Unity or Godot game (or still being checked): use the memory scanner.";
        }
        if (clock_) {
            out << (clock_->active()
                        ? QStringLiteral("Game clock (speedhack): %1x (MMOD's helper is in the game; set_game_speed method=clock changes it).")
                              .arg(clock_->speed())
                        : QStringLiteral("Game clock (speedhack): normal (set_game_speed method=clock speeds it up)."));
        }
        out << QStringLiteral("Anti-cheat: %1")
                   .arg(QString::fromStdString(mmod::describe_anti_cheat(mmod::detect_anti_cheat(*process_, modules_))));
    }
    if (lua_) {
        if (const QStringList active = lua_->activeScripts(); !active.isEmpty()) {
            out << QStringLiteral("Lua scripts with timers or hotkeys running: %1 (%2).")
                       .arg(active.join(", "), luaInWindow_ ? "undo or the Scripts tab stops them" : "undo stops them");
        }
    }
    if (addressList_) {
        const auto* model = addressList_;
        out << QStringLiteral("Address list (%1 entries):").arg(model->rowCount());
        for (int r = 0; r < model->rowCount() && r < 50; ++r) {
            const auto& e = model->entry(r);
            const QString value = model->index(r, AddressListModel::ValueColumn).data().toString();
            out << QStringLiteral("  %1. %2 | %3 | %4 | %5%6")
                       .arg(r + 1)
                       .arg(e.description.isEmpty() ? QStringLiteral("(no description)") : e.description,
                            addressText(e) + (e.backups.isEmpty() ? QString()
                                                                  : QStringLiteral(" (+%1 backups)").arg(e.backups.size())),
                            typeLabel(e.type, e.length), value, e.frozen ? QStringLiteral(" | frozen") : QString());
        }
    }
    if (scanner_ && scanner_->has_results()) {
        out << QStringLiteral("Your scan: %1 results (%2).")
                   .arg(scanner_->count())
                   .arg(QString::fromUtf8(mmod::to_string(scanner_->value_type()).data()));
    } else {
        out << "Your scan: none yet.";
    }
    if (frontend_ == Frontend::Agent) {
        out << (writesAllowed_ ? "Changes to the game: allowed (write_value and freeze_value apply directly; undo reverts)."
                               : "Changes to the game: switched off for this session (allow_writes true turns them on).");
    } else {
        out << (writesAllowed_ ? "Changes to the game: allowed, each one approved by the user."
                               : "Changes to the game: switched OFF by the user. You can read and scan, but write_value "
                                 "and freeze_value will be refused.");
    }
    return {out.join('\n')};
}

ToolResult Toolbox::findObjects(const QJsonObject& input) const {
    if (!reader_) return {"Not an Unreal Engine game (or not recognised yet).", true};
    const QString query = input.value("query").toString().trimmed();
    const int max = std::clamp(input.value("max_results").toInt(50), 1, kMaxObjects);
    const auto found = reader_->find_objects(query.toStdString(), static_cast<std::size_t>(max));
    QStringList out{QStringLiteral("%1 objects matching '%2'%3:")
                        .arg(found.size())
                        .arg(query, found.size() >= static_cast<std::size_t>(max) ? " (limit reached)" : "")};
    for (const auto& o : found) {
        out << QStringLiteral("  object:%1  %2  (class %3)")
                   .arg(o.index)
                   .arg(QString::fromStdString(reader_->path_name(o.address)), QString::fromStdString(o.class_name));
    }
    return {out.join('\n')};
}

ToolResult Toolbox::describe(const QJsonObject& input) const {
    if (!reader_) return {"Not an Unreal Engine game (or not recognised yet).", true};
    const QString pathText = input.value("path").toString().trimmed();
    std::string problem;
    const auto target = mmod::unreal::resolve_path(*reader_, *process_, modules_, pathText.toStdString(), &problem);
    if (!target) return {QString::fromStdString(problem), true};

    // What to list: an object's class, an object field's target, or a struct's members.
    mmod::Address container = 0;
    mmod::Address type = 0;
    QString header;
    if (target->is_object) {
        container = target->object;
        type = reader_->class_of(container);
    } else if (target->property.type == "ObjectProperty") {
        const auto field = mmod::resolve(*process_, modules_, target->path);
        container = field ? process_->read<mmod::Address>(*field).value_or(0) : 0;
        if (!container) return {QString::fromStdString(target->description) + " is null right now."};
        type = reader_->class_of(container);
    } else if (target->property.is_struct()) {
        container = mmod::resolve(*process_, modules_, target->path).value_or(0);
        type = target->property.struct_type;
        header = QStringLiteral("%1 is a struct %2:").arg(QString::fromStdString(target->description),
                                                          QString::fromStdString(reader_->object_name(type)));
    } else {
        const auto at = mmod::resolve(*process_, modules_, target->path);
        const QString value = at ? QString::fromStdString(reader_->format_value(*at - target->property.offset, target->property))
                                 : QStringLiteral("(can't be followed)");
        const bool addable = mmod::unreal::value_type_of(target->property).has_value();
        return {QStringLiteral("%1: %2 = %3%4")
                    .arg(QString::fromStdString(target->description), shortType(target->property, *reader_), clip(value),
                         addable ? "  (readable/writable number)" : "")};
    }
    if (header.isEmpty()) {
        QStringList chain;
        for (mmod::Address c = type; c; c = reader_->super_of(c)) chain << QString::fromStdString(reader_->object_name(c));
        header = QStringLiteral("%1 -> %2 (class %3)")
                     .arg(QString::fromStdString(target->description), QString::fromStdString(reader_->object_name(container)),
                          chain.join(" : "));
    }

    const QString filter = input.value("filter").toString().trimmed();
    const int max = std::clamp(input.value("max_fields").toInt(kDefaultFields), 1, 400);
    const auto props = reader_->properties(type);
    QStringList lines;
    int matched = 0;
    for (const auto& p : props) {
        const QString name = QString::fromStdString(p.name);
        const QString t = shortType(p, *reader_);
        if (!filter.isEmpty() && !name.contains(filter, Qt::CaseInsensitive) && !t.contains(filter, Qt::CaseInsensitive)) continue;
        if (++matched > max) continue;
        const QString value = clip(QString::fromStdString(reader_->format_value(container, p)));
        QString note;
        if (mmod::unreal::value_type_of(p)) note = "  [number]";
        else if (p.type == "ObjectProperty" || p.is_struct() || p.is_array()) note = "  [has fields]";
        lines << QStringLiteral("  0x%1 %2: %3 = %4%5").arg(p.offset, 0, 16).arg(name, t, value, note);
        if (p.is_map() || p.is_set()) {
            // Show the entries, so they can be used as Field[key] in paths.
            const auto entries = reader_->map_entries(container + static_cast<mmod::Address>(p.offset), p, 12);
            if (!entries.empty() && p.is_map()) {
                auto valueProp = reader_->read_property(p.map_value);
                valueProp.offset = 0;
                QStringList shown;
                for (const auto& e : entries) {
                    shown << QStringLiteral("[%1] = %2").arg(QString::fromStdString(e.key),
                                                             clip(QString::fromStdString(reader_->format_value(e.value, valueProp))));
                }
                lines << QStringLiteral("      %1%2  (path: %3[key])")
                             .arg(shown.join(", "))
                             .arg(reader_->container_count(container + static_cast<mmod::Address>(p.offset)) > 12 ? QStringLiteral(", ...") : QString())
                             .arg(name);
            }
        }
    }
    QString summary = QStringLiteral("%1 fields").arg(props.size());
    if (!filter.isEmpty()) summary += QStringLiteral(", %1 matching '%2'").arg(matched).arg(filter);
    if (matched > max) summary += QStringLiteral(", showing the first %1").arg(max);
    return {header + "\n" + summary + ":\n" + lines.join('\n')};
}

ToolResult Toolbox::readValue(const QJsonObject& input) const {
    QString error;
    const auto target = resolveTarget(input, &error);
    if (!target) return {error, true};
    return {QStringLiteral("%1 = %2 (%3)").arg(target->label, readText(*target),
                                                QString::fromUtf8(mmod::to_string(target->type).data()))};
}

QString Toolbox::formatHits(std::size_t max) const {
    QStringList out;
    const auto type = scanner_->value_type();
    const auto size = scanner_->value_size();
    std::vector<std::byte> bytes(size);
    for (const auto& hit : scanner_->results(max)) {
        QString value = QStringLiteral("??");
        if (process_->read(hit.address, bytes.data(), size) == size) value = QString::fromStdString(mmod::format_value(type, bytes));
        QString where = formatAddress(hit.address);
        if (const auto* module = modules_.find(hit.address)) {
            where += QStringLiteral(" (%1)").arg(formatModuleOffset(QString::fromStdWString(module->name), hit.address - module->base));
        }
        out << QStringLiteral("  %1 = %2").arg(where, clip(value));
    }
    return out.join('\n');
}

ToolResult Toolbox::scan(const QJsonObject& input, bool first) {
    const bool group = first && input.value("scan_type").toString() == QLatin1String("group");
    const auto scanType = group ? std::optional(mmod::ScanType::Exact) : scanTypeFrom(input.value("scan_type").toString());
    if (!scanType) return {"Unknown scan_type.", true};
    if (scanBusy_) {
        if (const QString why = scanBusy_(); !why.isEmpty()) return {why, true};
    }
    mmod::ScanRequest request{*scanType, input.value("value").toVariant().toString().toStdString(),
                              input.value("value2").toString().toStdString()};
    scanProgress_.cancel = false;
    mmod::ScanStats stats;
    if (group) {
        stats = scanner_->group_scan(input.value("value").toString().toStdString(),
                                     static_cast<std::size_t>(input.value("within").toInt(64)), {}, &scanProgress_);
    } else if (first) {
        const auto type = mmod::value_type_from_string(input.value("value_type").toString().toStdString());
        if (!type) return {"Unknown value_type.", true};
        stats = scanner_->first_scan(*type, request, {}, &scanProgress_);
    } else {
        if (!scanner_->has_results()) return {"There's no scan to narrow yet; use scan_first.", true};
        stats = scanner_->next_scan(request, &scanProgress_);
    }
    if (stats.cancelled) return {"The scan was cancelled.", true};
    QString text = QStringLiteral("%1 matches.").arg(stats.matches);
    if (stats.matches > 0) {
        text += QStringLiteral(" First %1:\n").arg(std::min<std::uint64_t>(stats.matches, kHitsInline)) + formatHits(kHitsInline);
    }
    if (stats.matches > 1000) text += "\nToo many to check one by one: ask the user to change the value in the game, then scan_next.";
    return {text};
}

ToolResult Toolbox::pointerScan(const QJsonObject& input, bool rescan) {
    QString error;
    QJsonObject withType = input;  // only the address matters; the type goes into the file's header
    if (!withType.contains("type")) withType["type"] = "int32";
    const auto target = resolveTarget(withType, &error);
    if (!target) return {error, true};
    const auto at = mmod::resolve(*process_, modules_, target->path);
    if (!at) return {input.value("target").toString() + " can't be followed right now.", true};
    const QString file = input.value("file").toString().trimmed();

    mmod::PointerScanner scanner(*process_);
    mmod::PointerScanStats stats;
    std::size_t before = 0;
    if (rescan) {
        std::vector<mmod::PointerPath> chains = pointerResults_;
        if (!file.isEmpty()) {
            std::string problem;
            const auto loaded = mmod::load_pointer_file(file.toStdWString(), &problem);
            if (!loaded) return {QString::fromStdString(problem), true};
            chains = loaded->paths;
        }
        if (chains.empty()) return {"There are no chains to rescan: run pointer_scan first (or give a .mmodptr file).", true};
        before = chains.size();
        scanner.set_results(std::move(chains));
        stats = scanner.rescan(*at);
    } else {
        mmod::PointerScanOptions options;
        options.max_depth = std::clamp(input.value("max_depth").toInt(5), 1, 7);
        options.max_offset = static_cast<std::uint32_t>(std::clamp(input.value("max_offset").toInt(0x1000), 8, 0x10000));
        stats = scanner.scan(*at, options);
    }
    pointerResults_ = scanner.results();

    QStringList lines;
    if (rescan) {
        lines << QStringLiteral("%L1 of %L2 chains still lead to %3 (%4 s).")
                     .arg(pointerResults_.size()).arg(before).arg(formatAddress(*at)).arg(stats.seconds, 0, 'f', 1);
    } else {
        lines << QStringLiteral("Found %L1 chains to %2 in %3 s (%L4 pointers in the game's memory)%5.")
                     .arg(pointerResults_.size()).arg(formatAddress(*at)).arg(stats.seconds, 0, 'f', 1)
                     .arg(stats.pointers_indexed)
                     .arg(stats.truncated ? QStringLiteral("; a limit was reached, so there may be more") : QString());
    }
    if (!file.isEmpty()) {
        std::string problem;
        mmod::PointerFile out{pointerResults_, *at, std::string(mmod::to_string(target->type))};
        if (!mmod::save_pointer_file(file.toStdWString(), out, &problem)) {
            lines << "Couldn't save them: " + QString::fromStdString(problem);
        } else {
            lines << "Saved to " + QDir::toNativeSeparators(file) + ".";
        }
    }
    // Which module the chains start in (chains from the game's own files are the likeliest to last).
    std::map<std::wstring, int> byModule;
    for (const auto& p : pointerResults_) ++byModule[p.module];
    QStringList modules;
    for (const auto& [m, count] : byModule) modules << QStringLiteral("%1 %L2").arg(QString::fromStdWString(m)).arg(count);
    if (!modules.isEmpty()) lines << "By the file they start in: " + modules.join(", ") + ".";
    const int shown = std::min<int>(20, static_cast<int>(pointerResults_.size()));
    if (shown > 0) lines << QStringLiteral("The shortest %1:").arg(shown);
    for (int i = 0; i < shown; ++i) {
        AddressEntry e;
        e.setPath(pointerResults_[static_cast<std::size_t>(i)]);
        lines << "  " + addressText(e);
    }
    if (!pointerResults_.empty()) {
        lines << (rescan ? "Keep rescanning after restarts until a few remain, then add one with add_to_address_list "
                           "(target: the chain as written above)."
                         : "Restart the game, find the value again, then pointer_rescan with its new address.");
    }
    return {lines.join('\n')};
}

ToolResult Toolbox::scanResults(const QJsonObject& input) const {
    if (!scanner_ || !scanner_->has_results()) return {"No scan results.", true};
    const auto max = static_cast<std::size_t>(std::clamp(input.value("max_results").toInt(50), 1, static_cast<int>(kMaxHits)));
    return {QStringLiteral("%1 results, showing up to %2:\n").arg(scanner_->count()).arg(max) + formatHits(max)};
}

ToolResult Toolbox::addToAddressList(const QJsonObject& input) {
    if (!addressList_) return {"The address list isn't available.", true};
    QString error;
    const auto target = resolveTarget(input, &error);
    if (!target) return {error, true};
    const QString description = input.value("description").toString().trimmed();
    QList<mmod::PointerPath> backups;
    QJsonArray backupTexts = input.value("backups").toArray();
    if (input.value("backups").isString()) backupTexts.append(input.value("backups"));  // one backup
    for (const auto& b : backupTexts) {
        AddressEntry e;
        if (!parseAddressText(b.toString(), &e.module, &e.offset, &e.offsets)) {
            return {QStringLiteral("Backup %1 isn't a pointer chain or address.").arg(b.toString()), true};
        }
        backups.append(e.path());
    }
    const int row = addressList_->addPath(target->path, target->type, target->length,
                                          description.isEmpty() ? target->label : description, target->source);
    if (target->bitMask) addressList_->setBitMask(row, target->bitMask);
    if (!backups.isEmpty()) addressList_->setBackups(row, backups);
    QString survive;
    if (input.value("survive_updates").toBool()) {
        QString why;
        const int made = addressList_->addSignatures(row, &why);
        survive = made ? QStringLiteral(" It's also found by the game's code (%1 chain(s)), so it survives updates.").arg(made)
                       : QStringLiteral(" It couldn't be made to survive updates: %1").arg(why);
    }
    return {QStringLiteral("Added '%1' (%2, now %3) to the address list%4.%5")
                .arg(description, pathText(target->path), readText(*target),
                     backups.isEmpty() ? QString() : QStringLiteral(" with %1 backup chain(s)").arg(backups.size()), survive)};
}

// ---- Memory, code and watching ----------------------------------------------------------------

QString Toolbox::where(mmod::Address address) const {
    QString text = formatAddress(address);
    // Compiled C# code in a Unity game: name the method. (Not from tools running in the background:
    // the connection to the game's C# runtime belongs to the GUI thread.)
    if (process_ && QThread::currentThread() == QCoreApplication::instance()->thread()) {
        if (auto client = MonoLink::instance().client(process_->pid())) {
            if (const auto m = client->method_at(address)) {
                return text + QStringLiteral(" (C# %1+0x%2)").arg(QString::fromStdString(m->label())).arg(address - m->code, 0, 16);
            }
        }
    }
    if (const auto* module = modules_.find(address)) {
        text += QStringLiteral(" (%1)").arg(formatModuleOffset(QString::fromStdWString(module->name), address - module->base));
        // A name you (or an agent) gave the function starting here.
        const auto note = FunctionNotes::instance().find(
            FunctionNotes::keyForFile(QString::fromStdWString(module->name), static_cast<std::uint32_t>(address - module->base)));
        if (note && !note->name.isEmpty()) text += QStringLiteral(" [%1]").arg(note->name);
    }
    return text;
}

std::optional<mmod::Address> Toolbox::resolveAddress(const QString& raw, QString* error) const {
    const QString text = raw.trimmed();
    if (text.isEmpty()) {
        *error = "Missing address.";
        return std::nullopt;
    }
    if (mmod::mono::is_path(text.toStdString())) {
        if (!mono(error)) return std::nullopt;
        return resolveTargetText(text, process_, modules_, nullptr, error);
    }
    if (mmod::godot::is_path(text.toStdString())) {  // a Godot script variable (watch it, browse it, ...)
        const auto target = resolveTarget(QJsonObject{{"target", text}}, error);
        if (!target) return std::nullopt;
        const auto at = mmod::resolve(*process_, modules_, target->path);
        if (!at) *error = text + " can't be followed right now.";
        return at;
    }
    if (isUnrealPath(text)) {
        if (!reader_) {
            *error = "This isn't an Unreal Engine game (or it hasn't been recognised yet).";
            return std::nullopt;
        }
        std::string problem;
        const auto found = mmod::unreal::resolve_path(*reader_, *process_, modules_, text.toStdString(), &problem);
        if (!found) {
            *error = QString::fromStdString(problem);
            return std::nullopt;
        }
        if (found->is_object) return found->object;
        const auto at = mmod::resolve(*process_, modules_, found->path);
        if (!at) *error = text + " can't be followed right now.";
        return at;
    }
    AddressEntry e;
    if (!parseAddressText(text, &e.module, &e.offset, &e.offsets)) {
        *error = "'" + text + "' isn't an address or Unreal path. " + kTargetHelp;
        return std::nullopt;
    }
    const auto at = mmod::resolve(*process_, modules_, e.path());
    if (!at) *error = addressText(e) + " can't be followed right now (module not loaded, or a null pointer).";
    return at;
}

ToolResult Toolbox::readMemory(const QJsonObject& input) const {
    QString error;
    const auto at = resolveAddress(input.value("target").toString(), &error);
    if (!at) return {error, true};
    const int length = std::clamp(input.value("length").toInt(64), 1, 512);
    QStringList lines{QStringLiteral("%1 bytes at %2:").arg(length).arg(where(*at))};
    for (int row = 0; row < length; row += 16) {
        const int n = std::min(16, length - row);
        std::uint8_t bytes[16];
        const bool ok = process_->read(*at + row, bytes, static_cast<std::size_t>(n)) == static_cast<std::size_t>(n);
        QString hexText;
        QString ascii;
        for (int i = 0; i < n; ++i) {
            hexText += ok ? QStringLiteral("%1 ").arg(bytes[i], 2, 16, QLatin1Char('0')).toUpper() : QStringLiteral("?? ");
            ascii += ok && bytes[i] >= 32 && bytes[i] < 127 ? QChar(bytes[i]) : QChar('.');
        }
        lines << QStringLiteral("  %1  %2 %3").arg(formatAddress(*at + row)).arg(hexText, -48).arg(ascii);
    }
    return {lines.join('\n')};
}

ToolResult Toolbox::disassembleAt(const QJsonObject& input) const {
    QString error;
    const auto at = resolveAddress(input.value("target").toString(), &error);
    if (!at) return {error, true};
    const int count = std::clamp(input.value("count").toInt(20), 1, 80);
    const auto code = mmod::disassemble(*process_, *at, static_cast<std::size_t>(count));
    if (code.empty()) return {"There's no readable code at " + where(*at) + ".", true};
    QStringList lines{QStringLiteral("Code at %1:").arg(where(*at))};
    for (const auto& i : code) {
        QString bytes;
        for (int b = 0; b < i.length; ++b) bytes += QStringLiteral("%1 ").arg(i.bytes[b], 2, 16, QLatin1Char('0')).toUpper();
        QString line = QStringLiteral("  %1  %2 %3").arg(where(i.address)).arg(bytes, -24).arg(QString::fromStdString(i.text));
        if (i.target) line += QStringLiteral("    ; -> %1").arg(where(*i.target));
        lines << line;
    }
    return {lines.join('\n')};
}

ToolResult Toolbox::decompileAt(const QJsonObject& input) const {
    QString error;
    const auto at = resolveAddress(input.value("target").toString(), &error);
    if (!at) return {error, true};
    const QString target = input.value("target").toString().trimmed();
    const auto d = decompileInGame(*process_, modules_, *at,
                                   mmod::mono::is_method_path(target.toStdString()) ? target.toStdString() : std::string());
    if (!d.ok) return {QStringLiteral("Couldn't decompile the code at %1: %2").arg(where(*at), d.error), true};
    QStringList lines = d.code.split('\n');
    const int max = std::clamp(input.value("max_lines").toInt(300), 10, 2000);
    const int total = static_cast<int>(lines.size());
    if (total > max) {
        lines = lines.mid(0, max);
        lines << QStringLiteral("// ... %1 more lines (raise max_lines)").arg(total - max);
    }
    QString head = QStringLiteral("%1, starting at %2").arg(d.name.isEmpty() ? QStringLiteral("The function") : d.name, where(d.start));
    if (d.start != *at) head += QStringLiteral(" (it contains %1)").arg(where(*at));
    return {head + ":\n" + lines.join('\n')};
}

ToolResult Toolbox::findReferences(const QJsonObject& input) const {
    QString error;
    const auto at = resolveAddress(input.value("target").toString(), &error);
    if (!at) return {error, true};
    const auto max = static_cast<std::size_t>(std::clamp(input.value("max_results").toInt(100), 1, 1000));
    QString searched;
    const auto refs = findReferencesInGame(*process_, modules_, *at, input.value("module").toString(), max + 1, &searched, &error);
    if (!error.isEmpty()) return {error, true};
    if (refs.empty()) {
        return {QStringLiteral("No code in %1 refers to %2 (direct calls, jumps and RIP-relative operands were searched; "
                               "code that reaches it through a computed pointer isn't found this way).")
                    .arg(searched, where(*at))};
    }
    QStringList lines{QStringLiteral("%1 place(s) in %2 refer to %3:")
                          .arg(refs.size() > max ? QStringLiteral("%1+").arg(max) : QString::number(refs.size()), searched, where(*at))};
    for (std::size_t i = 0; i < refs.size() && i < max; ++i) {
        lines << QStringLiteral("  %1  %2  %3").arg(where(refs[i].from), QString::fromUtf8(mmod::to_string(refs[i].kind).data()).leftJustified(7),
                                                    QString::fromStdString(refs[i].text));
    }
    lines << "decompile one to see the function it's in.";
    return {lines.join('\n')};
}

ToolResult Toolbox::nameFunction(const QJsonObject& input) const {
    QString error;
    const auto at = resolveAddress(input.value("target").toString(), &error);
    if (!at) return {error, true};
    // The function's start: the C# method, the function table, or the padding before it.
    mmod::Address start = *at;
    bool found = false;
    if (auto client = MonoLink::instance().client(process_->pid())) {
        if (const auto m = client->method_at(*at)) {
            start = m->code;
            found = true;
        }
    }
    if (!found) {
        if (const auto s = mmod::function_start(*process_, modules_, *at)) start = *s;
    }
    const QString key = FunctionNotes::keyFor(*process_, modules_, start);
    const QString name = input.value("name").toString().trimmed();
    const QString note = input.value("note").toString().trimmed();
    FunctionNotes::instance().set(key, {name, note});
    if (name.isEmpty() && note.isEmpty()) return {QStringLiteral("Removed the name of the function at %1.").arg(key)};
    return {QStringLiteral("Named the function at %1 (it starts at %2) \"%3\"%4. It's saved with the project.")
                .arg(where(*at), key, name, note.isEmpty() ? QString() : QStringLiteral(" with a note"))};
}

ToolResult Toolbox::setFunctionSignature(const QJsonObject& input) const {
    QString error;
    const auto at = resolveAddress(input.value("target").toString(), &error);
    if (!at) return {error, true};
    mmod::Address start = *at;
    if (const auto s = mmod::function_start(*process_, modules_, *at)) start = *s;
    const QString key = FunctionNotes::keyFor(*process_, modules_, start);
    if (!key.contains('+')) {
        return {QStringLiteral("The code at %1 isn't in one of the game's modules (it's %2), so a signature for it wouldn't "
                               "last; C# methods of Unity games get theirs from the game already.")
                    .arg(where(*at), key),
                true};
    }
    return setSignature(key, input.value("signature").toString(), process_->pointer_size() == 4);
}

ToolResult Toolbox::findStrings(const QJsonObject& input) const {
    QString error;
    QString searched;
    const auto max = static_cast<std::size_t>(std::clamp(input.value("max_results").toInt(100), 1, 2000));
    const auto found = findStringsInGame(*process_, modules_, input.value("module").toString(), input.value("text").toString(),
                                         max + 1, &searched, &error);
    if (!error.isEmpty()) return {error, true};
    if (found.empty()) return {QStringLiteral("No strings in %1 contain '%2'.").arg(searched, input.value("text").toString())};
    QStringList lines{QStringLiteral("Strings in %1%2:").arg(searched, input.value("text").toString().isEmpty() ? QString()
                                                                         : QStringLiteral(" containing '%1'").arg(input.value("text").toString()))};
    for (std::size_t i = 0; i < found.size() && i < max; ++i) {
        QString text = QString::fromStdString(found[i].text);
        if (text.size() > 200) text = text.left(200) + "...";
        lines << QStringLiteral("  %1  %2\"%3\"").arg(where(found[i].address), found[i].wide ? "L" : "", text);
    }
    if (found.size() > max) lines << "  ... more; narrow the text.";
    lines << "find_references on an address shows the code that uses it.";
    return {lines.join('\n')};
}

ToolResult Toolbox::watchAccess(const QJsonObject& input) {
    QString error;
    const auto at = resolveAddress(input.value("target").toString(), &error);
    if (!at) return {error, true};
    // The value's size (Unreal paths know it; addresses use `type`, default 4 bytes).
    std::size_t size = 4;
    {
        QJsonObject withType = input;
        if (!withType.contains("type")) withType["type"] = "int32";
        QString ignored;
        if (const auto target = resolveTarget(withType, &ignored)) size = static_cast<std::size_t>(target->length);
    }
    const QString kindText = input.value("kind").toString("writes");
    const mmod::WatchKind kind = kindText == "accesses"   ? mmod::WatchKind::Accesses
                                 : kindText == "executes" ? mmod::WatchKind::Executes
                                                          : mmod::WatchKind::Writes;
    const int seconds = std::clamp(input.value("seconds").toInt(5), 1, 30);

    std::string problem;
    mmod::HitAnnotator blueprint;
    if (reader_) {
        blueprint = [reader = reader_](const mmod::Process&, mmod::Address sp) { return reader->script_frames_text(sp); };
    }
    auto watcher = mmod::AccessWatcher::start(process_->pid(), *at, size, kind, &problem, blueprint);
    if (!watcher) return {QString::fromStdString(problem), true};
    scanProgress_.cancel = false;
    const auto started = std::chrono::steady_clock::now();
    for (int waited = 0; waited < seconds * 10 && watcher->running() && !scanProgress_.cancel; ++waited) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    watcher->stop();
    const double watched = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();

    const auto hits = watcher->hits();
    QString text = QStringLiteral("Watched %1 for %2 s (%3): %4 hits")
                       .arg(where(*at))
                       .arg(watched < seconds - 0.5 ? QString::number(watched, 'f', 1) : QString::number(seconds))
                       .arg(QString::fromUtf8(mmod::to_string(kind).data()))
                       .arg(watcher->total());
    if (const QString p = QString::fromStdString(watcher->problem()); !p.isEmpty()) text += " (" + p + ")";
    if (hits.empty()) {
        text += kind == mmod::WatchKind::Executes ? ". That code didn't run." : ". Nothing touched it; make it change in the game while watching.";
        return {text};
    }
    text += QStringLiteral(" from %1 instruction(s):").arg(hits.size());
    for (const auto& h : hits) {
        text += QStringLiteral("\n  %1  %2x  %3").arg(where(h.instruction)).arg(h.count).arg(QString::fromStdString(h.text));
        // Blueprint (script) functions that were running: the useful answer in Unreal games.
        for (std::size_t n = 0; n < h.notes.size() && n < 4; ++n) {
            text += QStringLiteral("\n    Blueprint: %1  %2x").arg(QString::fromStdString(h.notes[n].first)).arg(h.notes[n].second);
        }
        const auto* module = modules_.find(h.instruction);
        if (module && mmod::is_shared_system_module(*module)) {
            text += QStringLiteral("\n    shared code in %1 used by the whole game: don't disable it. Called from:")
                        .arg(QString::fromStdWString(module->name));
        } else if (!h.callers.empty()) {
            text += QStringLiteral("\n    called from:");
        }
        const std::size_t shown = std::min<std::size_t>(h.callers.size(), 6);
        for (std::size_t c = 0; c < shown; ++c) {
            text += QStringLiteral("\n      %1  %2x").arg(where(h.callers[c].first)).arg(h.callers[c].second);
        }
        if (h.callers.size() > shown) text += QStringLiteral("\n      … %1 more").arg(h.callers.size() - shown);
    }
    return {text};
}

// ---- Data dissector -------------------------------------------------------------------------

std::optional<std::pair<mmod::Address, mmod::StructDef>> Toolbox::dissectTarget(const QJsonObject& input, QString* error) const {
    const QString text = input.value("target").toString().trimmed();
    auto at = resolveAddress(text, error);
    if (!at) return std::nullopt;
    const int size = std::clamp(input.value("size").toInt(256), 4, 4096);
    // A field holding an object (player.PlayerInventory): dissect the object itself.
    if (reader_ && isUnrealPathText(text)) {
        if (const auto t = mmod::unreal::resolve_path(*reader_, *process_, modules_, text.toStdString()); t && !t->is_object && t->property.is_object()) {
            const auto object = process_->read<mmod::Address>(*at).value_or(0);
            if (object && reader_->is_object(object)) at = object;
        }
    }
    mmod::StructDef def;
    if (input.value("layout").toString() != QLatin1String("guess") && reader_) {
        mmod::Address type = 0;
        if (reader_->is_object(*at)) {
            type = reader_->class_of(*at);
        } else if (isUnrealPathText(text)) {
            if (const auto t = mmod::unreal::resolve_path(*reader_, *process_, modules_, text.toStdString()); t && t->property.is_struct()) {
                type = t->property.struct_type;
            }
        }
        if (type) {
            def = {reader_->object_name(type), 0, mmod::unreal::struct_fields(*reader_, type)};
            if (!def.fields.empty()) def.size = def.fields.back().end();
        }
    }
    if (def.fields.empty()) {
        def = {"guessed", size, mmod::guess_fields(*process_, *at, size)};
    }
    return std::pair{*at, def};
}

QString Toolbox::fieldText(const mmod::StructField& f, const mmod::Snapshot& snap, mmod::Address base, bool live) const {
    const auto bytes = snap.field_bytes(f);
    if (bytes.empty()) return QStringLiteral("??");
    QString text = QString::fromStdString(mmod::format_field(f, bytes));
    if (live && f.source && reader_ && (f.type == mmod::ValueType::Bytes || f.pointer)) {
        const std::string engine = reader_->format_value(base, reader_->read_property(f.source));
        if (!engine.empty()) text = QString::fromStdString(engine);
    } else if (f.pointer) {
        std::uint64_t target = 0;
        std::memcpy(&target, bytes.data(), 8);
        if (const auto* module = modules_.find(target)) {
            text += QStringLiteral(" (%1)").arg(formatModuleOffset(QString::fromStdWString(module->name), target - module->base));
        } else if (reader_ && target && reader_->is_object(target)) {
            text += QStringLiteral(" -> %1 (%2)").arg(QString::fromStdString(reader_->object_name(target)),
                                                      QString::fromStdString(reader_->class_name(target)));
        }
    }
    return clip(text);
}

ToolResult Toolbox::dissect(const QJsonObject& input) const {
    QString error;
    const auto target = dissectTarget(input, &error);
    if (!target) return {error, true};
    const auto& [at, def] = *target;
    auto snap = mmod::take_snapshot(*process_, at, def.size);
    std::vector<bool> changed(def.fields.size(), false);
    const bool changedOnly = input.value("changed_only").toBool();
    if (changedOnly) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        const auto later = mmod::take_snapshot(*process_, at, def.size);
        for (std::size_t i = 0; i < def.fields.size(); ++i) changed[i] = mmod::field_changed(def.fields[i], snap, later);
        snap = later;
    }
    QStringList lines;
    lines << QStringLiteral("%1 at %2, layout: %3 (%4 fields, 0x%5 bytes)")
                 .arg(input.value("target").toString().trimmed(), where(at), QString::fromStdString(def.name))
                 .arg(def.fields.size())
                 .arg(def.size, 0, 16);
    int shown = 0;
    for (std::size_t i = 0; i < def.fields.size(); ++i) {
        if (changedOnly && !changed[i]) continue;
        const auto& f = def.fields[i];
        if (++shown > 200) {
            lines << QStringLiteral("  ... (more fields; use a smaller size or a filter)");
            break;
        }
        QString type = f.pointer ? QStringLiteral("pointer") : QString::fromUtf8(mmod::to_string(f.type).data());
        if (!f.note.empty()) type = QString::fromStdString(f.note);
        lines << QStringLiteral("  0x%1 %2: %3 = %4")
                     .arg(f.offset, 4, 16, QLatin1Char('0'))
                     .arg(QString::fromStdString(f.name), type, fieldText(f, snap, at, true));
    }
    if (changedOnly && shown == 0) lines << QStringLiteral("  (nothing changed in 0.5 s)");
    return {lines.join('\n')};
}

ToolResult Toolbox::watchChanges(const QJsonObject& input) {
    QString error;
    const auto target = dissectTarget(input, &error);
    if (!target) return {error, true};
    const auto& [at, def] = *target;
    const int seconds = std::clamp(input.value("seconds").toInt(5), 1, 30);
    const auto before = mmod::take_snapshot(*process_, at, def.size);
    scanProgress_.cancel = false;
    for (int waited = 0; waited < seconds * 10 && !scanProgress_.cancel; ++waited) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    const auto after = mmod::take_snapshot(*process_, at, def.size);
    QStringList lines;
    for (const auto& f : def.fields) {
        if (!mmod::field_changed(f, before, after)) continue;
        lines << QStringLiteral("  0x%1 %2: %3 -> %4")
                     .arg(f.offset, 4, 16, QLatin1Char('0'))
                     .arg(QString::fromStdString(f.name), fieldText(f, before, at, false), fieldText(f, after, at, false));
    }
    const QString head = QStringLiteral("Watched %1 at %2 for %3 s (layout: %4): ")
                             .arg(input.value("target").toString().trimmed(), where(at))
                             .arg(seconds)
                             .arg(QString::fromStdString(def.name));
    if (lines.isEmpty()) return {head + "nothing changed. Make something happen in the game while watching."};
    return {head + QStringLiteral("%1 field(s) changed:\n").arg(lines.size()) + lines.join('\n')};
}

// ---- Assembler and scripts ----------------------------------------------------------------------

namespace {

QString scriptError(const mmod::ScriptResult& r) {
    const QString e = QString::fromStdString(r.error);
    return r.line > 0 ? QStringLiteral("Line %1: %2").arg(r.line).arg(e) : e;
}

QString bytesText(const std::vector<std::uint8_t>& bytes, std::size_t max = 64) {
    QString out;
    for (std::size_t i = 0; i < bytes.size() && i < max; ++i) out += QStringLiteral("%1 ").arg(bytes[i], 2, 16, QLatin1Char('0')).toUpper();
    if (bytes.size() > max) out += QStringLiteral("... (%1 bytes)").arg(bytes.size());
    return out.trimmed();
}

}  // namespace

ToolResult Toolbox::assembleCode(const QJsonObject& input) const {
    if (!assembler_) return {"Not attached to a game.", true};
    QString at = input.value("address").toString().trimmed();
    if (at.isEmpty()) {
        if (modules_.modules().empty()) return {"Give an address.", true};
        at = QStringLiteral("%1").arg(modules_.modules().front().base, 0, 16);
    }
    QString error;
    const auto address = resolveAddress(at, &error);
    if (!address) return {error, true};
    const std::string script = QStringLiteral("%1:\n%2\n").arg(*address, 0, 16).arg(input.value("code").toString()).toStdString();
    const auto r = assembler_->run(script, mmod::ScriptSection::Enable, "assemble-check", true);
    if (!r.ok) return {scriptError(r), true};
    QStringList lines;
    const auto& bytes = r.writes.empty() ? std::vector<std::uint8_t>{} : r.writes.front().bytes;
    lines << QStringLiteral("%1 bytes at %2: %3").arg(bytes.size()).arg(where(*address), bytesText(bytes));
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const auto i = mmod::decode({bytes.data() + offset, bytes.size() - offset}, *address + offset);
        if (!i) break;
        lines << QStringLiteral("  %1").arg(QString::fromStdString(i->text));
        offset += i->length;
    }
    return {lines.join('\n')};
}

ToolResult Toolbox::injectionTemplate(const QJsonObject& input) const {
    if (!process_) return {"Not attached to a game.", true};
    QString error;
    const auto address = resolveAddress(input.value("address").toString(), &error);
    if (!address) return {error, true};
    std::string problem;
    const auto text = mmod::injection_template(*process_, modules_, *address, input.value("aob").toBool(), &problem);
    if (!text) return {QString::fromStdString(problem), true};
    return {QString::fromStdString(*text)};
}

ToolResult Toolbox::checkLua(const QJsonObject& input) const {
    const QString code = input.value("code").toString();
    if (code.trimmed().isEmpty()) return {"Give the Lua code.", true};
    const auto r = mmod::scripting::LuaEngine::check(code.toStdString(), "script");
    if (!r.ok) {
        return {r.line > 0 ? QStringLiteral("Line %1: %2").arg(r.line).arg(QString::fromStdString(r.error))
                           : QString::fromStdString(r.error),
                true};
    }
    return {QStringLiteral("OK: the syntax is fine (%1 lines). Nothing was run.").arg(code.count('\n') + 1)};
}

ToolResult Toolbox::checkScript(const QJsonObject& input) const {
    if (!assembler_) return {"Not attached to a game.", true};
    const bool enable = input.value("section").toString("enable") != QLatin1String("disable");
    const auto r = assembler_->run(input.value("script").toString().toStdString(),
                                   enable ? mmod::ScriptSection::Enable : mmod::ScriptSection::Disable,
                                   input.value("name").toString("check").toStdString(), true);
    if (!r.ok) return {scriptError(r), true};
    QStringList lines;
    lines << QStringLiteral("OK. The %1 part would write:").arg(enable ? "[ENABLE]" : "[DISABLE]");
    for (const auto& w : r.writes) {
        lines << QStringLiteral("  %1 bytes at %2: %3").arg(w.bytes.size()).arg(where(w.address), bytesText(w.bytes, 24));
    }
    for (const auto& l : r.log) lines << QStringLiteral("  (%1)").arg(QString::fromStdString(l));
    lines << "(Memory from alloc() is shown at a stand-in address; the real one is chosen when it runs.)";
    return {lines.join('\n')};
}

// ---- Changes ----------------------------------------------------------------------------------

std::variant<ToolResult, Change> Toolbox::prepare(const ToolCall& call) {
    if (!writesAllowed_) {
        return ToolResult{frontend_ == Frontend::Agent
                              ? "Changes to the game are switched off for this session (allow_writes true turns them on)."
                              : "The user has switched off changes to the game. Tell them what you'd change instead.",
                          true};
    }
    // A game's files (no attaching needed).
    if (call.name == "put_back_game_files") {
        Change change;
        change.kind = Change::Kind::PutBack;
        change.target = QDir::toNativeSeparators(QFileInfo(call.input.value("dump_folder").toString().trimmed()).absoluteFilePath());
        change.on = call.input.value("game").toString().trimmed();
        change.reason = call.input.value("reason").toString().trimmed();
        // Which files would go back, so the user approves those.
        const PutBackSummary check = putBackGameFiles(change.target, change.on, true);
        if (!check.ok) return ToolResult{check.text(), true};
        if (check.changed.isEmpty()) return ToolResult{check.text(), true};
        change.currentText = check.game;
        change.arguments = check.changed;
        return change;
    }
    if (call.name == "mods_switch") {
        ModLibrary library(call.input.value("game").toString().trimmed());
        QString error;
        if (!library.open(&error)) return ToolResult{error, true};
        const auto m = library.mod(call.input.value("mod").toString().trimmed());
        if (!m) return ToolResult{"There's no mod called " + call.input.value("mod").toString() + " (mods_list lists them).", true};
        Change change;
        change.kind = Change::Kind::Mods;
        change.target = QDir::toNativeSeparators(library.game());
        change.scriptName = m->name;
        change.enable = call.input.value("on").toBool(true);
        change.reason = call.input.value("reason").toString().trimmed();
        if (m->enabled == change.enable) {
            return ToolResult{QStringLiteral("\"%1\" is already %2.").arg(m->name, change.enable ? QStringLiteral("on") : QStringLiteral("off"))};
        }
        const ModChange check = library.setEnabled(m->name, change.enable, true);
        if (!check.ok) return ToolResult{check.text(), true};
        change.valueText = check.text();
        return change;
    }
    if (call.name == "restore_game_files") {
        Change change;
        change.kind = Change::Kind::Restore;
        change.target = QDir::toNativeSeparators(QFileInfo(call.input.value("game").toString().trimmed()).absoluteFilePath());
        change.reason = call.input.value("reason").toString().trimmed();
        if (!QFileInfo(change.target).isDir()) return ToolResult{change.target + " isn't a folder; give the game's folder.", true};
        return change;
    }
    if (!process_) return ToolResult{"Not attached to a game.", true};
    QString error;

    if (call.name == "run_script") {
        if (!assembler_) return ToolResult{"Not attached to a game.", true};
        Change change;
        change.kind = Change::Kind::Script;
        change.script = call.input.value("script").toString();
        change.scriptName = call.input.value("name").toString().trimmed();
        change.enable = call.input.value("section").toString("enable") != QLatin1String("disable");
        change.reason = call.input.value("reason").toString().trimmed();
        if (change.scriptName.isEmpty()) return ToolResult{"Give the script a name.", true};
        // Check it first, so the user only approves scripts that can run.
        const auto dry = assembler_->run(change.script.toStdString(),
                                         change.enable ? mmod::ScriptSection::Enable : mmod::ScriptSection::Disable,
                                         change.scriptName.toStdString(), true);
        if (!dry.ok) return ToolResult{"The script has a problem (nothing was changed): " + scriptError(dry), true};
        std::size_t bytes = 0;
        for (const auto& w : dry.writes) bytes += w.bytes.size();
        change.currentText = QStringLiteral("writes %1 bytes in %2 place(s)").arg(bytes).arg(dry.writes.size());
        change.target = change.scriptName;
        return change;
    }
    if (call.name == "test_helper") {
        const auto findings = mmod::detect_anti_cheat_modules(mmod::ModuleMap(process_->modules()));
        if (mmod::anti_cheat_running(findings)) {
            return ToolResult{QString::fromStdString(mmod::describe_anti_cheat(findings)), true};
        }
        Change change;
        change.kind = Change::Kind::Helper;
        change.target = QString::fromStdWString(process_->name());
        change.reason = call.input.value("reason").toString().trimmed();
        return change;
    }
    if (call.name == "mono_connect") {
        if (!mmod::mono::supported(mmod::ModuleMap(process_->modules()))) {
            return ToolResult{"This isn't a Unity game (Mono or IL2CPP).", true};
        }
        if (auto existing = MonoLink::instance().client(process_->pid()); existing && existing->helper().ping()) {
            return ToolResult{"Already connected to the game's C# code; the mono_ tools and mono: paths work."};
        }
        const auto findings = mmod::detect_anti_cheat_modules(mmod::ModuleMap(process_->modules()));
        if (mmod::anti_cheat_running(findings)) {
            return ToolResult{QString::fromStdString(mmod::describe_anti_cheat(findings)), true};
        }
        Change change;
        change.kind = Change::Kind::Mono;
        change.target = QString::fromStdWString(process_->name());
        change.reason = call.input.value("reason").toString().trimmed();
        return change;
    }
    if (call.name == "unreal_fly") {
        if (!reader_) return ToolResult{"This isn't an Unreal Engine game MMOD can read.", true};
        if (!reader_->player_pawn()) return ToolResult{"There's no player right now (is a level loaded?).", true};
        Change change;
        change.kind = Change::Kind::Fly;
        change.target = QStringLiteral("player");
        const bool fly = call.input.value("fly").toBool();
        const bool walls = call.input.value("through_walls").toBool();
        change.enable = fly;
        change.valueText = QStringLiteral("%1%2").arg(fly ? QStringLiteral("fly") : QStringLiteral("walk"),
                                                      walls ? QStringLiteral(", through walls") : QString());
        change.arguments = {walls ? QStringLiteral("1") : QStringLiteral("0")};
        change.reason = call.input.value("reason").toString().trimmed();
        return change;
    }
    if (call.name == "unreal_spawn") {
        if (!reader_) return ToolResult{"This isn't an Unreal Engine game MMOD can read.", true};
        if (!reader_->player_pawn()) return ToolResult{"There's no player right now (is a level loaded?).", true};
        const QString className = call.input.value("class").toString().trimmed();
        if (className.isEmpty() || (!className.startsWith(QLatin1Char('/')) && !reader_->find_class(className.toStdString()))) {
            return ToolResult{"There's no loaded class called " + className +
                                  " (unreal_spawn_classes lists them; with all=true, also paths of ones not loaded yet).",
                              true};
        }
        const double distance = call.input.value("distance").toDouble(3.0);
        if (!(distance > 0 && distance <= 100)) return ToolResult{"distance is in metres, from 0 to 100.", true};
        Change change;
        change.kind = Change::Kind::Spawn;
        change.target = className;
        change.valueText = QString::number(distance);
        change.currentText = QStringLiteral("not there");
        change.reason = call.input.value("reason").toString().trimmed();
        return change;
    }
    if (call.name == "unreal_teleport") {
        if (!reader_) return ToolResult{"This isn't an Unreal Engine game MMOD can read.", true};
        if (!reader_->player_pawn()) return ToolResult{"There's no player right now (is a level loaded?).", true};
        const QString to = call.input.value("to").toString().trimmed();
        const QString by = call.input.value("by").toString().trimmed();
        // Where the player is takes a call into the game: only after approval (or without a move,
        // as a read).
        if (to.isEmpty() && by.isEmpty()) {
            Change change;
            change.kind = Change::Kind::Teleport;
            change.target = QStringLiteral("where");
            change.valueText = QStringLiteral("where the player is");
            change.currentText = QStringLiteral("unknown");
            change.reason = QStringLiteral("Read where the player is (a call into the game)");
            return change;
        }
        const QStringList parts = (to.isEmpty() ? by : to).split(QLatin1Char(','));
        bool ok = parts.size() == 3;
        for (int i = 0; ok && i < 3; ++i) parts[i].trimmed().toDouble(&ok);
        if (!ok) return ToolResult{"Give x,y,z (three numbers).", true};
        Change change;
        change.kind = Change::Kind::Teleport;
        change.target = to.isEmpty() ? QStringLiteral("by") : QStringLiteral("to");
        change.valueText = (to.isEmpty() ? by : to);
        change.currentText = QStringLiteral("where it is now");
        change.reason = call.input.value("reason").toString().trimmed();
        return change;
    }
    if (call.name == "unreal_call") {
        if (!reader_) return ToolResult{"This isn't an Unreal Engine game MMOD can read.", true};
        Change change;
        change.kind = Change::Kind::UnrealCall;
        change.target = call.input.value("function").toString().trimmed();
        change.on = call.input.value("target").toString().trimmed();
        change.reason = call.input.value("reason").toString().trimmed();
        for (const auto& a : call.input.value("arguments").toArray()) change.arguments << (a.isString() ? a.toString() : a.toVariant().toString());
        QString why;
        const auto object = unrealObject(change.on, &why);
        if (!object) return ToolResult{why, true};
        std::string error;
        const auto pe = mmod::unreal::find_process_event(*reader_, *process_, &error);
        if (!pe) return ToolResult{QString::fromStdString(error), true};
        const auto fn = mmod::unreal::function_named(*reader_, *process_, *pe, *object, change.target.toStdString());
        if (!fn) return ToolResult{QStringLiteral("%1 has no function %2 (unreal_functions lists them).").arg(change.on, change.target), true};
        change.currentText = QString::fromStdString(fn->signature());
        return change;
    }
    if (call.name == "export_trainer") return exportTrainer(call.input);
    if (call.name == "unreal_console" || call.name == "unreal_unlock_console") {
        if (!reader_) return ToolResult{"This isn't an Unreal Engine game MMOD can read.", true};
        Change change;
        change.currentText = QString::fromStdWString(process_->name());
        change.reason = call.input.value("reason").toString().trimmed();
        if (call.name == "unreal_console") {
            change.kind = Change::Kind::Console;
            change.target = call.input.value("command").toString().trimmed();
            std::string why;
            if (mmod::unreal::blocked_console_command(change.target.toStdString(), &why)) {
                return ToolResult{QString::fromStdString(why), true};
            }
            return change;
        }
        // Nothing to approve if the console is already there: just say so.
        const auto state = mmod::unreal::console_state(*reader_, *process_);
        if (state.console) {
            QStringList keys;
            for (const auto& k : state.keys) keys << QString::fromStdString(k);
            return ToolResult{keys.isEmpty() ? QStringLiteral("The game has its console, but no key opens it; use unreal_console.")
                                             : QStringLiteral("The game has its console: %1 opens it.").arg(keys.join(" or "))};
        }
        change.kind = Change::Kind::ConsoleUnlock;
        change.target = QStringLiteral("console");
        return change;
    }
    if (call.name == "unity_spawn") {
        const auto client = MonoLink::instance().client(process_->pid());
        if (!client) return ToolResult{"Not connected to the game's C# code yet: call mono_connect first.", true};
        const double distance = call.input.value("distance").toDouble(3.0);
        if (!(distance > 0 && distance <= 100)) return ToolResult{"distance is in metres, from 0 to 100.", true};
        Change change;
        change.kind = Change::Kind::UnitySpawn;
        const QString path = call.input.value("path").toString().trimmed();
        if (!path.isEmpty()) {
            // Loaded when it's approved; checked against the game's list now.
            std::string why;
            const auto paths = mmod::unity::resource_prefabs(mmod::unity::data_folder(process_->path()), &why);
            if (std::find(paths.begin(), paths.end(), path.toStdString()) == paths.end()) {
                return ToolResult{"The game's Resources folders have no prefab at " + path + " (unity_prefabs with all=true lists them).", true};
            }
            change.on = path;
            change.target = path;
        } else {
            if (!call.input.contains("object")) return ToolResult{"Give object (an ID or name) or path (a Resources path).", true};
            const auto id = sceneObjectId(*client, *process_, call.input.value("object"), &error);
            if (!id) return ToolResult{error, true};
            change.sceneId = *id;
            std::string why;
            const auto node = client->scene_object(change.sceneId, &why);
            if (!node) return ToolResult{QString::fromStdString(why), true};
            change.target = QStringLiteral("%1 (ID %2)").arg(QString::fromStdString(node->name)).arg(node->id);
        }
        change.valueText = QString::number(distance);
        change.currentText = QStringLiteral("not there");
        change.reason = call.input.value("reason").toString().trimmed();
        return change;
    }
    if (call.name == "unity_scene_set") {
        const auto client = MonoLink::instance().client(process_->pid());
        if (!client) return ToolResult{"Not connected to the game's C# code yet: call mono_connect first.", true};
        Change change;
        change.kind = Change::Kind::Scene;
        const auto id = sceneObjectId(*client, *process_, call.input.value("object"), &error);
        if (!id) return ToolResult{error, true};
        change.sceneId = *id;
        change.sceneField = call.input.value("field").toString();
        QString value = call.input.value("value").toVariant().toString().trimmed();
        if (change.sceneField == "active") {
            if (value == "true" || value == "1") value = "1";
            else if (value == "false" || value == "0") value = "0";
            else return ToolResult{"active is true or false.", true};
        } else if (change.sceneField != "position" && change.sceneField != "scale") {
            return ToolResult{"field is active, position or scale.", true};
        }
        std::string why;
        const auto node = client->scene_object(change.sceneId, &why);
        if (!node) return ToolResult{QString::fromStdString(why), true};
        change.target = QStringLiteral("%1 (ID %2)").arg(QString::fromStdString(node->name)).arg(node->id);
        change.currentText = change.sceneField == "active" ? (node->active ? "1" : "0")
                             : change.sceneField == "position" ? QString::fromStdString(node->position)
                                                               : QString::fromStdString(node->scale);
        change.valueText = value;
        change.reason = call.input.value("reason").toString().trimmed();
        return change;
    }
    if (call.name == "mono_call") {
        const auto client = MonoLink::instance().client(process_->pid());
        if (!client) return ToolResult{"Not connected to the game's C# code yet: call mono_connect first.", true};
        Change change;
        change.kind = Change::Kind::Call;
        change.target = call.input.value("method").toString().trimmed();
        if (change.target.isEmpty()) return ToolResult{"Missing method.", true};
        const QJsonValue args = call.input.value("arguments");
        if (args.isString()) {
            change.arguments << args.toString();  // one argument
        } else if (!args.isUndefined() && !args.isNull() && !args.isArray()) {
            return ToolResult{"arguments must be a list of texts.", true};
        }
        for (const auto& a : args.toArray()) {
            change.arguments << (a.isString() ? a.toString() : a.toVariant().toString());
        }
        change.on = call.input.value("on").toString().trimmed();
        change.reason = call.input.value("reason").toString().trimmed();
        // An object that's gone would make the call fail (or crash inside the game): said now.
        bool staleWarning = false;
        QString hex = change.on;
        if (hex.startsWith(QString::fromStdString(client->prefix()))) hex = hex.mid(static_cast<int>(client->prefix().size()));
        if (hex.startsWith("object:")) {
            bool ok = false;
            const mmod::Address object = hex.mid(7).toULongLong(&ok, 16);
            const auto state = ok ? client->unity_state(*process_, object) : mmod::mono::Client::UnityState::NotUnity;
            if (state == mmod::mono::Client::UnityState::Destroyed) {
                return ToolResult{change.on + " is gone: Unity has destroyed it, so a call on it fails. Find a live one with "
                                              "mono_find_objects or unity_scene.",
                                  true};
            }
            if (state == mmod::mono::Client::UnityState::NotAnObject) {
                return ToolResult{"There's no C# object at " + change.on + " (any more?). Find one with mono_find_objects.", true};
            }
            if (state == mmod::mono::Client::UnityState::MaybeStale) staleWarning = true;
        }
        const CallPair pair = callPair(*client, change.target, change.arguments);
        change.currentText = pair.getterOnly ? QStringLiteral("named like a getter, so it should only read a value")
                             : pair.getter.isEmpty() ? QStringLiteral("undo can't take this back")
                                                     : QStringLiteral("undo sets the value back");
        if (staleWarning) change.currentText += QStringLiteral("; careful: the object may be a stale copy in memory");
        return change;
    }
    if (call.name == "run_lua") {
        if (!lua_) return ToolResult{"Lua scripting isn't available here.", true};
        Change change;
        change.kind = Change::Kind::Lua;
        change.script = call.input.value("code").toString();
        change.scriptName = call.input.value("name").toString().trimmed();
        change.reason = call.input.value("reason").toString().trimmed();
        if (change.scriptName.isEmpty()) return ToolResult{"Give the script a name.", true};
        if (change.script.trimmed().isEmpty()) return ToolResult{"Give the Lua code.", true};
        // Check the syntax first, so the user only approves scripts that can run.
        const auto checked = mmod::scripting::LuaEngine::check(change.script.toStdString(), change.scriptName.toStdString());
        if (!checked.ok) {
            return ToolResult{QStringLiteral("The Lua script has a problem (nothing was run): line %1: %2")
                                  .arg(checked.line)
                                  .arg(QString::fromStdString(checked.error)),
                              true};
        }
        change.currentText = QStringLiteral("%1 lines").arg(change.script.count('\n') + 1);
        change.target = change.scriptName;
        return change;
    }
    if (call.name == "disable_instruction") {
        const auto address = resolveAddress(call.input.value("address").toString(), &error);
        if (!address) return ToolResult{error, true};
        const auto code = mmod::disassemble(*process_, *address, 1);
        if (code.empty()) return ToolResult{"There's no valid instruction at " + where(*address) + ".", true};
        if (const auto* module = modules_.find(*address); module && mmod::is_shared_system_module(*module)) {
            return ToolResult{QStringLiteral("%1 is shared code in %2 that the whole game (and Windows) uses; disabling "
                                             "it would break everything. Look at its callers in watch_access, or freeze "
                                             "the value instead.")
                                  .arg(where(*address), QString::fromStdWString(module->name)),
                              true};
        }
        Change change;
        change.kind = Change::Kind::Patch;
        change.path = {L"", *address, {}};
        change.type = mmod::ValueType::Bytes;
        change.bytes = QByteArray(code[0].length, '\x90');  // NOP
        change.target = where(*address);
        change.currentText = QString::fromStdString(code[0].text);
        change.valueText = QStringLiteral("NOP x%1").arg(code[0].length);
        change.reason = call.input.value("reason").toString().trimmed();
        return change;
    }

    QJsonObject input = call.input;
    if (call.name == "set_game_speed") {
        const QJsonValue given = input.value("speed");
        bool ok = given.isDouble();
        const double wanted = given.isString() ? given.toString().toDouble(&ok) : given.toDouble();
        if (!ok) return ToolResult{"speed must be a number, e.g. 2 or 0.5.", true};
        const QString method = input.value("method").toString("auto");
        if (method != "auto" && method != "world" && method != "clock" && method != "character") {
            return ToolResult{"method must be auto, world, clock or character.", true};
        }
        if (method == "clock" || (method == "auto" && !reader_)) {
            // The speedhack (the game's clocks).
            if (!clock_) return ToolResult{"The speedhack isn't available here.", true};
            const auto findings = mmod::detect_anti_cheat_modules(mmod::ModuleMap(process_->modules()));
            if (mmod::anti_cheat_running(findings)) {
                return ToolResult{QString::fromStdString(mmod::describe_anti_cheat(findings)), true};
            }
            Change change;
            change.kind = Change::Kind::Clock;
            change.speed = std::clamp(wanted, mmod::kMinClockSpeed, mmod::kMaxClockSpeed);
            change.target = QString::fromStdWString(process_->name());
            change.valueText = QString::number(change.speed);
            change.currentText = QString::number(clock_->speed());
            change.reason = input.value("reason").toString().trimmed();
            return change;
        }
        // The world's time dilation (see mmod::unreal::kGameSpeedPath), or the character's own.
        const bool character = method == "character";
        if (!reader_) {
            return ToolResult{character ? "The character's speed can only be set in Unreal Engine games."
                                        : "The world speed can only be set in Unreal Engine games; use method clock.",
                              true};
        }
        const double speed = std::clamp(wanted, double(mmod::unreal::kMinGameSpeed), double(mmod::unreal::kMaxGameSpeed));
        const std::string_view path = character ? mmod::unreal::kCharacterSpeedPath : mmod::unreal::kGameSpeedPath;
        input["target"] = QString::fromUtf8(path.data(), static_cast<qsizetype>(path.size()));
        input["value"] = QString::number(speed);
    }
    const auto target = resolveTarget(input, &error);
    if (!target) return ToolResult{error, true};

    Change change;
    change.kind = call.name == "freeze_value" ? Change::Kind::Freeze : Change::Kind::Write;
    change.path = target->path;
    change.type = target->type;
    change.bitMask = target->bitMask;
    change.target = target->label;
    change.currentText = readText(*target);
    change.description = input.value("description").toString().trimmed();
    change.reason = input.value("reason").toString().trimmed();
    QString value = input.value("value").toVariant().toString().trimmed();
    if (value.isEmpty()) {
        if (change.kind == Change::Kind::Write) return ToolResult{"Missing value.", true};
        value = change.currentText;  // freeze at the current value
    }
    try {
        const auto parsed = mmod::parse_value(target->type, value.toStdString());
        change.bytes = QByteArray(reinterpret_cast<const char*>(parsed.bytes.data()), static_cast<qsizetype>(parsed.bytes.size()));
    } catch (const std::invalid_argument& e) {
        return ToolResult{QString::fromUtf8(e.what()), true};
    }
    change.valueText = value;
    if (!mmod::resolve(*process_, modules_, change.path)) return ToolResult{change.target + " can't be followed right now.", true};
    return change;
}

ToolResult Toolbox::testHelper(const mmod::Process& process, const mmod::ModuleMap& modules) {
    std::string error;
    const bool alreadyThere = mmod::helper_loaded(process);
    auto helper = mmod::HelperConnection::load(process, modules, mmod::default_helper_path(), &error);
    if (!helper) return {QStringLiteral("The helper couldn't be loaded: %1").arg(QString::fromStdString(error)), true};
    const auto pong = helper->ping(&error);
    if (alreadyThere && pong) {
        // In use (the speedhack, Unity): leave it where it is.
        return {QStringLiteral("MMOD can run code in %1: its helper is already in the game (in use) and answered (%2).")
                    .arg(QString::fromStdWString(process.name()), QString::fromStdString(*pong))};
    }
    const bool removed = helper->unload(process, &error);
    if (!pong || !removed) {
        return {QStringLiteral("The helper loaded but %1: %2")
                    .arg(pong ? "couldn't be removed" : "didn't answer", QString::fromStdString(error)),
                true};
    }
    return {QStringLiteral("MMOD can run code in %1: its helper loaded, answered (%2) and was removed again.")
                .arg(QString::fromStdWString(process.name()), QString::fromStdString(*pong))};
}

// dump_game: MMOD-Dump.exe, waited for (it runs on a worker thread).
ToolResult Toolbox::saveValuesTool(const QJsonObject& input) const {
    const QString path = input.value("path").toString().trimmed();
    QFile file(path);
    if (path.isEmpty() || !file.open(QIODevice::ReadOnly)) return {"Can't open the save file " + path + ".", true};
    constexpr qint64 kMost = 64 * 1024 * 1024;
    if (file.size() > kMost) return {"The save is bigger than 64 MB; MMOD reads named values only in smaller files.", true};
    QByteArray data = file.readAll();
    const auto unpacked = unpack_save(data);
    if (unpacked) data = unpacked->inside;
    const SaveFields fields = read_save_fields(data);
    if (fields.format == SaveFormat::None) {
        return {"MMOD finds no named values in this file (it may be packed, encrypted or a format of the game's own). "
                "The save editor's Bytes tab still finds and changes values in it.", true};
    }
    const QString filter = input.value("filter").toString().trimmed();
    auto kindName = [](SaveField::Kind k) {
        switch (k) {
        case SaveField::Kind::Whole: return QStringLiteral("whole number");
        case SaveField::Kind::Number: return QStringLiteral("number");
        case SaveField::Kind::Text: return QStringLiteral("text");
        case SaveField::Kind::TrueFalse: return QStringLiteral("true/false");
        case SaveField::Kind::Numbers: return QStringLiteral("numbers");
        case SaveField::Kind::Other: break;
        }
        return QStringLiteral("other");
    };
    QStringList lines;
    int matched = 0;
    for (const auto& f : fields.fields) {
        if (!filter.isEmpty() && !f.path.contains(filter, Qt::CaseInsensitive)) continue;
        ++matched;
        if (lines.size() >= 400) continue;
        QString value = f.value;
        if (value.size() > 200) value = value.left(200) + QStringLiteral("…");
        lines << QStringLiteral("%1 = %2 (%3%4)").arg(f.path, value, kindName(f.kind), f.editable ? QString() : QStringLiteral(", can't be changed"));
    }
    QString head = QStringLiteral("%1, %2 value(s)%3").arg(unpacked ? save_packing_name(unpacked->packing) : save_format_name(fields.format)).arg(matched)
                       .arg(fields.truncated ? QStringLiteral(" (the file has more than MMOD lists)") : QString());
    if (matched > lines.size()) head += QStringLiteral(", the first %1 shown (use filter)").arg(lines.size());
    return ToolResult{head + ":\n" + lines.join('\n')};
}

ToolResult Toolbox::dumpGameTool(const QJsonObject& input) const {
    QString game = input.value("game").toString().trimmed();
    if (game.isEmpty()) {
        if (!process_) {
            return {frontend_ == Frontend::Agent ? "Give `game` (the game's folder) or attach to the game first."
                                                 : "Give `game` (the game's folder), or ask the user to pick their game in the Processes tab.",
                    true};
        }
        game = gameFolderOf(QString::fromStdWString(process_->path()));
        if (game.isEmpty()) return {"Windows won't tell MMOD where this game's files are; give `game` (its folder).", true};
    }
    const QString output = input.value("output").toString().trimmed();
    if (output.isEmpty()) return {"Give `output`: a new or empty folder to write into.", true};
    const QDir out(QFileInfo(output).absoluteFilePath());
    if (out.exists() && !out.isEmpty()) return {QDir::toNativeSeparators(out.path()) + " already has files in it; give a new or empty folder.", true};
    DumpRequest request;
    request.game = game;
    request.output = QDir::toNativeSeparators(out.path());
    const QJsonValue kinds = input.value("kinds");
    const QStringList wanted = kinds.isArray() ? kinds.toVariant().toStringList() : kinds.toString().split(',', Qt::SkipEmptyParts);
    for (const QString& kind : wanted) {
        const QString k = kind.trimmed().toLower();
        if (!dumpKinds().contains(k)) return {"Unknown kind " + k + " (kinds: " + dumpKinds().join(", ") + ").", true};
        request.kinds << k;
    }
    request.allAssemblies = input.value("all_assemblies").toBool();
    const DumpSummary summary = dumpGame(request);
    QString text = summary.text();
    // IL2CPP: no C# in the files, but outlines of the classes from the running game, when connected.
    if (summary.ok && summary.engine.contains(QStringLiteral("IL2CPP")) &&
        (request.kinds.isEmpty() || request.kinds.contains(QStringLiteral("scripts")))) {
        const bool same = process_ && QDir::cleanPath(gameFolderOf(QString::fromStdWString(process_->path())))
                                              .compare(QDir::cleanPath(QFileInfo(game).isDir() ? game : QFileInfo(game).absolutePath()),
                                                       Qt::CaseInsensitive) == 0;
        if (same && MonoLink::instance().client(process_->pid())) {
            const OutlineSummary outlines =
                writeClassOutlinesOf(process_->pid(), QDir(request.output).filePath(QStringLiteral("Scripts")), request.allAssemblies);
            text += '\n' + outlines.text();
        } else {
            text += QStringLiteral("\nTo also get outlines of its C# classes (fields, methods, where their code is), attach to the "
                                   "running game, mono_connect, and dump again (or use mono_outline_classes).");
        }
    }
    return {text + (summary.files ? "\nIn: " + request.output : QString()), !summary.ok};
}

// mono_outline_classes: the classes of the connected game as .cs outlines (on a worker thread, with
// its own connection to the helper).
ToolResult Toolbox::monoOutlineClasses(const QJsonObject& input) const {
    if (!MonoLink::instance().client(process_->pid())) return {"Call mono_connect first.", true};
    const QString output = input.value("output").toString().trimmed();
    if (output.isEmpty()) return {"Give `output`: a new or empty folder to write into.", true};
    const QDir out(QFileInfo(output).absoluteFilePath());
    if (out.exists() && !out.isEmpty()) return {QDir::toNativeSeparators(out.path()) + " already has files in it; give a new or empty folder.", true};
    const OutlineSummary summary = writeClassOutlinesOf(process_->pid(), out.path(), input.value("all_assemblies").toBool());
    return {summary.text() + (summary.files ? "\nIn: " + QDir::toNativeSeparators(out.path()) : QString()), !summary.ok};
}

// export_trainer: the cheats checked and put together now (so the approval shows them), the file
// written once approved.
std::variant<ToolResult, Change> Toolbox::exportTrainer(const QJsonObject& input) {
    if (!process_) return ToolResult{"Not attached to a game (the trainer is for the game MMOD is attached to).", true};
    QString path = input.value("path").toString().trimmed();
    if (!path.endsWith(QStringLiteral(".exe"), Qt::CaseInsensitive)) return ToolResult{"path must end in .exe.", true};
    path = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    if (QFileInfo::exists(path)) return ToolResult{path + " is already there; give another path (it isn't overwritten).", true};
    mmod::trainer::Spec spec;
    spec.process = process_->name();
    const QString game = QString::fromStdWString(spec.process);
    spec.title = input.value("title").toString().trimmed().toStdString();
    if (spec.title.empty()) spec.title = QFileInfo(game).completeBaseName().toStdString() + " trainer";

    QStringList names;
    auto add = [&](mmod::trainer::Cheat cheat) {
        names << QString::fromStdString(cheat.name) + (cheat.hotkey.empty() ? QString() : QStringLiteral(" (%1)").arg(QString::fromStdString(cheat.hotkey)));
        spec.cheats.push_back(std::move(cheat));
    };
    // Cheats given as objects (a JSON text works too, as the command line passes them).
    for (const auto& item : input.value("cheats").toArray()) {
        QJsonObject c = item.toObject();
        if (item.isString()) c = QJsonDocument::fromJson(item.toString().toUtf8()).object();
        mmod::trainer::Cheat cheat;
        cheat.name = c.value("name").toString().trimmed().toStdString();
        cheat.hotkey = c.value("hotkey").toString().trimmed().toStdString();
        if (cheat.name.empty()) return ToolResult{"Every cheat needs a name.", true};
        const QString lua = c.value("lua").toString();
        const QString aa = c.value("auto_assembler").toString();
        if (!lua.trimmed().isEmpty()) {
            cheat.kind = mmod::trainer::Cheat::Kind::Lua;
            cheat.script = lua.toStdString();
        } else if (!aa.trimmed().isEmpty()) {
            cheat.kind = mmod::trainer::Cheat::Kind::AutoAssembler;
            cheat.script = aa.toStdString();
        } else if (!c.value("target").toString().trimmed().isEmpty()) {
            QString error;
            const auto target = resolveTarget(c, &error);
            if (!target) return ToolResult{QStringLiteral("Cheat '%1': %2").arg(QString::fromStdString(cheat.name), error), true};
            if (!target->source.isEmpty()) {
                return ToolResult{QStringLiteral("Cheat '%1': a trainer can't follow C# paths; use the value's address list entry or a "
                                       "Lua cheat (mono.write) instead.")
                            .arg(QString::fromStdString(cheat.name)),
                        true};
            }
            const QString value = c.value("value").toString().trimmed();
            if (value.isEmpty()) return ToolResult{QStringLiteral("Cheat '%1' needs a value to keep.").arg(QString::fromStdString(cheat.name)), true};
            mmod::trainer::HeldValue held;
            held.path = target->path;
            held.type = target->type;
            held.label = cheat.name;
            try {
                const auto parsed = mmod::parse_value(target->type, value.toStdString());
                for (const auto b : parsed.bytes) held.bytes.push_back(static_cast<std::uint8_t>(b));
            } catch (const std::invalid_argument& e) {
                return ToolResult{QStringLiteral("Cheat '%1': %2").arg(QString::fromStdString(cheat.name), QString::fromUtf8(e.what())), true};
            }
            cheat.kind = mmod::trainer::Cheat::Kind::Value;
            cheat.values.push_back(std::move(held));
        } else {
            return ToolResult{QStringLiteral("Cheat '%1' needs lua, auto_assembler or target + value.").arg(QString::fromStdString(cheat.name)), true};
        }
        add(std::move(cheat));
    }
    // .lua files: one cheat each (its name and hotkey from '-- name:' and '-- hotkey:' lines).
    for (const auto& item : input.value("lua_files").toArray()) {
        QFile file(item.toString().trimmed());
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return ToolResult{"Can't read " + file.fileName() + ".", true};
        const QString script = QString::fromUtf8(file.readAll());
        mmod::trainer::Cheat cheat;
        cheat.kind = mmod::trainer::Cheat::Kind::Lua;
        cheat.script = script.toStdString();
        cheat.name = QFileInfo(file.fileName()).completeBaseName().toStdString();
        for (const QString& line : script.split('\n')) {
            const QString t = line.trimmed();
            if (t.startsWith(QStringLiteral("-- name:"), Qt::CaseInsensitive)) cheat.name = t.mid(8).trimmed().toStdString();
            if (t.startsWith(QStringLiteral("-- hotkey:"), Qt::CaseInsensitive)) cheat.hotkey = t.mid(10).trimmed().toStdString();
        }
        add(std::move(cheat));
    }
    // Cheats from the library, by name.
    if (const auto wanted = input.value("library").toArray(); !wanted.isEmpty()) {
        const auto library = cheatLibrary();
        for (const auto& item : wanted) {
            const QString name = item.toString().trimmed();
            const auto it = std::find_if(library.begin(), library.end(), [&](const LibraryCheat& c) { return c.name.compare(name, Qt::CaseInsensitive) == 0; });
            if (it == library.end()) return ToolResult{"No cheat named " + name + " in the library (see cheat_library).", true};
            mmod::trainer::Cheat cheat;
            cheat.kind = mmod::trainer::Cheat::Kind::Lua;
            cheat.name = it->name.toStdString();
            cheat.hotkey = it->hotkey.toStdString();
            cheat.script = it->script.toStdString();
            add(std::move(cheat));
        }
    }
    if (spec.cheats.empty()) return ToolResult{"No cheats: give cheats, lua_files and/or library.", true};

    Change change;
    change.kind = Change::Kind::Trainer;
    change.target = QDir::toNativeSeparators(path);
    change.currentText = game;
    change.valueText = names.join(QStringLiteral(", "));
    change.reason = input.value("reason").toString().trimmed();
    const auto bytes = mmod::trainer::write_spec(spec);
    change.bytes = QByteArray(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size()));
    return change;
}

ToolResult Toolbox::apply(const Change& change) {
    if (change.kind == Change::Kind::PutBack) {
        const PutBackSummary done = putBackGameFiles(change.target, change.on, false);
        if (!done.ok) return {done.text(), true};
        return {QStringLiteral("Approved and done: put %1 file(s) back into the game in %2 (restore_game_files undoes it).\n%3")
                    .arg(done.count)
                    .arg(done.game, done.text())};
    }
    if (change.kind == Change::Kind::Mods) {
        ModLibrary library(change.target);
        QString error;
        if (!library.open(&error)) return {error, true};
        const ModChange done = library.setEnabled(change.scriptName, change.enable);
        if (!done.ok) return {done.text(), true};
        return {QStringLiteral("Approved and done: \"%1\" is %2.\n%3")
                    .arg(change.scriptName, change.enable ? QStringLiteral("on") : QStringLiteral("off (the game's own files are back)"),
                         done.text())};
    }
    if (change.kind == Change::Kind::Restore) {
        const PutBackSummary done = restoreGameFiles(change.target);
        if (!done.ok) return {done.text(), true};
        return {QStringLiteral("Approved and done: %1 of the game's own files put back.%2")
                    .arg(done.count)
                    .arg(done.notes.isEmpty() ? QString() : "\n" + done.notes.join('\n'))};
    }
    if (change.kind == Change::Kind::Clock) {
        if (!clock_) return {"The speedhack isn't available here.", true};
        const double previous = clock_->speed();
        QString error;
        if (!clock_->setSpeed(change.speed, &error)) return {"The game's clocks couldn't be changed: " + error, true};
        UndoEntry entry;
        entry.label = QStringLiteral("game clock speed %1x").arg(change.speed);
        entry.clockSpeed = previous;
        undo_.push_back(entry);
        return {QStringLiteral("Approved and done: %1's clocks run at %2x (the speedhack). Undo puts them back to %3x.")
                    .arg(change.target, change.valueText)
                    .arg(previous)};
    }
    if (change.kind == Change::Kind::Helper) return testHelper(*process_, mmod::ModuleMap(process_->modules()));
    if (change.kind == Change::Kind::Mono) {
        QString error;
        const auto client = MonoLink::instance().connect(*process_, &error);
        if (!client) return {"Couldn't connect to the game's C# code: " + error, true};
        const auto assemblies = client->assemblies();
        return {QStringLiteral("Approved and done: connected to the game's C# code (%1, %2 assemblies). The game's own "
                               "classes are in Assembly-CSharp; use mono_find_classes next.")
                    .arg(QString::fromStdString(client->runtime()))
                    .arg(assemblies ? static_cast<int>(assemblies->size()) : 0)};
    }
    if (change.kind == Change::Kind::Fly) {
        const mmod::Address pawn = reader_ ? reader_->player_pawn() : 0;
        if (!pawn) return {"There's no player right now.", true};
        std::string error;
        const auto pe = mmod::unreal::find_process_event(*reader_, *process_, &error);
        if (!pe) return {QString::fromStdString(error), true};
        auto helper = mmod::HelperConnection::load(*process_, mmod::ModuleMap(process_->modules()), mmod::default_helper_path(), &error);
        if (!helper) return {"MMOD's helper couldn't go into the game: " + QString::fromStdString(error), true};
        const auto before = mmod::unreal::move_state(*reader_, *process_, *helper, *pe, pawn, &error);
        if (!before) return {QString::fromStdString(error), true};
        const mmod::unreal::MoveState want{change.enable, change.arguments.value(0) != QLatin1String("1")};
        if (!mmod::unreal::set_move_state(*reader_, *process_, *helper, *pe, pawn, want, &error)) {
            return {"It didn't work: " + QString::fromStdString(error), true};
        }
        UndoEntry entry;
        entry.label = QStringLiteral("player: %1").arg(change.valueText);
        entry.moveBack = *before;
        undo_.push_back(entry);
        return {QStringLiteral("Approved and done: the player can %1 now (undo puts it back).").arg(change.valueText)};
    }
    if (change.kind == Change::Kind::Spawn) {
        if (!reader_) return {"This isn't an Unreal Engine game MMOD can read.", true};
        std::string error;
        const auto pe = mmod::unreal::find_process_event(*reader_, *process_, &error);
        if (!pe) return {QString::fromStdString(error), true};
        auto helper = mmod::HelperConnection::load(*process_, mmod::ModuleMap(process_->modules()), mmod::default_helper_path(), &error);
        if (!helper) return {"MMOD's helper couldn't go into the game: " + QString::fromStdString(error), true};
        const auto front = mmod::unreal::in_front_of_player(*reader_, *process_, *helper, *pe, change.valueText.toDouble() * 100.0, &error);
        const auto actor = front ? mmod::unreal::spawn_actor(*reader_, *process_, *helper, *pe, change.target.toStdString(), front->first,
                                                            front->second, &error)
                                 : std::nullopt;
        if (!actor) return {"Nothing was placed: " + QString::fromStdString(error), true};
        UndoEntry entry;
        entry.label = QStringLiteral("spawn %1").arg(change.target);
        entry.spawned = *actor;
        undo_.push_back(entry);
        return {QStringLiteral("Approved and done: a %1 is in the world at %2 (object %3; undo takes it out).")
                    .arg(change.target, QString::fromStdString(front->first.text()), formatAddress(*actor))};
    }
    if (change.kind == Change::Kind::Teleport) {
        if (!reader_) return {"This isn't an Unreal Engine game MMOD can read.", true};
        const mmod::Address pawn = reader_->player_pawn();
        if (!pawn) return {"There's no player right now.", true};
        std::string error;
        const auto pe = mmod::unreal::find_process_event(*reader_, *process_, &error);
        if (!pe) return {QString::fromStdString(error), true};
        auto helper = mmod::HelperConnection::load(*process_, mmod::ModuleMap(process_->modules()), mmod::default_helper_path(), &error);
        if (!helper) return {"MMOD's helper couldn't go into the game: " + QString::fromStdString(error), true};
        const auto before = mmod::unreal::actor_location(*reader_, *process_, *helper, *pe, pawn, &error);
        if (!before) return {QString::fromStdString(error), true};
        if (change.target == QLatin1String("where")) return {QStringLiteral("The player is at %1.").arg(QString::fromStdString(before->text()))};
        mmod::unreal::Position to;
        if (std::sscanf(change.valueText.toStdString().c_str(), "%lf,%lf,%lf", &to.x, &to.y, &to.z) != 3) return {"Bad position.", true};
        if (change.target == QLatin1String("by")) {
            to.x += before->x;
            to.y += before->y;
            to.z += before->z;
        }
        if (!mmod::unreal::set_actor_location(*reader_, *process_, *helper, *pe, pawn, to, &error)) {
            return {"The player wasn't moved: " + QString::fromStdString(error), true};
        }
        UndoEntry entry;
        entry.label = QStringLiteral("teleport to %1").arg(change.valueText);
        entry.teleportBack = *before;
        undo_.push_back(entry);
        const auto after = mmod::unreal::actor_location(*reader_, *process_, *helper, *pe, pawn, &error);
        return {QStringLiteral("Approved and done: the player is at %1 (was %2; undo moves it back).")
                    .arg(after ? QString::fromStdString(after->text()) : change.valueText, QString::fromStdString(before->text()))};
    }
    if (change.kind == Change::Kind::UnrealCall) {
        if (!reader_) return {"This isn't an Unreal Engine game MMOD can read.", true};
        QString why;
        const auto object = unrealObject(change.on, &why);
        if (!object) return {why, true};
        std::string error;
        const auto pe = mmod::unreal::find_process_event(*reader_, *process_, &error);
        if (!pe) return {QString::fromStdString(error), true};
        const auto fn = mmod::unreal::function_named(*reader_, *process_, *pe, *object, change.target.toStdString());
        if (!fn) return {"The function isn't there any more.", true};
        auto helper = mmod::HelperConnection::load(*process_, mmod::ModuleMap(process_->modules()), mmod::default_helper_path(), &error);
        if (!helper) return {"MMOD's helper couldn't go into the game: " + QString::fromStdString(error), true};
        std::vector<std::string> args;
        for (const auto& a : change.arguments) args.push_back(a.toStdString());
        const auto result = mmod::unreal::call_function(*reader_, *process_, *helper, *pe, *object, *fn, args, &error);
        if (!result) return {"The call didn't work: " + QString::fromStdString(error), true};
        return {QStringLiteral("Approved and done: %1 ran%2 (undo can't take it back).")
                    .arg(change.target, result->empty() ? QString() : QStringLiteral(" and gave back %1").arg(QString::fromStdString(*result)))};
    }
    if (change.kind == Change::Kind::Trainer) {
        std::string error;
        const auto spec = mmod::trainer::read_spec(
            std::vector<std::uint8_t>(reinterpret_cast<const std::uint8_t*>(change.bytes.constData()),
                                      reinterpret_cast<const std::uint8_t*>(change.bytes.constData()) + change.bytes.size()),
            &error);
        if (!spec) return {"The trainer's cheats couldn't be read back: " + QString::fromStdString(error), true};
        const QString runtime = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("MMOD-Trainer.exe"));
        if (!QFileInfo::exists(runtime)) return {"MMOD-Trainer.exe isn't next to MMOD (expected at " + runtime + ").", true};
        if (QFileInfo::exists(change.target)) return {change.target + " is already there; give another path.", true};
        if (!mmod::trainer::make_trainer(runtime.toStdWString(), *spec, change.target.toStdWString(), &error)) {
            return {"The trainer couldn't be written: " + QString::fromStdString(error), true};
        }
        return {QStringLiteral("Approved and done: wrote %1 with %2 cheat(s): %3. Run it next to the game (undo can't take it "
                               "back; delete the file to remove it).")
                    .arg(change.target)
                    .arg(spec->cheats.size())
                    .arg(change.valueText)};
    }
    if (change.kind == Change::Kind::Console || change.kind == Change::Kind::ConsoleUnlock) {
        if (!reader_) return {"This isn't an Unreal Engine game MMOD can read.", true};
        std::string error;
        const auto pe = mmod::unreal::find_process_event(*reader_, *process_, &error);
        if (!pe) return {QString::fromStdString(error), true};
        auto helper = mmod::HelperConnection::load(*process_, mmod::ModuleMap(process_->modules()), mmod::default_helper_path(), &error);
        if (!helper) return {"MMOD's helper couldn't go into the game: " + QString::fromStdString(error), true};
        if (change.kind == Change::Kind::Console) {
            if (!mmod::unreal::run_console_command(*reader_, *process_, *helper, *pe, change.target.toStdString(), &error)) {
                return {"The command didn't run: " + QString::fromStdString(error), true};
            }
            return {QStringLiteral("Approved and done: ran \"%1\" in the game's console (undo can't take it back).").arg(change.target)};
        }
        const auto done = mmod::unreal::unlock_console(*reader_, *process_, *helper, *pe, &error);
        if (!done) return {"The console couldn't be made: " + QString::fromStdString(error), true};
        return {QStringLiteral("Approved and done: ") + QString::fromStdString(*done)};
    }
    if (change.kind == Change::Kind::UnitySpawn) {
        const auto client = MonoLink::instance().client(process_->pid());
        if (!client) return {"Not connected to the game's C# code any more: call mono_connect again.", true};
        std::string error;
        std::int32_t id = change.sceneId;
        if (!change.on.isEmpty()) {  // a Resources path: loaded first
            const auto prefab = client->scene_load(change.on.toStdString(), &error);
            if (!prefab) return {"Nothing was placed: " + QString::fromStdString(error), true};
            id = prefab->id;
        }
        const auto copy = client->scene_spawn(id, change.valueText.toDouble(), &error);
        if (!copy) return {"Nothing was placed: " + QString::fromStdString(error), true};
        UndoEntry entry;
        entry.label = QStringLiteral("spawn %1").arg(change.target);
        entry.unitySpawned = copy->id;
        undo_.push_back(entry);
        return {QStringLiteral("Approved and done: a copy of %1 is at %2 (ID %3; undo takes it out).")
                    .arg(change.target, QString::fromStdString(copy->position))
                    .arg(copy->id)};
    }
    if (change.kind == Change::Kind::Scene) {
        const auto client = MonoLink::instance().client(process_->pid());
        if (!client) return {"Not connected to the game's C# code any more: call mono_connect again.", true};
        std::string error;
        const auto old = client->scene_set(change.sceneId, change.sceneField.toStdString(), change.valueText.toStdString(), &error);
        if (!old) return {"The change didn't work: " + QString::fromStdString(error), true};
        UndoEntry entry;
        entry.label = QStringLiteral("%1's %2").arg(change.target, change.sceneField);
        entry.sceneId = change.sceneId;
        entry.sceneField = change.sceneField;
        entry.previousText = QString::fromStdString(*old);
        undo_.push_back(entry);
        return {QStringLiteral("Approved and done: %1's %2 is %3 (it was %4; undo puts it back).")
                    .arg(change.target, change.sceneField, change.valueText, entry.previousText)};
    }
    if (change.kind == Change::Kind::Call) {
        const auto client = MonoLink::instance().client(process_->pid());
        if (!client) return {"Not connected to the game's C# code any more: call mono_connect again.", true};
        std::vector<std::string> args;
        for (const QString& a : change.arguments) args.push_back(a.toStdString());
        auto run = [&](const QString& method, const std::vector<std::string>& a, std::string* error, std::string* object,
                       std::string* value) {
            return change.on.isEmpty() ? client->call(method.toStdString(), a, error, object, value)
                                       : client->call_on(*process_, change.on.toStdString(), method.toStdString(), a, error,
                                                         object, value);
        };
        // A setter (set_X, SetX) with a getter to match: the value now is read first, for undo.
        const CallPair pair = callPair(*client, change.target, change.arguments);
        std::optional<QString> old;
        if (!pair.getter.isEmpty()) {
            std::vector<std::string> getterArgs(args.begin(), args.end() - 1);
            std::string why, object, value;
            if (const auto now = run(pair.getter, getterArgs, &why, &object, &value)) {
                if (!value.empty()) old = QString::fromStdString(value);          // a number or struct of numbers
                else if (!object.empty()) old = QString::fromStdString(object);   // an object
                else if (pair.valueType == "string" || *now == "null") old = QString::fromStdString(*now);
            }
        }
        std::string error;
        std::string object;
        std::string value;
        auto result = run(change.target, args, &error, &object, &value);
        if (!result) return {"The call didn't work: " + QString::fromStdString(error), true};
        if (!object.empty()) *result += " (" + object + ")";  // to call on or pass next
        QString after = QStringLiteral("undo can't take it back");
        if (pair.getterOnly) after = QStringLiteral("named like a getter, so there should be nothing to undo");
        if (old) {
            UndoEntry entry;
            entry.label = change.target;
            entry.callMethod = change.target;
            entry.callOn = change.on;
            entry.callArguments = change.arguments.mid(0, change.arguments.size() - 1);
            entry.callArguments << *old;
            undo_.push_back(entry);
            after = QStringLiteral("it was %1; undo sets that back").arg(*old);
        } else if (!pair.getter.isEmpty()) {
            after = QStringLiteral("undo can't take it back: %1 couldn't read the value before").arg(pair.getter);
        }
        return {result->empty()
                    ? QStringLiteral("Approved and done: %1 ran on the game's main thread (%2).").arg(change.target, after)
                    : QStringLiteral("Approved and done: %1 ran on the game's main thread and returned %2 (%3).")
                          .arg(change.target, QString::fromStdString(*result), after)};
    }
    if (change.kind == Change::Kind::Lua) {
        if (!lua_) return {"Lua scripting isn't available here.", true};
        const auto r = lua_->run(change.script, change.scriptName);
        const std::string owner = change.scriptName.toStdString();
        const auto places = lua_->engine().changedPlaces(owner);
        const bool active = lua_->engine().isActive(owner);
        const bool changes = lua_->engine().hasChanges(owner);
        if (r.ok || changes) {
            UndoEntry entry;
            entry.label = QStringLiteral("Lua script %1").arg(change.scriptName);
            entry.luaOwner = change.scriptName;
            undo_.push_back(entry);
        }
        QString text;
        if (r.ok) {
            text = QStringLiteral("Approved and done: the Lua script \"%1\" ran.").arg(change.scriptName);
        } else {
            text = QStringLiteral("The Lua script \"%1\" stopped with an error%2: %3.")
                       .arg(change.scriptName, r.line > 0 ? QStringLiteral(" at line %1").arg(r.line) : QString(),
                            QString::fromStdString(r.error));
        }
        if (active) {
            text += luaInWindow_ ? " Its timers or hotkeys keep running (it shows in MMOD's Scripts tab)."
                                 : " Its timers or hotkeys keep running in MMOD's background service until undo.";
        }
        if (places > 0) {
            text += QStringLiteral(" It changed %1 place(s) in memory; undo stops it and puts them back.").arg(places);
        } else if (changes) {
            text += " Undo stops it and puts back what it changed (Auto Assembler scripts, memory it allocated, the address list).";
        } else if (r.ok) {
            text += " Undo stops it.";
        } else {
            text += " It changed nothing.";
        }
        if (!r.output.empty()) {
            QStringList lines;
            for (std::size_t i = 0; i < r.output.size() && i < 100; ++i) lines << QString::fromStdString(r.output[i]);
            if (r.output.size() > 100) lines << QStringLiteral("... (%1 more lines)").arg(r.output.size() - 100);
            text += "\nOutput:\n" + lines.join('\n');
        }
        return {text, !r.ok};
    }
    if (change.kind == Change::Kind::Script) {
        if (!assembler_) return {"Not attached to a game.", true};
        const auto r = assembler_->run(change.script.toStdString(),
                                       change.enable ? mmod::ScriptSection::Enable : mmod::ScriptSection::Disable,
                                       change.scriptName.toStdString());
        if (!r.ok) return {"The script failed (nothing was changed): " + scriptError(r), true};
        UndoEntry entry;
        entry.label = change.scriptName;
        entry.script = change.script;
        entry.scriptName = change.scriptName;
        entry.scriptEnabled = change.enable;
        undo_.push_back(entry);
        QStringList done;
        for (const auto& l : r.log) done << QString::fromStdString(l);
        return {QStringLiteral("Approved and done: the %1 part of \"%2\" ran. %3 Undo runs the other part.")
                    .arg(change.enable ? "[ENABLE]" : "[DISABLE]", change.scriptName, done.join(' '))};
    }
    const auto at = mmod::resolve(*process_, modules_, change.path);
    if (!at) return {change.target + " can't be followed any more.", true};
    QByteArray previous(change.bytes.size(), '\0');
    process_->read(*at, previous.data(), static_cast<std::size_t>(previous.size()));
    QByteArray bytes = change.bytes;  // what gets written
    if (change.bitMask && !previous.isEmpty()) {
        // A true/false in some bits of its byte: only those bits change (the rest are other values).
        const bool on = !bytes.isEmpty() && bytes.at(0) != 0;
        bytes = QByteArray(1, static_cast<char>(mmod::set_bool_in_byte(static_cast<std::uint8_t>(previous.at(0)), change.bitMask, on)));
    }

    if (change.kind == Change::Kind::Freeze) {
        if (!addressList_) return {"The address list isn't available.", true};
        // Write first: the new entry reads its value when added, and freezing holds what it read.
        if (!process_->write(*at, bytes.constData(), static_cast<std::size_t>(bytes.size()))) {
            return {"Couldn't write to " + change.target + ".", true};
        }
        auto* model = addressList_;
        addressList_->addPath(change.path, change.type, change.bitMask ? 1 : bytes.size(),
                              change.description.isEmpty() ? change.target : change.description);
        const int row = model->rowCount() - 1;
        if (change.bitMask) model->setBitMask(row, change.bitMask);
        if (!model->setData(model->index(row, AddressListModel::FreezeColumn), Qt::Checked, Qt::CheckStateRole)) {
            return {"Couldn't freeze " + change.target + ".", true};
        }
        undo_.push_back({change.path, previous, true, change.target});
        undo_.back().bitMask = change.bitMask;
        return {QStringLiteral("Approved and done: %1 is frozen at %2 (address list row %3).")
                    .arg(change.target, change.valueText).arg(row + 1)};
    }
    const bool written = change.kind == Change::Kind::Patch
                             ? mmod::write_code(*process_, *at, bytes.constData(), static_cast<std::size_t>(bytes.size()))
                             : process_->write(*at, bytes.constData(), static_cast<std::size_t>(bytes.size()));
    if (!written) return {"The write to " + change.target + " failed.", true};
    undo_.push_back({change.path, previous, false, change.target});
    undo_.back().bitMask = change.bitMask;
    if (change.kind == Change::Kind::Patch) {
        return {QStringLiteral("Approved and done: the instruction at %1 (%2) is disabled. Undo restores it.")
                    .arg(change.target, change.currentText)};
    }
    return {QStringLiteral("Approved and done: %1 changed from %2 to %3.").arg(change.target, change.currentText, change.valueText)};
}

// ---- Unity (Mono) ---------------------------------------------------------------------------------

std::shared_ptr<mmod::mono::Client> Toolbox::mono(QString* error) const {
    if (!mmod::mono::supported(modules_)) {
        *error = "This isn't a Unity game (Mono or IL2CPP).";
        return nullptr;
    }
    auto client = MonoLink::instance().client(process_->pid());
    if (!client) {
        *error = frontend_ == Frontend::App || luaInWindow_
                     ? "Not connected to the game's C# code yet: call mono_connect first (the user approves it; they "
                       "can also press Connect in MMOD's Unity tab)."
                     : "Not connected to the game's C# code yet: call mono_connect first.";
        return nullptr;
    }
    return client;
}

ToolResult Toolbox::monoFindClasses(const QJsonObject& input) const {
    QString error;
    const auto client = mono(&error);
    if (!client) return {error, true};
    const QString query = input.value("query").toString().trimmed();
    QString assembly = input.value("assembly").toString().trimmed();
    if (assembly.isEmpty()) assembly = QStringLiteral("Assembly-CSharp");
    if (assembly == QLatin1String("*")) assembly.clear();
    const auto max = static_cast<std::size_t>(std::clamp(input.value("max_results").toInt(50), 1, 500));
    const auto found = client->search(query.toStdString(), max + 1, assembly.toStdString());
    if (found.empty()) {
        return {QStringLiteral("No classes matching '%1' in %2.").arg(query, assembly.isEmpty() ? "any assembly" : assembly)};
    }
    QStringList lines{QStringLiteral("Classes matching '%1':").arg(query)};
    for (std::size_t i = 0; i < found.size() && i < max; ++i) {
        lines << QStringLiteral("  %1  (%2)").arg(QString::fromStdString(found[i].second.full_name),
                                                  QString::fromStdString(found[i].first.name));
    }
    if (found.size() > max) lines << QStringLiteral("  ... more; narrow the query.");
    lines << "mono_describe a class to see its fields and methods.";
    return {lines.join('\n')};
}

namespace {

QString monoValueText(mmod::mono::Client& client, const mmod::Process& process, mmod::Address at,
                      const mmod::mono::Field& f) {
    using namespace mmod::mono;
    if (f.type_code == type_code::Boolean) {
        const auto v = process.read<std::uint8_t>(at);
        return v ? (*v ? "true" : "false") : "??";
    }
    if (const auto vt = value_type_of(f)) {
        std::vector<std::byte> bytes(static_cast<std::size_t>(vt->second));
        if (process.read(at, bytes.data(), bytes.size()) != bytes.size()) return "??";
        return QString::fromStdString(mmod::format_value(vt->first, bytes));
    }
    if (!client.holds_reference(f)) {
        if (f.type_code != type_code::ValueType && f.type_code != type_code::GenericInstance) return "";
        // A struct of numbers (a Color, Vector3, ...): its fields' values, "(r=1, g=0.5, b=0, a=1)".
        const auto inner = f.type_class ? client.describe(f.type_class) : std::nullopt;
        if (!inner) return "(struct)";
        QStringList parts;
        for (const auto& sf : inner->fields) {
            if (sf.is_static()) continue;
            if (parts.size() >= 16) return "(struct)";
            const mmod::Address fieldAt = at + sf.offset - object_header(process);
            if (sf.type_code == type_code::Boolean) {
                const auto v = process.read<std::uint8_t>(fieldAt);
                parts << QString::fromStdString(sf.name) + "=" + (v ? (*v ? "true" : "false") : "??");
                continue;
            }
            const auto vt = value_type_of(sf);
            if (!vt) return "(struct)";
            std::vector<std::byte> bytes(static_cast<std::size_t>(vt->second));
            if (process.read(fieldAt, bytes.data(), bytes.size()) != bytes.size()) return "(struct)";
            parts << QString::fromStdString(sf.name) + "=" + QString::fromStdString(mmod::format_value(vt->first, bytes));
        }
        if (parts.size() == 1 && parts.front().startsWith("value__=")) return parts.front().mid(8);  // an enum: its number
        return parts.isEmpty() ? "(struct)" : "(" + parts.join(", ") + ")";
    }
    {
        const auto object = process.read_pointer(at);
        if (!object) return "??";
        if (!*object) return "null";
        if (f.type_code == type_code::String) {
            const auto text = read_string(process, *object, 200);
            return text ? "\"" + QString::fromStdString(*text) + "\"" : "??";
        }
        return "-> object at " + formatAddress(*object);
    }
    return {};
}

bool matches(const QString& filter, const std::string& a, const std::string& b) {
    return filter.isEmpty() || QString::fromStdString(a).contains(filter, Qt::CaseInsensitive) ||
           QString::fromStdString(b).contains(filter, Qt::CaseInsensitive);
}

}  // namespace

ToolResult Toolbox::monoDescribe(const QJsonObject& input) const {
    QString error;
    const auto client = mono(&error);
    if (!client) return {error, true};
    const QString target = input.value("target").toString().trimmed();
    const QString filter = input.value("filter").toString().trimmed();
    const int max = std::clamp(input.value("max_fields").toInt(150), 1, 1000);
    if (target.isEmpty()) return {"Give a class name or a mono: path.", true};
    std::string why;
    QStringList lines;
    int shown = 0;
    int skipped = 0;
    const mmod::ModuleMap none;
    if (mmod::mono::is_path(target.toStdString())) {
        // The object (or struct) a path leads to.
        const std::string t = target.toStdString();
        std::optional<mmod::mono::ClassInfo> klass;
        std::optional<mmod::Address> base;  // where the object's fields are counted from
        bool inlineStruct = false;
        const QString body = QString::fromStdString(mmod::mono::path_body(t));
        const bool objectRoot = mmod::mono::is_object_path(t) && !body.contains('.');
        if (objectRoot) {
            const mmod::Address object = body.mid(7).toULongLong(nullptr, 16);
            klass = client->object_class(object, &why);
            if (!klass) return {QString::fromStdString(why), true};
            base = object;
        } else {
            const auto found = mmod::mono::resolve_path(*client, *process_, t, &why);
            if (!found) return {QString::fromStdString(why), true};
            const auto at = mmod::resolve(*process_, none, found->path);
            if (!at) return {target + " can't be followed right now (an object on the way is null).", true};
            const auto& f = found->field;
            const bool reference = client->holds_reference(f);
            if (!reference && (f.type_code == mmod::mono::type_code::ValueType ||
                               f.type_code == mmod::mono::type_code::GenericInstance)) {
                inlineStruct = true;
                base = *at;
                if (f.type_class) klass = client->describe(f.type_class);
            } else if (reference && f.type_code != mmod::mono::type_code::String) {
                const auto object = process_->read_pointer(*at);
                if (!object || !*object) return {target + " is null right now (no object there).", false};
                base = *object;
                klass = client->object_class(*object);
                if (!klass && f.type_class) klass = client->describe(f.type_class);
            } else {
                return {QStringLiteral("%1 is a %2: %3").arg(target, QString::fromStdString(f.type_name),
                                                             monoValueText(*client, *process_, *at, f))};
            }
            if (!klass) return {"MMOD couldn't tell what class " + target + " is.", true};
        }
        lines << QStringLiteral("%1: %2 at %3").arg(target, QString::fromStdString(klass->full_name), formatAddress(*base));
        if (!inlineStruct) {
            const auto state = client->unity_state(*process_, *base);
            if (state == mmod::mono::Client::UnityState::Destroyed) {
                lines << "  GONE: Unity has destroyed this object: these values are leftovers, and calls on it fail.";
            } else if (state == mmod::mono::Client::UnityState::MaybeStale) {
                lines << "  MAYBE STALE: Unity's side of this object doesn't lead back to it, so it's probably a leftover "
                         "copy in memory; check its values look sensible.";
            }
        }
        const QString prefix = objectRoot ? target : target;
        for (const auto& f : client->all_fields(*klass)) {
            if (f.is_static()) continue;
            if (!matches(filter, f.name, f.type_name)) continue;
            if (shown >= max) {
                ++skipped;
                continue;
            }
            const mmod::Address at = *base + f.offset - (inlineStruct ? mmod::mono::object_header(*process_) : 0);
            lines << QStringLiteral("  %1: %2 = %3   (%4.%1)")
                         .arg(QString::fromStdString(f.name), QString::fromStdString(f.type_name),
                              monoValueText(*client, *process_, at, f), prefix);
            ++shown;
        }
    } else {
        const auto klass = client->find(target.toStdString(), &why);
        if (!klass) return {QString::fromStdString(why), true};
        QString parents;
        mmod::Address parent = klass->parent;
        for (int depth = 0; parent && depth < 12; ++depth) {
            const auto p = client->describe(parent);
            if (!p) break;
            parents += " : " + QString::fromStdString(p->full_name);
            parent = p->parent;
        }
        lines << QStringLiteral("class %1%2 (%3%4)")
                     .arg(QString::fromStdString(klass->full_name), parents, QString::fromStdString(klass->assembly),
                          klass->value_type ? ", struct" : "");
        const bool scrambled = klass->obfuscated() || std::any_of(klass->fields.begin(), klass->fields.end(), [](const auto& f) {
                                   return f.raw_name != f.name;
                               });
        if (scrambled) {
            lines << "Obfuscated names (the game's own are gibberish) are shown as stand-ins such as Class_PJCZG692 or "
                     "float_SDM0EEAA: the same in every session, and usable in paths, Lua and other tools. They say "
                     "nothing about what a thing does; work that out from values, types and code, then give it a "
                     "name with rename_csharp.";
        }
        QStringList statics;
        QStringList fields;
        // Static fields of the class and of parents in the same assembly (the engine's classes'
        // statics, e.g. UnityEngine.Object's, would only be noise).
        std::set<std::string> ownStatics;
        for (mmod::mono::ClassInfo c = *klass;;) {
            for (const auto& f : c.fields) {
                if (f.is_static()) ownStatics.insert(f.name);
            }
            if (!c.parent) break;
            const auto p = client->describe(c.parent);
            if (!p || p->assembly != klass->assembly) break;
            c = *p;
        }
        int hiddenStatics = 0;
        for (const auto& f : client->all_fields(*klass)) {
            if (f.is_static() && !ownStatics.count(f.name)) {
                ++hiddenStatics;
                continue;
            }
            if (!matches(filter, f.name, f.type_name)) continue;
            if (shown >= max) {
                ++skipped;
                continue;
            }
            ++shown;
            if (f.is_static()) {
                QString value;
                const QString path = QString::fromStdString(client->prefix() + klass->full_name) + "." + QString::fromStdString(f.name);
                if (f.is_const()) {
                    value = "(constant)";
                } else if (f.is_thread_static()) {
                    value = "(thread-static)";
                } else if (const auto found = mmod::mono::resolve_path(*client, *process_, path.toStdString())) {
                    if (const auto at = mmod::resolve(*process_, none, found->path)) value = monoValueText(*client, *process_, *at, f);
                }
                statics << QStringLiteral("  %1: %2 = %3   (%4)").arg(QString::fromStdString(f.name),
                                                                     QString::fromStdString(f.type_name), value, path);
            } else {
                fields << QStringLiteral("  %1: %2  (+0x%3)").arg(QString::fromStdString(f.name),
                                                                 QString::fromStdString(f.type_name))
                              .arg(f.offset, 0, 16);
            }
        }
        if (!statics.isEmpty()) lines << "Static fields (paths start here):" << statics;
        if (hiddenStatics) lines << QStringLiteral("  (%1 static fields inherited from engine classes not shown)").arg(hiddenStatics);
        if (!fields.isEmpty()) lines << "Fields (per object; mono_find_objects lists the objects):" << fields;
        QStringList methods;
        for (const auto& m : klass->methods) {
            if (!matches(filter, m.name, m.return_type)) continue;
            methods << QStringLiteral("  %1%2(%3) -> %4").arg(m.is_static() ? "static " : "", QString::fromStdString(m.name),
                                                             QString::fromStdString(m.signature),
                                                             QString::fromStdString(m.return_type));
        }
        if (!methods.isEmpty()) lines << "Methods (mono_method gives their code's address):" << methods;
        shown += static_cast<int>(methods.size());
    }
    if (skipped) lines << QStringLiteral("  ... %1 more (use filter or max_fields).").arg(skipped);
    if (shown == 0 && !filter.isEmpty()) lines << QStringLiteral("  (nothing matches '%1')").arg(filter);
    return {lines.join('\n')};
}

ToolResult Toolbox::monoFindObjects(const QJsonObject& input) const {
    QString error;
    const auto client = mono(&error);
    if (!client) return {error, true};
    std::string why;
    const auto klass = client->find(input.value("class").toString().toStdString(), &why);
    if (!klass) return {QString::fromStdString(why), true};
    if (klass->value_type) return {klass->full_name.c_str() + QString(" is a struct: structs live inside other objects."), true};
    const auto max = static_cast<std::size_t>(std::clamp(input.value("max_results").toInt(20), 1, 200));
    const auto fields = client->all_fields(*klass);
    const auto objects = mmod::mono::find_instances(*process_, *klass, max + 1, &fields);
    if (objects.empty()) return {QStringLiteral("No %1 objects in the game right now.").arg(QString::fromStdString(klass->full_name))};
    QStringList lines{QStringLiteral("%1 object(s) of %2:").arg(objects.size() > max ? QStringLiteral("%1+").arg(max) : QString::number(objects.size()),
                                                                  QString::fromStdString(klass->full_name))};
    // Components (MonoBehaviours): the game object each is on tells them apart.
    const bool component = std::any_of(fields.begin(), fields.end(), [](const auto& f) { return f.name == "m_CachedPtr"; });
    std::vector<mmod::Address> shown(objects.begin(), objects.begin() + static_cast<std::ptrdiff_t>(std::min(objects.size(), max)));
    // Unity objects that are gone (destroyed, or a stale copy the garbage collector hasn't
    // cleared yet) are still found in memory: they're marked, and listed after the live ones.
    using State = mmod::mono::Client::UnityState;
    std::vector<State> alive;
    for (const auto o : shown) alive.push_back(client->unity_state(*process_, o));
    auto rank = [&](std::size_t i) { return alive[i] == State::Destroyed || alive[i] == State::NotAnObject ? 2 : alive[i] == State::MaybeStale ? 1 : 0; };
    std::vector<std::size_t> order(shown.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return rank(a) < rank(b); });
    const auto onObjects = component ? client->game_object_names(*process_, shown) : std::vector<std::string>(shown.size());
    int gone = 0;
    for (const std::size_t i : order) {
        QString note = onObjects[i].empty() ? QString() : QStringLiteral("  (on game object \"%1\")").arg(QString::fromStdString(onObjects[i]));
        if (alive[i] == State::Destroyed || alive[i] == State::NotAnObject) {
            note += QStringLiteral("  GONE: Unity destroyed it; its values are leftovers and calls on it fail");
            ++gone;
        } else if (alive[i] == State::MaybeStale) {
            note += QStringLiteral("  MAYBE STALE: probably a leftover copy in memory (Unity's side doesn't lead back to it)");
            ++gone;
        }
        lines << QStringLiteral("  %1object:%2%3")
                     .arg(QString::fromStdString(client->prefix()), QString::number(shown[i], 16).toUpper(), note);
    }
    if (gone) lines << QStringLiteral("%1 of these are gone or probably leftovers; prefer the others.").arg(gone);
    if (std::all_of(alive.begin(), alive.end(), [](State a) { return a == State::NotUnity; })) {
        lines << "Found by searching memory: an object the game let go of can show until the garbage collector clears it, "
                 "so check values look sensible.";
    }
    lines << "mono_describe one to see its fields and values.";
    return {lines.join('\n')};
}

ToolResult Toolbox::csharpSourceTool(const QJsonObject& input) const {
    QString error;
    const auto client = mono(&error);
    if (!client) return {error, true};
    const QString className = input.value("class").toString().trimmed();
    const QString method = input.value("method").toString().trimmed();
    const auto source = csharpSourceInGame(*client, className, method, &error);
    if (!source) return {error, true};
    QStringList lines = source->split('\n');
    const int max = std::clamp(input.value("max_lines").toInt(400), 10, 5000);
    const int total = static_cast<int>(lines.size());
    if (total > max) {
        lines = lines.mid(0, max);
        lines << QStringLiteral("// ... %1 more lines (raise max_lines, or ask for one method)").arg(total - max);
    }
    return {QStringLiteral("C# source of %1:\n").arg(method.isEmpty() ? className : className + "." + method) + lines.join('\n')};
}

ToolResult Toolbox::monoMethod(const QJsonObject& input) const {
    QString error;
    const auto client = mono(&error);
    if (!client) return {error, true};
    const QString text = input.value("method").toString().trimmed();
    std::string why;
    const auto at = client->method_address(text.toStdString(), &why);
    if (!at) return {QString::fromStdString(why), true};
    const QString name = mmod::mono::is_path(text.toStdString()) ? QString::fromStdString(mmod::mono::path_body(text.toStdString())) : text;
    return {QStringLiteral("%1 is compiled at %2. In Auto Assembler scripts it can be written as \"%3%1\".")
                .arg(name, formatAddress(*at), QString::fromStdString(client->prefix()))};
}

const mmod::godot::Reader* Toolbox::godot(QString* error) const {
    if (godot_) return godot_.get();
    if (!process_) {
        if (error) *error = "Not attached to a game.";
        return nullptr;
    }
    if (godotChecked_ == 0) godotChecked_ = mmod::godot::is_godot(*process_, modules_) ? 1 : 2;
    if (godotChecked_ == 2) {
        if (error) *error = "This isn't a Godot game, so godot: paths and the godot_ tools don't work here.";
        return nullptr;
    }
    std::string why;
    godot_ = mmod::godot::Reader::attach(*process_, mmod::ModuleMap(process_->modules()), &why);  // tried again next time if it fails (loading)
    if (!godot_ && error) *error = QString::fromStdString(why);
    return godot_.get();
}

ToolResult Toolbox::godotTree(const QJsonObject& input) const {
    QString error;
    const auto* g = godot(&error);
    if (!g) return {error, true};
    QString start = input.value("path").toString().trimmed();
    if (mmod::godot::is_path(start.toStdString())) start = start.mid(6);
    const mmod::Address from = start.isEmpty() ? g->root() : g->find_node(start.toStdString());
    if (!from) return {"There's no node " + start + " in the scene tree.", true};
    const int depth = std::clamp(input.value("depth").toInt(2), 1, 8);
    const QString filter = input.value("filter").toString().trimmed();
    QStringList lines;
    auto line = [&](mmod::Address node, int level) {
        const auto vars = g->variables(node);
        lines << QStringLiteral("%1%2 (%3)%4")
                     .arg(QString(level * 2, ' '), QString::fromStdString(g->node_name(node)),
                          QString::fromStdString(g->class_name(node)),
                          vars.empty() ? QString() : QStringLiteral(", script with %1 variable(s)").arg(vars.size()));
    };
    constexpr int kMax = 400;
    if (!filter.isEmpty()) {
        const auto found = g->find_nodes(filter.toStdString(), kMax);
        for (const auto node : found) {
            const QString path = QString::fromStdString(g->node_path(node));
            if (!start.isEmpty() && !path.startsWith(QString::fromStdString(g->node_path(from)))) continue;
            const auto vars = g->variables(node);
            lines << QStringLiteral("godot:%1 (%2)%3")
                         .arg(path, QString::fromStdString(g->class_name(node)),
                              vars.empty() ? QString() : QStringLiteral(", script with %1 variable(s)").arg(vars.size()));
        }
        if (lines.isEmpty()) return {"No nodes called anything like " + filter + "."};
        return {QStringLiteral("%1 node(s) matching '%2':\n").arg(lines.size()).arg(filter) + lines.join('\n')};
    }
    std::function<void(mmod::Address, int)> walk = [&](mmod::Address node, int level) {
        if (lines.size() >= kMax) return;
        line(node, level);
        if (level >= depth) {
            if (const auto n = g->children(node).size(); n > 0) lines.last() += QStringLiteral(" [%1 children]").arg(n);
            return;
        }
        for (const auto child : g->children(node)) walk(child, level + 1);
    };
    walk(from, 0);
    if (lines.size() >= kMax) lines << "(more not shown: give a path or a filter)";
    return {QStringLiteral("%1 scene tree from %2 (godot_describe a node for its variables):\n")
                .arg(QString::fromStdString(g->engine_name()), start.isEmpty() ? QStringLiteral("the root") : start) +
            lines.join('\n')};
}

ToolResult Toolbox::godotDescribe(const QJsonObject& input) const {
    QString error;
    const auto* g = godot(&error);
    if (!g) return {error, true};
    QString path = input.value("path").toString().trimmed();
    if (mmod::godot::is_path(path.toStdString())) path = path.mid(6);
    const mmod::Address node = g->find_node(path.toStdString());
    if (!node) return {"There's no node " + path + " in the scene tree (godot_tree shows it).", true};
    const QString full = QString::fromStdString(g->node_path(node));
    QStringList lines{QStringLiteral("%1 (%2)").arg(full.isEmpty() ? QStringLiteral("root") : full,
                                                    QString::fromStdString(g->class_name(node)))};
    if (const auto parent = g->parent(node)) {
        lines << QStringLiteral("Parent: %1").arg(QString::fromStdString(g->node_path(parent)).isEmpty() ? QStringLiteral("root")
                                                                                                         : QString::fromStdString(g->node_path(parent)));
    }
    QStringList kids;
    for (const auto child : g->children(node)) kids << QString::fromStdString(g->node_name(child));
    if (!kids.isEmpty()) lines << QStringLiteral("Children (%1): %2").arg(kids.size()).arg(kids.mid(0, 40).join(", ") + (kids.size() > 40 ? ", ..." : ""));
    const auto vars = g->variables(node);
    if (vars.empty()) {
        lines << "No GDScript variables (no script, or not a GDScript).";
    } else {
        lines << QStringLiteral("Script variables (%1):").arg(vars.size());
        for (const auto& v : vars) {
            const bool number = v.type == mmod::godot::Bool || v.type == mmod::godot::Int || v.type == mmod::godot::Float;
            lines << QStringLiteral("  %1: %2 = %3%4")
                         .arg(QString::fromStdString(v.name), QString::fromStdString(mmod::godot::variant_type_name(v.type)),
                              QString::fromStdString(g->format_variant(v.variant)),
                              number ? QStringLiteral("   (godot:%1.%2)").arg(full, QString::fromStdString(v.name)) : QString());
        }
    }
    return {lines.join('\n')};
}

ToolResult Toolbox::renameCSharp(const QJsonObject& input) const {
    QString error;
    const auto client = mono(&error);
    if (!client) return {error, true};
    const auto done = CSharpNames::instance().rename(*client, input.value("target").toString(), input.value("name").toString(), &error);
    if (!done) return {error, true};
    return {*done};
}

ToolResult Toolbox::suggestCSharpNames(const QJsonObject& input) const {
    QString error;
    const auto client = mono(&error);
    if (!client) return {error, true};
    std::string why;
    const auto klass = client->find(input.value("class").toString().toStdString(), &why);
    if (!klass) return {QString::fromStdString(why), true};
    const auto list = mmod::mono::suggest_names(*client, *klass, true, process_);
    if (list.empty()) {
        return {QStringLiteral("No suggestions for %1: no clues found (or nothing in it is obfuscated). Work it out from its "
                               "values and code (mono_describe, decompile), then rename_csharp.")
                    .arg(QString::fromStdString(klass->full_name))};
    }
    QStringList lines{QStringLiteral("Suggestions for %1 (nothing renamed; use rename_csharp for the ones that fit):")
                          .arg(QString::fromStdString(klass->full_name))};
    for (const auto& s : list) {
        lines << QStringLiteral("  %1 -> %2   (target %3; %4)")
                     .arg(QString::fromStdString(s.current), QString::fromStdString(s.name), QString::fromStdString(s.target),
                          QString::fromStdString(s.why));
    }
    return {lines.join('\n')};
}

std::optional<mmod::Address> Toolbox::unrealObject(const QString& text, QString* error) const {
    const auto at = resolveAddress(text, error);
    if (!at || !reader_) return at;
    if (reader_->is_object(*at)) return at;
    // A field holding an object (player.PlayerInventory): the object it holds.
    const auto held = process_->read<mmod::Address>(*at);
    if (held && *held && reader_->is_object(*held)) return held;
    *error = text + " isn't an object.";
    return std::nullopt;
}

ToolResult Toolbox::unrealFunctions(const QJsonObject& input) {
    if (!reader_ || !process_) return {"This isn't an Unreal Engine game MMOD can read.", true};
    QString why;
    const auto object = unrealObject(input.value("target").toString(), &why);
    if (!object) return {why, true};
    std::string error;
    const auto pe = mmod::unreal::find_process_event(*reader_, *process_, &error);
    if (!pe) return {QString::fromStdString(error), true};
    const QString filter = input.value("filter").toString().trimmed();
    QStringList out;
    QString owner;
    int shown = 0;
    for (const auto& f : mmod::unreal::functions_of(*reader_, *process_, *pe, *object)) {
        if (!filter.isEmpty() && !QString::fromStdString(f.name).contains(filter, Qt::CaseInsensitive)) continue;
        if (++shown > 150) {
            out << QStringLiteral("... (more: use filter)");
            break;
        }
        if (QString::fromStdString(f.owner) != owner) {
            owner = QString::fromStdString(f.owner);
            out << owner + ":";
        }
        out << QStringLiteral("  %1%2").arg(f.is_static ? QStringLiteral("static ") : QString(), QString::fromStdString(f.signature()));
    }
    if (out.isEmpty()) return {filter.isEmpty() ? QStringLiteral("No functions.") : QStringLiteral("No functions match.")};
    return {out.join('\n')};
}

ToolResult Toolbox::unityScene(const QJsonObject& input) {
    const auto client = process_ ? MonoLink::instance().client(process_->pid()) : nullptr;
    if (!client) return {"Not connected to the game's C# code yet: call mono_connect first.", true};
    auto line = [](const mmod::mono::SceneNode& n) {
        return QStringLiteral("  %1  %2%3  children %4  position %5  scale %6")
            .arg(n.id)
            .arg(QString::fromStdString(n.name), n.active ? QString() : QStringLiteral(" (inactive)"))
            .arg(n.children)
            .arg(QString::fromStdString(n.position.empty() ? "?" : n.position),
                 QString::fromStdString(n.scale.empty() ? "?" : n.scale));
    };
    std::string error;
    QStringList out;
    if (!input.contains("object")) {
        int more = 0;
        const auto roots = client->scene_roots(&error, &more);
        if (!roots) return {QString::fromStdString(error), true};
        std::string scene = "\x01";
        for (const auto& n : *roots) {
            if (n.scene != scene) {
                scene = n.scene;
                out << QStringLiteral("Scene %1:").arg(QString::fromStdString(scene));
            }
            out << line(n);
        }
        if (more) out << QStringLiteral("  ...and %1 more").arg(more);
        if (out.isEmpty()) out << QStringLiteral("No scene objects are loaded.");
        return {out.join('\n')};
    }
    QString why;
    const auto found = sceneObjectId(*client, *process_, input.value("object"), &why);
    if (!found) return {why, true};
    const std::int32_t id = *found;
    const auto self = client->scene_object(id, &error);
    if (!self) return {QString::fromStdString(error), true};
    out << line(*self).trimmed();
    const auto children = client->scene_children(id, &error);
    if (!children) return {QString::fromStdString(error), true};
    if (!children->empty()) out << QStringLiteral("Children:");
    for (const auto& n : *children) out << line(n);
    if (const auto components = client->scene_components(id, &error); components && !components->empty()) {
        out << QStringLiteral("Components (mono_describe shows their fields):");
        for (const auto& [address, name] : *components) {
            out << QStringLiteral("  %1  %2object:%3").arg(QString::fromStdString(name), QString::fromStdString(client->prefix()))
                       .arg(address, 0, 16);
        }
    }
    return {out.join('\n')};
}

ToolResult Toolbox::unityMaterial(const QJsonObject& input) {
    const auto client = process_ ? MonoLink::instance().client(process_->pid()) : nullptr;
    if (!client) return {"Not connected to the game's C# code yet: call mono_connect first.", true};
    const QString target = input.value("target").toString().trimmed();
    const QString filter = input.value("filter").toString().trimmed();
    if (target.isEmpty()) return {"Give the target: a Renderer or a Material.", true};
    auto call = [&](const std::string& on, const char* method, const std::vector<std::string>& args = {},
                    std::string* object = nullptr, std::string* value = nullptr, std::string* why = nullptr) {
        std::string ignored;
        return client->call_on(*process_, on, method, args, why ? why : &ignored, object, value);
    };
    const std::string prefix = client->prefix();
    std::string on = target.toStdString();
    if (on.starts_with(prefix + "object:")) on = on.substr(prefix.size());  // the helper takes object:<hex>
    QStringList out;
    std::vector<std::string> materials;
    // A Renderer: its materials (an array: its length and items after the header), and its overrides.
    std::string array, whyRenderer;
    if (call(on, "UnityEngine.Renderer:get_sharedMaterials", {}, &array, nullptr, &whyRenderer) && array.starts_with("object:")) {
        const mmod::Address at = std::stoull(array.substr(7), nullptr, 16);
        const auto ptr = process_->pointer_size();
        const auto length = process_->read_pointer(at + 3 * ptr).value_or(0);
        for (mmod::Address i = 0; i < length && i < 8; ++i) {
            const mmod::Address m = process_->read_pointer(at + (4 + i) * ptr).value_or(0);
            if (m) materials.push_back("object:" + QString::number(m, 16).toUpper().toStdString());
        }
        out << QStringLiteral("Renderer %1: %2 material(s)").arg(target).arg(length);
        if (const auto block = call(on, "UnityEngine.Renderer:HasPropertyBlock"); block && QString::fromStdString(*block).compare("true", Qt::CaseInsensitive) == 0) {
            out << "WARNING: this renderer has override values (a MaterialPropertyBlock). They win over the material's "
                   "values below, and games often set them again every frame, so changing the material may not show. "
                   "Look in the game's code (csharp_source) for what calls SetPropertyBlock, and change what it sets.";
        } else if (block) {
            out << "No override values (MaterialPropertyBlock) on this renderer: the material's values are what's drawn.";
        }
    } else {
        std::string shader, whyMaterial;
        if (!call(on, "UnityEngine.Material:get_shader", {}, &shader, nullptr, &whyMaterial)) {
            return {QStringLiteral("%1 isn't a Renderer or Material MMOD can use: %2; %3")
                        .arg(target, QString::fromStdString(whyRenderer), QString::fromStdString(whyMaterial)),
                    true};
        }
        materials.push_back(on);  // as given: object:<hex>, a mono: path or a name all work with mono_call's on
    }
    if (materials.empty()) out << "It has no materials.";
    int shownTotal = 0;
    for (const std::string& material : materials) {
        std::string shader, why;
        const auto shaderText = call(material, "UnityEngine.Material:get_shader", {}, &shader, nullptr, &why);
        const auto name = call(material, "UnityEngine.Object:get_name");
        const QString where = QString::fromStdString(material.starts_with("object:") ? prefix + material : material);
        out << QStringLiteral("Material \"%1\" (on=%2), shader %3:")
                   .arg(QString::fromStdString(name.value_or("?")), where, QString::fromStdString(shaderText.value_or("?")));
        if (shader.empty()) {
            out << "  (its shader can't be read: " + QString::fromStdString(why) + ")";
            continue;
        }
        const auto count = call(shader, "UnityEngine.Shader:GetPropertyCount", {}, nullptr, nullptr, &why);
        if (!count) {
            out << "  This Unity can't list a shader's properties (Shader.GetPropertyCount came in Unity 2019.3). Read "
                   "one by name with mono_call UnityEngine.Material:GetColor(System.String) or GetFloat(System.String).";
            continue;
        }
        const int n = std::min(QString::fromStdString(*count).toInt(), 300);
        int shown = 0;
        for (int i = 0; i < n; ++i) {
            const std::vector<std::string> index{std::to_string(i)};
            const auto prop = call(shader, "UnityEngine.Shader:GetPropertyName(System.Int32)", index);
            if (!prop) continue;
            const QString propName = QString::fromStdString(*prop);
            if (!filter.isEmpty() && !propName.contains(filter, Qt::CaseInsensitive)) continue;
            const QString type = QString::fromStdString(call(shader, "UnityEngine.Shader:GetPropertyType(System.Int32)", index).value_or("?"));
            const char* getter = type == "Color"     ? "UnityEngine.Material:GetColor(System.String)"
                                 : type == "Vector"  ? "UnityEngine.Material:GetVector(System.String)"
                                 : type == "Texture" ? "UnityEngine.Material:GetTexture(System.String)"
                                 : type == "Int"     ? "UnityEngine.Material:GetInteger(System.String)"
                                                     : "UnityEngine.Material:GetFloat(System.String)";
            std::string object, value;
            auto got = call(material, getter, {*prop}, &object, &value);
            if (!got && type == "Int") got = call(material, "UnityEngine.Material:GetFloat(System.String)", {*prop}, &object, &value);
            QString shownValue = !value.empty() ? QString::fromStdString(value) : QString::fromStdString(got.value_or("?"));
            if (!object.empty()) shownValue += " (" + QString::fromStdString(prefix + object) + ")";
            out << QStringLiteral("  %1 (%2) = %3").arg(propName, type, shownValue);
            ++shown;
        }
        if (shown == 0) out << (filter.isEmpty() ? QStringLiteral("  (no properties)") : QStringLiteral("  (nothing matches '%1')").arg(filter));
        shownTotal += shown;
    }
    if (shownTotal) {
        out << "To change one: mono_call UnityEngine.Material:SetColor(System.String,UnityEngine.Color) (or SetFloat(System.String,"
               "System.Single), SetVector(System.String,UnityEngine.Vector4)) on=<the material> arguments='[\"_Color\",\"1,0,0,1\"]'; "
               "undo sets it back. A material shared by many objects changes on all of them.";
    }
    return {out.join('\n')};
}

QString Toolbox::undoLast() {
    if (undo_.empty() || !process_) return {};
    const UndoEntry entry = undo_.back();
    undo_.pop_back();
    if (entry.clockSpeed) {
        if (!clock_) return {};
        QString error;
        return clock_->setSpeed(*entry.clockSpeed, &error) ? entry.label : QString();
    }
    if (entry.moveBack) {
        const mmod::Address pawn = reader_ ? reader_->player_pawn() : 0;
        std::string error;
        const auto pe = pawn ? mmod::unreal::find_process_event(*reader_, *process_, &error) : std::nullopt;
        auto helper = pe ? mmod::HelperConnection::load(*process_, mmod::ModuleMap(process_->modules()), mmod::default_helper_path(), &error)
                         : nullptr;
        if (!helper || !mmod::unreal::set_move_state(*reader_, *process_, *helper, *pe, pawn, *entry.moveBack, &error)) return {};
        return entry.label;
    }
    if (entry.spawned) {
        std::string error;
        const auto pe = reader_ ? mmod::unreal::find_process_event(*reader_, *process_, &error) : std::nullopt;
        auto helper = pe ? mmod::HelperConnection::load(*process_, mmod::ModuleMap(process_->modules()), mmod::default_helper_path(), &error)
                         : nullptr;
        if (!helper || !mmod::unreal::remove_actor(*reader_, *process_, *helper, *pe, entry.spawned, &error)) return {};
        return entry.label;
    }
    if (entry.teleportBack) {
        const mmod::Address pawn = reader_ ? reader_->player_pawn() : 0;
        std::string error;
        const auto pe = pawn ? mmod::unreal::find_process_event(*reader_, *process_, &error) : std::nullopt;
        auto helper = pe ? mmod::HelperConnection::load(*process_, mmod::ModuleMap(process_->modules()), mmod::default_helper_path(), &error)
                         : nullptr;
        if (!helper || !mmod::unreal::set_actor_location(*reader_, *process_, *helper, *pe, pawn, *entry.teleportBack, &error)) return {};
        return entry.label;
    }
    if (entry.unitySpawned) {
        const auto client = MonoLink::instance().client(process_->pid());
        std::string error;
        if (!client || !client->scene_destroy(*entry.unitySpawned, &error)) return {};
        return entry.label;
    }
    if (entry.sceneId) {
        const auto client = MonoLink::instance().client(process_->pid());
        std::string error;
        if (!client || !client->scene_set(*entry.sceneId, entry.sceneField.toStdString(), entry.previousText.toStdString(), &error)) {
            return {};
        }
        return entry.label;
    }
    if (!entry.callMethod.isEmpty()) {
        const auto client = MonoLink::instance().client(process_->pid());
        if (!client) return {};
        std::vector<std::string> args;
        for (const QString& a : entry.callArguments) args.push_back(a.toStdString());
        std::string error;
        const auto done = entry.callOn.isEmpty()
                              ? client->call(entry.callMethod.toStdString(), args, &error)
                              : client->call_on(*process_, entry.callOn.toStdString(), entry.callMethod.toStdString(), args, &error);
        return done ? entry.label : QString();
    }
    if (!entry.luaOwner.isEmpty()) {
        if (!lua_) return {};
        lua_->undo(entry.luaOwner);
        return entry.label;
    }
    if (!entry.script.isEmpty()) {
        if (!assembler_) return {};
        const auto r = assembler_->run(entry.script.toStdString(),
                                       entry.scriptEnabled ? mmod::ScriptSection::Disable : mmod::ScriptSection::Enable,
                                       entry.scriptName.toStdString());
        return r.ok ? entry.label : QString();
    }
    if (entry.addedFrozenEntry && addressList_) {
        // Remove the frozen entry the AI added (the newest one with this path).
        auto* model = addressList_;
        for (int r = model->rowCount() - 1; r >= 0; --r) {
            if (model->entry(r).path() == entry.path && model->entry(r).frozen) {
                model->removeRows(r, 1);
                break;
            }
        }
    }
    if (const auto at = mmod::resolve(*process_, modules_, entry.path)) {
        if (entry.bitMask && !entry.previous.isEmpty()) {
            // Only the true/false's own bits back: the rest of the byte may have changed meanwhile.
            if (const auto byte = process_->read<std::uint8_t>(*at)) {
                const bool was = mmod::bool_in_byte(static_cast<std::uint8_t>(entry.previous.at(0)), entry.bitMask);
                process_->write(*at, mmod::set_bool_in_byte(*byte, entry.bitMask, was));
            }
        } else {
            process_->write(*at, entry.previous.constData(), static_cast<std::size_t>(entry.previous.size()));
        }
    }
    return entry.label;
}

}  // namespace mmod::app::ai
