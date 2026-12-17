#include "cheat_table.hpp"
#include "session.hpp"

#include "../lua_runtime.hpp"
#include "../game_clock.hpp"
#include "../decompile_panel.hpp"
#include "../function_notes.hpp"
#include "../user_types.hpp"
#include "../csharp_names.hpp"
#include "../mono_link.hpp"

#include <mmod/core/godot.hpp>

#include <windows.h>
#include <psapi.h>

#include <algorithm>

#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFutureWatcher>
#include <QScopeGuard>
#include <QtConcurrent/QtConcurrentRun>
#include <QFileInfo>
#include <QStringList>
#include <QTimer>

#include <system_error>

#include "../project_file.hpp"

namespace mmod::app::service {
namespace {

QJsonObject schema(const QJsonObject& properties, const QStringList& required = {}) {
    QJsonObject s{{"type", "object"}, {"properties", properties}};
    if (!required.isEmpty()) s["required"] = QJsonArray::fromStringList(required);
    return s;
}

QJsonObject tool(const QString& name, const QString& description, const QJsonObject& inputSchema) {
    return {{"name", name}, {"description", description}, {"input_schema", inputSchema}};
}

}  // namespace

QJsonArray Session::sessionToolDefinitions() {
    QJsonArray tools;
    tools.append(tool("attach",
                      "Attaches to a running game by process name (e.g. MyGame-Win64-Shipping.exe, or part of it "
                      "like MyGame) or PID, and checks whether it's an Unreal Engine (4.25+ or 5) or Unity game. Replaces any earlier "
                      "attachment. For single-player or offline play only.",
                      schema({{"target", QJsonObject{{"type", "string"}, {"description", "Process name (or part of it) or PID"}}}},
                             {"target"})));
    tools.append(tool("detach", "Detaches from the game. Frozen values stop being held.", schema({})));
    tools.append(tool("list_processes",
                      "Lists running programs (Windows components and services hidden unless include_system).",
                      schema({{"filter", QJsonObject{{"type", "string"}, {"description", "Only names containing this"}}},
                              {"include_system", QJsonObject{{"type", "boolean"}, {"description", "Also list Windows components and services"}}}})));
    tools.append(tool("undo", "Reverts the most recent write_value or freeze_value made by agents in this session.", schema({})));
    tools.append(tool("open_project",
                      "Loads an MMOD project file (.mmod) into the address list (as saved by MMOD's window or save_project), "
                      "or a Cheat Engine table (.ct): its values and pointers, and (in MMOD's window) its Auto Assembler "
                      "scripts, switched off. Nothing in a table runs on opening.",
                      schema({{"path", QJsonObject{{"type", "string"}, {"description", "Path to a .mmod or .ct file"}}}}, {"path"})));
    tools.append(tool("save_project", "Saves the address list to an MMOD project file (.mmod), which MMOD's window can open.",
                      schema({{"path", QJsonObject{{"type", "string"}, {"description", "Path to write, e.g. C:\\Mods\\game.mmod"}}}},
                             {"path"})));
    tools.append(tool("allow_writes",
                      "Turns changes to the game (write_value, freeze_value) on or off for agents. On by default.",
                      schema({{"allowed", QJsonObject{{"type", "boolean"}, {"description", "true to allow changes"}}}}, {"allowed"})));
    return tools;
}

QJsonArray Session::allToolDefinitions() {
    QJsonArray all = sessionToolDefinitions();
    for (const auto& t : ai::Toolbox::definitions()) all.append(t);
    return all;
}

bool Session::isReadOnly(const QString& tool) {
    static const QStringList readOnly{"list_processes", "get_context", "diagnose", "unreal_changes", "cheat_library", "unreal_find_objects", "unreal_describe",
                                      "read_value", "scan_results", "read_memory", "disassemble", "dissect",
                                      "watch_changes", "assemble", "check_script", "injection_template", "check_lua",
                                      "mono_find_classes", "mono_describe", "mono_find_objects", "mono_method", "unity_scene", "unity_material", "unreal_functions",
                                      "decompile", "find_references", "find_strings", "csharp_source", "file_functions", "file_decompile",
                                      "file_references", "file_strings", "file_search_code", "list_types", "mods_list", "save_values", "unreal_spawn_classes", "unity_prefabs",
                                      "pointer_scan", "pointer_rescan"};
    return readOnly.contains(tool);
}

bool Session::changesGame(const QString& tool) {
    return ai::Toolbox::needsApproval(tool) || tool == QLatin1String("undo");
}

Session::Session(QObject* parent) : QObject(parent), ownModel_(std::make_unique<AddressListModel>()) {
    model_ = ownModel_.get();
    toolbox_.setAddressList(model_);
    toolbox_.setFrontend(ai::Toolbox::Frontend::Agent);
    ownLua_ = std::make_shared<LuaRuntime>();
    ownLua_->setAddressList(model_);
    toolbox_.shareLua(ownLua_, false);
    ownClock_ = std::make_shared<GameClock>();
    toolbox_.shareClock(ownClock_);
    ownLua_->setGameClock(ownClock_);
    freezeTimer_ = new QTimer(this);
    freezeTimer_->setInterval(100);
    connect(freezeTimer_, &QTimer::timeout, model_, &AddressListModel::applyFreezes);
    aliveTimer_ = new QTimer(this);
    aliveTimer_->setInterval(1000);
    connect(aliveTimer_, &QTimer::timeout, this, &Session::checkAlive);
}

Session::Session(AddressListModel* model, SessionHost* host, QObject* parent)
    : QObject(parent), host_(host), model_(model) {
    // Hosted: the window freezes values and notices when the game exits; no timers here.
    toolbox_.setAddressList(model_);
    toolbox_.setFrontend(ai::Toolbox::Frontend::Agent);
}

Session::~Session() {
    if (!host_) detach();
}

void Session::setTarget(mmod::Process* process, const mmod::ModuleMap& modules) {
    process_ = process;
    modules_ = modules;
    toolbox_.setProcess(process, modules);
    if (ownLua_) ownLua_->setTarget(process, modules, toolbox_.assembler());
    if (ownClock_) ownClock_->setProcess(process);
    if (!process) {
        reader_.reset();
        toolbox_.setReader(nullptr);
    } else {
        lastProcessName_ = QString::fromStdWString(process->name());
    }
}

void Session::setModules(const mmod::ModuleMap& modules) {
    modules_ = modules;
    toolbox_.setModules(modules);
    if (ownLua_) ownLua_->setModules(modules);
}

void Session::setReader(std::shared_ptr<mmod::unreal::Reader> reader) {
    reader_ = std::move(reader);
    toolbox_.setReader(reader_);
    if (ownLua_) ownLua_->setReader(reader_);
}

bool Session::hasFrozenValues() const {
    for (const auto& e : model_->entries()) {
        if (e.frozen) return true;
    }
    return false;
}

QJsonObject Session::handle(const QJsonObject& request) {
    const QString name = request.value("tool").toString();
    if (busy_) {
        // Another agent command is still running (a scan or watch); one at a time.
        return {{"ok", true}, {"result", "MMOD is busy with another agent command (" + busyWith_ + "). Try again shortly."},
                {"is_error", true}};
    }
    busy_ = true;
    busyWith_ = name;
    const auto done = qScopeGuard([this] { busy_ = false; });
    const QJsonObject input = request.value("input").toObject();
    const QString client = request.value("client").toString(QStringLiteral("agent"));
    emit activityStarted(client, name, input);
    QElapsedTimer timer;
    timer.start();
    const ai::ToolResult result = call(name, input);
    emit activityFinished(Activity{QDateTime::currentDateTime(), client, name, input, result.content, result.isError,
                                   changesGame(name), timer.elapsed()});
    return {{"ok", true}, {"result", result.content}, {"is_error", result.isError}};
}

ai::ToolResult Session::call(const QString& name, const QJsonObject& input) {
    if (name == "attach") return attach(input);
    if (name == "detach") return detach();
    if (name == "list_processes") return listProcesses(input);
    if (name == "open_project") return openProject(input);
    if (name == "save_project") return saveProject(input);
    if (name == "allow_writes") {
        if (!input.value("allowed").isBool()) return {"Give allowed: true or false.", true};
        toolbox_.setWritesAllowed(input.value("allowed").toBool());
        return {toolbox_.writesAllowed() ? "Changes to the game are allowed." : "Changes to the game are switched off."};
    }
    if (name == "undo") {
        const QString what = toolbox_.undoLast();
        return what.isEmpty() ? ai::ToolResult{"Nothing to undo.", true} : ai::ToolResult{"Undid the change to " + what + "."};
    }

    bool known = false;
    for (const auto& t : ai::Toolbox::definitions()) known = known || t.toObject().value("name").toString() == name;
    if (!known) return {QStringLiteral("Unknown tool '%1'. `mmod-cli tools` lists them.").arg(name), true};

    model_->refresh();  // so get_context shows current values
    const ai::ToolCall toolCall{QStringLiteral("agent"), name, input};
    if (ai::Toolbox::needsApproval(name)) {
        // Agents' own permission prompts are the approval here; MMOD applies the change directly
        // (and, in the window, shows it in the Agent Activity panel).
        auto prepared = toolbox_.prepare(toolCall);
        if (auto* error = std::get_if<ai::ToolResult>(&prepared)) return *error;
        auto result = toolbox_.apply(std::get<ai::Change>(prepared));
        result.content.replace(QStringLiteral("Approved and done: "), QStringLiteral("Done: "));
        return result;
    }
    if (ai::Toolbox::runsInBackground(name)) {
        // Scans and watches take a while: run them off this thread and keep handling events, so
        // MMOD's window stays responsive (and keeps freezing values) meanwhile.
        auto future = QtConcurrent::run([this, toolCall] { return toolbox_.run(toolCall); });
        QFutureWatcher<ai::ToolResult> watcher;
        QEventLoop loop;
        connect(&watcher, &QFutureWatcher<ai::ToolResult>::finished, &loop, &QEventLoop::quit);
        watcher.setFuture(future);
        if (!future.isFinished()) loop.exec();
        return future.result();
    }
    return toolbox_.run(toolCall);
}

std::uint32_t Session::findProcess(const QString& target, QStringList* others, QString* error) {
    bool isNumber = false;
    const uint number = target.toUInt(&isNumber);
    if (isNumber) return number;

    // Every program whose name contains the text. Games often run next to a small launcher with
    // the plain name (MyGame.exe beside MyGame-Win64-Shipping.exe), so prefer user programs, then
    // the one using the most memory: that's the game.
    struct Match {
        std::uint32_t pid;
        QString name;
        bool system;
        std::uint64_t memory;
    };
    std::vector<Match> matches;
    for (const auto& p : mmod::list_processes()) {
        const QString name = QString::fromStdWString(p.name);
        if (!name.contains(target, Qt::CaseInsensitive)) continue;
        std::uint64_t memory = 0;
        if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p.pid)) {
            PROCESS_MEMORY_COUNTERS counters{};
            if (K32GetProcessMemoryInfo(h, &counters, sizeof(counters))) memory = counters.WorkingSetSize;
            CloseHandle(h);
        }
        matches.push_back({p.pid, name, p.is_system, memory});
    }
    if (matches.empty()) {
        *error = QStringLiteral("No running program matches '%1'. list_processes shows what's running.").arg(target);
        return 0;
    }
    std::stable_sort(matches.begin(), matches.end(), [](const Match& a, const Match& b) {
        return a.system != b.system ? !a.system : a.memory > b.memory;
    });
    for (std::size_t i = 1; i < matches.size() && others && others->size() < 5; ++i) {
        *others << QStringLiteral("%1 (PID %2)").arg(matches[i].name).arg(matches[i].pid);
    }
    return matches.front().pid;
}

