#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <functional>
#include <memory>
#include <optional>
#include <variant>

#include <mmod/core/unreal_call.hpp>
#include <mmod/core/unreal_path.hpp>
#include <mmod/core/pointer.hpp>
#include <mmod/core/autoassembler.hpp>
#include <mmod/core/dissect.hpp>
#include <mmod/core/godot.hpp>
#include <mmod/core/mono.hpp>
#include <mmod/core/scanner.hpp>
#include <mmod/core/unreal.hpp>

namespace mmod::app {
class AddressListModel;
class GameClock;
class LuaRuntime;
}

namespace mmod::app::ai {

struct ToolCall {
    QString id;
    QString name;
    QJsonObject input;
};

struct ToolResult {
    QString content;
    bool isError = false;
};

// A change to the game the AI wants to make; shown to the user for approval first.
struct Change {
    // Patch: NOPs; Script: run an Auto Assembler script; Lua: run a Lua script; Helper: load MMOD's
    // in-game helper, check it answers, and remove it again.
    // Clock: the speedhack (the game's clocks through MMOD's helper). Mono: connect to a Unity
    // game's C# runtime (loads MMOD's helper). Call: run one of the game's static C# methods
    // (target: the method; arguments: one text each).
    // Scene: change a Unity object's active/position/scale (sceneId, sceneField; valueText new).
    // Console: run an Unreal console command (target); ConsoleUnlock: make the game's console.
    // UnrealCall: call an Unreal function (target) on an object (on) with arguments.
    // Teleport: move the Unreal player to valueText ("x,y,z"; it's at currentText).
    // PutBack: put a dump's (target) changed files (arguments) back into its game (currentText, or on
    // if given). Restore: put back the game's (target) own files that MMOD changed.
    enum class Kind { Write, Freeze, Patch, Script, Lua, Helper, Clock, Mono, Call, Scene, Console, ConsoleUnlock, UnrealCall,
                      Teleport, Fly, Trainer, PutBack, Restore, Mods, Spawn, UnitySpawn };
    double speed = 1.0;     // Clock: the new speed
    Kind kind = Kind::Write;
    mmod::PointerPath path;
    mmod::ValueType type = mmod::ValueType::Int32;
    QByteArray bytes;       // the new value
    QString target;         // as the AI named it, e.g. "player.PlayerInventory.CurrentHealth"
    QString valueText;      // the new value as text
    QString currentText;    // the value right now
    QString description;    // freeze: the address list label
    QString reason;         // why, in the AI's words
    QString script;         // Script/Lua: the text, its name, and whether to run [ENABLE] (else [DISABLE])
    QString scriptName;
    bool enable = true;
    QStringList arguments;  // Call
    QString on;             // Call: the object to call it on ("" for static methods); UnitySpawn: a Resources path
    std::int32_t sceneId = 0;  // Scene: the object's instance ID
    QString sceneField;        // Scene: "active", "position" or "scale"
    std::uint8_t bitMask = 0;  // Write/Freeze of a true/false in some bits of its byte (an Unreal bool)
    QString summary() const;
};

// MMOD's tools for the assistant: what they are (JSON schemas for the API) and running them.
// Reads are safe on a worker thread for the tools in runsInBackground(); everything else runs on
// the UI thread. Changes to the game go through prepare() -> user approval -> apply().
class Toolbox {
public:
    static QJsonArray definitions();
    static bool needsApproval(const QString& tool);     // write_value, freeze_value
    static bool runsInBackground(const QString& tool);  // slow, read-only: scans and object search

    void setProcess(mmod::Process* process, const mmod::ModuleMap& modules);
    // Use someone else's scanner (MMOD's Scanner tab), so scans show up there and can be
    // continued from either side. `busy` says why a scan can't start now (empty: it can).
    void shareScanner(std::shared_ptr<mmod::Scanner> scanner, std::function<QString()> busy);
    // Use the window's Auto Assembler (Scripts tab), so scripts and their memory are shared.
    void shareAssembler(std::shared_ptr<mmod::AutoAssembler> assembler) { assembler_ = std::move(assembler); }
    std::shared_ptr<mmod::AutoAssembler> assembler() const { return assembler_; }
    // The Lua engine scripts run in: the Scripts tab's (`shownInWindow`, so agents' scripts show up
    // there) or the background service's own.
    // The speedhack for the attached game (the window's, so the toolbar shows agents' changes).
    void shareClock(std::shared_ptr<GameClock> clock) { clock_ = std::move(clock); }
    void shareLua(std::shared_ptr<LuaRuntime> lua, bool shownInWindow = true) {
        lua_ = std::move(lua);
        luaInWindow_ = shownInWindow;
    }
    void setModules(const mmod::ModuleMap& modules) { modules_ = modules; }
    void setReader(std::shared_ptr<mmod::unreal::Reader> reader) { reader_ = std::move(reader); }
    void setAddressList(AddressListModel* model) { addressList_ = model; }
    // Who is using the tools, so messages give the right hints: the in-app assistant (attach in
    // the Processes tab, changes approved in the window) or a CLI/MCP agent (attach tool, changes
    // applied directly).
    enum class Frontend { App, Agent };
    void setFrontend(Frontend frontend) { frontend_ = frontend; }
    void setWritesAllowed(bool allowed) { writesAllowed_ = allowed; }
    bool writesAllowed() const { return writesAllowed_; }

    ToolResult run(const ToolCall& call);
    // Loads MMOD-Helper.dll into the game, checks it answers and removes it again (refused when
    // anti-cheat is running in the game). Shared by test_helper and the window's Tools menu.
    static ToolResult testHelper(const mmod::Process& process, const mmod::ModuleMap& modules);
    // Checks a write/freeze request. Returns an error result, or the change to show the user.
    std::variant<ToolResult, Change> prepare(const ToolCall& call);
    ToolResult apply(const Change& change);

    // Undo the AI's changes, newest first. Returns what was undone.
    int undoCount() const { return static_cast<int>(undo_.size()); }
    QString undoLast();

    void cancelScan() { scanProgress_.cancel = true; }

private:
    struct Target {
        mmod::PointerPath path;
        mmod::ValueType type = mmod::ValueType::Int32;
        int length = 4;
        QString label;
        QString source;  // a Mono path: kept with address list entries (found again after a restart)
        std::uint8_t bitMask = 0;  // a true/false in some bits of its byte (an Unreal bool); 0: the whole byte
    };
    struct UndoEntry {
        mmod::PointerPath path;
        QByteArray previous;
        bool addedFrozenEntry = false;
        QString label;
        QString script;      // a script run: undo runs its other section
        QString scriptName;
        bool scriptEnabled = false;
        QString luaOwner;    // a Lua script run: undo stops it and puts back what it wrote
        std::optional<double> clockSpeed;  // a speedhack change: undo sets this speed again
        std::optional<std::int32_t> sceneId;  // a scene change: undo sets sceneField back to previousText
        QString sceneField;
        QString previousText;
        std::optional<mmod::unreal::Position> teleportBack;  // a teleport: undo moves the player back here
        std::optional<mmod::unreal::MoveState> moveBack;     // fly / through walls: undo sets this again
        mmod::Address spawned = 0;                            // an actor placed with unreal_spawn: undo removes it
        std::optional<std::int32_t> unitySpawned;             // a copy placed with unity_spawn: undo takes it out
        std::uint8_t bitMask = 0;  // a true/false's bits: undo puts back only those
        QString callMethod;        // a setter run with mono_call: undo runs it again with the old value
        QString callOn;
        QStringList callArguments;
    };