ai::ToolResult Session::attach(const QJsonObject& input) {
    const QString target = input.value("target").toString().trimmed();
    if (target.isEmpty()) return {"Give a process name or PID.", true};
    QStringList others;
    QString error;
    const std::uint32_t pid = findProcess(target, &others, &error);
    if (!pid) return {error, true};

    ai::ToolResult result;
    if (host_) {
        result = host_->hostAttach(pid);  // the window attaches (and looks for Unreal Engine)
    } else {
        mmod::Process opened;
        try {
            opened = mmod::Process::open(pid);
        } catch (const std::system_error& e) {
            return {QStringLiteral("Can't open PID %1: %2 (games started as administrator need MMOD run as administrator too).")
                        .arg(pid)
                        .arg(QString::fromLocal8Bit(e.what())),
                    true};
        }
        detach();
        ownProcess_.emplace(std::move(opened));
        const mmod::ModuleMap modules(ownProcess_->modules());
        model_->setProcess(&*ownProcess_, modules);
        setTarget(&*ownProcess_, modules);
        std::string unrealError;
        setReader(std::shared_ptr<mmod::unreal::Reader>(mmod::unreal::Reader::attach(*ownProcess_, modules_, &unrealError)));
        freezeTimer_->start();
        aliveTicks_ = 0;
        aliveTimer_->start();
        result.content = QStringLiteral("Attached to %1 (PID %2).").arg(lastProcessName_).arg(pid);
        std::string godotVersion;
        if (mmod::mono::supported(modules_)) {
            result.content += QStringLiteral(" A Unity game: mono_connect reads its C# classes.");
        } else if (!reader_ && mmod::godot::is_godot(*ownProcess_, modules_, &godotVersion)) {
            result.content += QStringLiteral(" A Godot %1 game: godot_tree shows its scene tree, godot_describe a node's "
                                             "script variables (godot: paths).")
                                  .arg(QString::fromStdString(godotVersion));
        } else if (!reader_ && mmod::unreal::named_like_unreal(*ownProcess_)) {
            result.content += QStringLiteral(" It looks like an Unreal Engine game MMOD can't read (a custom engine build, or a version it doesn't know) (%1); use the memory scanner.")
                                  .arg(QString::fromStdString(unrealError));
        } else if (!reader_) {
            result.content += QStringLiteral(" Not an Unreal Engine or Unity game MMOD knows (%1); use the memory scanner.")
                                  .arg(QString::fromStdString(unrealError));
        }
    }
    if (result.isError) return result;
    if (reader_) {
        result.content += QStringLiteral(" %3: %1 objects, world %2; Unreal paths (player..., world...) work.")
                              .arg(QString::number(reader_->object_count()), QString::fromStdString(reader_->object_name(reader_->world())),
                                   QString::fromStdString(reader_->engine_name()));
    }
    if (!others.isEmpty()) result.content += QStringLiteral(" Other matches: %1.").arg(others.join(", "));
    return result;
}