    std::optional<Target> resolveTarget(const QJsonObject& input, QString* error) const;
    ToolResult pointerScan(const QJsonObject& input, bool rescan);
    ToolResult unityScene(const QJsonObject& input);
    ToolResult unityMaterial(const QJsonObject& input);
    ToolResult unrealFunctions(const QJsonObject& input);
    std::variant<ToolResult, Change> exportTrainer(const QJsonObject& input);
    std::vector<mmod::PointerPath> pointerResults_;  // the last pointer scan's chains (pointer_rescan narrows them)
    // Any address: an Unreal path (object or field of any type) or an address text.
    std::optional<mmod::Address> resolveAddress(const QString& text, QString* error) const;
    // An Unreal object by path: the object itself, or the one a field holds.
    std::optional<mmod::Address> unrealObject(const QString& text, QString* error) const;
    QString where(mmod::Address address) const;  // "0x... (Module.exe+0x...)"
    ToolResult readMemory(const QJsonObject& input) const;
    ToolResult disassembleAt(const QJsonObject& input) const;
    ToolResult watchAccess(const QJsonObject& input);
    ToolResult dissect(const QJsonObject& input) const;
    ToolResult watchChanges(const QJsonObject& input);
    ToolResult assembleCode(const QJsonObject& input) const;
    ToolResult checkScript(const QJsonObject& input) const;
    ToolResult injectionTemplate(const QJsonObject& input) const;
    ToolResult checkLua(const QJsonObject& input) const;
    // What `target` points at, with the layout to dissect it by (Unreal objects and structs:
    // the engine's; anything else: guessed). `size` limits guessed layouts.
    std::optional<std::pair<mmod::Address, mmod::StructDef>> dissectTarget(const QJsonObject& input, QString* error) const;
    QString fieldText(const mmod::StructField& field, const mmod::Snapshot& snap, mmod::Address base, bool live) const;
    QString readText(const Target& target) const;
    ToolResult getContext() const;
    ToolResult unrealChanges(const QJsonObject& input);
    std::vector<mmod::unreal::FieldValue> changesSnapshot_;  // unreal_changes: the last snapshot
public:
    // Diagnose this game: what MMOD can do in the attached game and, for what it can't, why (the
    // engine, its graphics, anti-cheat, the player's parts). Reads only.
    QString diagnose() const;
private:
    ToolResult findObjects(const QJsonObject& input) const;
    ToolResult describe(const QJsonObject& input) const;
    // Unity (Mono) games: the connection, or null with *error saying how to get one.
    std::shared_ptr<mmod::mono::Client> mono(QString* error) const;
    ToolResult decompileAt(const QJsonObject& input) const;
    ToolResult findReferences(const QJsonObject& input) const;
    ToolResult findStrings(const QJsonObject& input) const;
    ToolResult nameFunction(const QJsonObject& input) const;
    ToolResult setFunctionSignature(const QJsonObject& input) const;
    ToolResult monoFindClasses(const QJsonObject& input) const;
    ToolResult monoDescribe(const QJsonObject& input) const;
    ToolResult monoFindObjects(const QJsonObject& input) const;
    ToolResult monoMethod(const QJsonObject& input) const;
    ToolResult renameCSharp(const QJsonObject& input) const;
    ToolResult suggestCSharpNames(const QJsonObject& input) const;
    ToolResult csharpSourceTool(const QJsonObject& input) const;
    ToolResult dumpGameTool(const QJsonObject& input) const;
    ToolResult saveValuesTool(const QJsonObject& input) const;
    ToolResult unrealSaveUsmap(const QJsonObject& input) const;
    ToolResult monoOutlineClasses(const QJsonObject& input) const;
    ToolResult readValue(const QJsonObject& input) const;
    ToolResult scan(const QJsonObject& input, bool first);
    ToolResult scanResults(const QJsonObject& input) const;
    ToolResult addToAddressList(const QJsonObject& input);
    QString formatHits(std::size_t max) const;

    mmod::Process* process_ = nullptr;
    mmod::ModuleMap modules_;
    std::shared_ptr<mmod::unreal::Reader> reader_;
    // Godot games: found on first use (null and *error otherwise).
    const mmod::godot::Reader* godot(QString* error) const;
    mutable std::unique_ptr<mmod::godot::Reader> godot_;
    mutable int godotChecked_ = 0;  // 0: not looked, 1: a Godot game, 2: not one
    ToolResult godotTree(const QJsonObject& input) const;
    ToolResult godotDescribe(const QJsonObject& input) const;
    AddressListModel* addressList_ = nullptr;
    std::shared_ptr<mmod::Scanner> scanner_;
    std::shared_ptr<mmod::AutoAssembler> assembler_;
    std::shared_ptr<LuaRuntime> lua_;
    bool luaInWindow_ = true;
    std::shared_ptr<GameClock> clock_;
    std::function<QString()> scanBusy_;  // non-empty: why scans can't run right now
    mmod::ScanProgress scanProgress_;
    bool writesAllowed_ = true;
    Frontend frontend_ = Frontend::App;
    std::vector<UndoEntry> undo_;
};

}  // namespace mmod::app::ai