ai::ToolResult Session::detach() {
    if (host_) return host_->hostDetach();
    if (!ownProcess_) return {"Not attached."};
    freezeTimer_->stop();
    aliveTimer_->stop();
    // The C# connection (Unity games): the helper leaves too, unless the speedhack needs it.
    MonoLink::instance().disconnect(*ownProcess_, !(ownClock_ && ownClock_->active()));
    forgetGameDecompiler(ownProcess_->pid());
    setTarget(nullptr, {});
    model_->setProcess(nullptr, {});
    const QString name = QString::fromStdWString(ownProcess_->name());
    ownProcess_.reset();
    return {QStringLiteral("Detached from %1.").arg(name)};
}

ai::ToolResult Session::listProcesses(const QJsonObject& input) const {
    const QString filter = input.value("filter").toString().trimmed();
    const bool includeSystem = input.value("include_system").toBool();
    QStringList lines;
    for (const auto& p : mmod::list_processes()) {
        if (p.is_system && !includeSystem) continue;
        const QString name = QString::fromStdWString(p.name);
        if (!filter.isEmpty() && !name.contains(filter, Qt::CaseInsensitive)) continue;
        lines << QStringLiteral("%1  PID %2  %3").arg(name).arg(p.pid).arg(p.is64bit ? "x64" : "x86");
    }
    lines.sort(Qt::CaseInsensitive);
    return {QStringLiteral("%1 programs%2:\n").arg(lines.size()).arg(filter.isEmpty() ? QString() : " matching '" + filter + "'") +
            lines.join('\n')};
}

ai::ToolResult Session::openProject(const QJsonObject& input) {
    const QString path = input.value("path").toString();
    if (path.isEmpty()) return {"Give a path.", true};
    if (host_) return host_->hostOpenProject(path);
    if (path.endsWith(QLatin1String(".ct"), Qt::CaseInsensitive)) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) return {QStringLiteral("Can't open %1: %2").arg(path, file.errorString()), true};
        CheatTableImport table;
        QString problem;
        if (!readCheatTable(file.readAll(), &table, &problem)) return {problem, true};
        QString ignored;
        model_->fromJson(QJsonArray(), &ignored);
        for (const auto& entry : table.entries) model_->addEntry(entry);
        projectExtras_ = QJsonObject();
        model_->refresh();
        QStringList lines{QStringLiteral("Opened the Cheat Engine table %1: %2 values in the address list.")
                              .arg(QFileInfo(path).fileName())
                              .arg(table.entries.size())};
        if (!table.scripts.isEmpty()) {
            lines << QStringLiteral("Its %1 Auto Assembler script(s) need MMOD's window (open the table there).")
                         .arg(table.scripts.size());
        }
        for (const auto& s : table.skipped) lines << QStringLiteral("Not brought over: ") + s;
        for (const auto& n : table.notes) lines << n;
        return {lines.join(QLatin1Char('\n'))};
    }
    QString error;
    QString processName;
    if (!readProjectFile(path, model_, &processName, &error, &projectExtras_)) return {error, true};
    FunctionNotes::instance().fromJson(projectExtras_.value(QStringLiteral("functions")).toArray());
    UserTypes::instance().fromJson(projectExtras_.value(QStringLiteral("types")).toObject());
    CSharpNames::instance().fromJson(projectExtras_.value(QStringLiteral("names")).toObject());
    model_->refresh();
    return {QStringLiteral("Opened %1: %2 entries%3.")
                .arg(QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath()))
                .arg(model_->rowCount())
                .arg(processName.isEmpty() ? QString() : QStringLiteral(" (made for %1)").arg(processName))};
}

ai::ToolResult Session::saveProject(const QJsonObject& input) {
    const QString path = input.value("path").toString();
    if (path.isEmpty()) return {"Give a path.", true};
    if (host_) return host_->hostSaveProject(path);
    QString error;
    if (FunctionNotes::instance().count() > 0) {
        projectExtras_[QStringLiteral("functions")] = FunctionNotes::instance().toJson();
    } else {
        projectExtras_.remove(QStringLiteral("functions"));
    }
    if (!UserTypes::instance().empty()) {
        projectExtras_[QStringLiteral("types")] = UserTypes::instance().toJson();
    } else {
        projectExtras_.remove(QStringLiteral("types"));
    }
    if (CSharpNames::instance().count() > 0) {
        projectExtras_[QStringLiteral("names")] = CSharpNames::instance().toJson();
    } else {
        projectExtras_.remove(QStringLiteral("names"));
    }
    if (!writeProjectFile(path, *model_, lastProcessName_, &error, projectExtras_)) return {error, true};
    return {QStringLiteral("Saved %1 entries to %2.").arg(model_->rowCount()).arg(QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath()))};
}

void Session::checkAlive() {
    if (!ownProcess_) return;
    if (!ownProcess_->is_running()) {
        detach();
        return;
    }
    if (++aliveTicks_ % 5 == 0) {  // pick up newly loaded DLLs
        const mmod::ModuleMap modules(ownProcess_->modules());
        model_->setProcess(&*ownProcess_, modules);
        setModules(modules);
    }
}

}  // namespace mmod::app::service
