#include "main_window.hpp"

#include "access_watch_dialog.hpp"
#include "dissect_panel.hpp"
#include "inject_dll_dialog.hpp"
#include "cheat_table.hpp"
#include "debugger_dialog.hpp"
#include "update_check.hpp"
#include "updater.hpp"
#include "player_prefs.hpp"
#include "save_editor.hpp"
#include "save_backups.hpp"

#include <mmod/core/dll.hpp>
#include <mmod/core/helper.hpp>
#include <mmod/core/unreal_path.hpp>
#include "lua_runtime.hpp"
#include "game_clock.hpp"
#include "scripts_panel.hpp"
#include "hex_view.hpp"
#include "memory_panel.hpp"

#include <QRegularExpression>
#include <QGuiApplication>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QProgressDialog>
#include <QDir>
#include <QSizePolicy>
#include <QPushButton>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDockWidget>
#include <QFile>
#include <QFileDialog>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QProcess>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHash>
#include <QSet>
#include <QHeaderView>
#include <QIcon>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QScopeGuard>
#include <QPlainTextEdit>
#include <QSaveFile>
#include <QSettings>
#include <QSortFilterProxyModel>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>

#include <system_error>

#include <QEventLoop>
#include <QJsonObject>
#include <QSignalBlocker>
#include <QThread>

#include "address_list.hpp"
#include "agent_activity.hpp"
#include "assistant_panel.hpp"
#include "service/server.hpp"
#include "format.hpp"
#include "pointer_scan_dialog.hpp"
#include "project_file.hpp"
#include "scan_panel.hpp"
#include "theme.hpp"
#include "csharp_source.hpp"
#include "class_outlines.hpp"
#include "csharp_edit.hpp"
#include "decompile_panel.hpp"
#include "getting_started.hpp"
#include "dump_dialog.hpp"
#include "mod_manager.hpp"
#include "mods_dialog.hpp"
#include "put_back_dialog.hpp"
#include "export_trainer.hpp"
#include "game_dump.hpp"
#include "function_notes.hpp"
#include "user_types.hpp"
#include "godot_panel.hpp"
#include <mmod/core/godot.hpp>
#include "csharp_names.hpp"
#include "mono_link.hpp"
#include "unity_panel.hpp"
#include "unreal_panel.hpp"

namespace mmod::app {
namespace {

// Each cell stores a sort key (number or lower-case text) under this role, so columns like
// PID, address and size sort numerically while the cell shows formatted text.
constexpr int kSortRole = Qt::UserRole + 1;
constexpr int kPidRole = Qt::UserRole + 2;
constexpr int kMaxRecent = 8;
constexpr int kLayoutVersion = 2;  // bump when the docks change, so old saved layouts are dropped
constexpr auto kProjectFilter = "MMOD projects (*.mmod);;All files (*)";
constexpr auto kOpenFilter =
    "MMOD projects and Cheat Engine tables (*.mmod *.ct);;MMOD projects (*.mmod);;Cheat Engine tables (*.ct);;All files (*)";

QStandardItem* cell(const QString& text, const QVariant& sortKey) {
    auto* item = new QStandardItem(text);
    item->setData(sortKey, kSortRole);
    item->setEditable(false);
    return item;
}

QSortFilterProxyModel* makeProxy(QStandardItemModel* source, QObject* parent) {
    auto* proxy = new QSortFilterProxyModel(parent);
    proxy->setSourceModel(source);
    proxy->setSortRole(kSortRole);
    proxy->setFilterCaseSensitivity(Qt::CaseInsensitive);
    proxy->setFilterKeyColumn(-1);  // search every column
    return proxy;
}

QTableView* makeTable(QAbstractItemModel* model, QWidget* parent) {
    auto* view = new QTableView(parent);
    view->setModel(model);
    view->setSelectionBehavior(QAbstractItemView::SelectRows);
    view->setSelectionMode(QAbstractItemView::SingleSelection);
    view->setSortingEnabled(true);
    view->setAlternatingRowColors(true);
    view->setWordWrap(false);
    view->verticalHeader()->hide();
    view->verticalHeader()->setDefaultSectionSize(22);
    view->horizontalHeader()->setStretchLastSection(true);
    view->horizontalHeader()->setHighlightSections(false);
    return view;
}

QLabel* valueLabel(const QString& objectName) {
    auto* label = new QLabel(QStringLiteral("—"));
    label->setObjectName(objectName);  // object names let the GUI tests find widgets
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return label;
}

}  // namespace

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
    resize(1600, 950);
    setDockOptions(AnimatedDocks | AllowTabbedDocks | AllowNestedDocks);

    buildActions();

    // The main work areas are full-width tabs; Processes and Unreal are added in buildDocks().
    tabs_ = new QTabWidget(this);
    tabs_->setObjectName(QStringLiteral("mainTabs"));
    tabs_->setDocumentMode(true);
    scanPanel_ = new ScanPanel(this);
    scanPanel_->setObjectName(QStringLiteral("scanPanel"));
    connect(scanPanel_, &ScanPanel::logMessage, this, &MainWindow::log);
    tabs_->addTab(scanPanel_, tr("Scanner"));
    setCentralWidget(tabs_);
    // Picking a tab yourself cancels the automatic switch to Unreal after attaching.
    connect(tabs_->tabBar(), &QTabBar::tabBarClicked, this, [this] { autoShowUnreal_ = false; });

    buildDocks();

    // Local agents (mmod-cli / MCP) run their commands here, visibly.
    agentSession_ = new service::Session(addressPanel_->model(), this, this);
    agentServer_ = new service::Server(agentSession_, this);
    connect(agentSession_, &service::Session::activityStarted, this, &MainWindow::agentCommandStarted);
    connect(agentSession_, &service::Session::activityFinished, this, &MainWindow::agentCommandFinished);

    saveBackups_ = new SaveBackups(this);  // watches the save folders chosen in Tools > Save backups
    connect(saveBackups_, &SaveBackups::logMessage, this, &MainWindow::log);
    buildMenus();
    buildToolbar();

    connect(scanPanel_, &ScanPanel::addToAddressList, addressPanel_, &AddressListPanel::addFromScan);
    connect(addressPanel_, &AddressListPanel::logMessage, this, &MainWindow::log);
    connect(addressPanel_, &AddressListPanel::pointerScanRequested, this,
            [this](quint64 address, mmod::ValueType type, int length) { showPointerScanner(address, type, length); });
    connect(unrealPanel_, &UnrealPanel::addPath, addressPanel_, &AddressListPanel::addMaskedPath);
    connect(unityPanel_, &UnityPanel::addPath, addressPanel_, &AddressListPanel::addSourcedPath);
    connect(unityPanel_, &UnityPanel::logMessage, this, &MainWindow::log);
    connect(unityPanel_, &UnityPanel::browseMemoryRequested, this, &MainWindow::showMemory);
    connect(godotPanel_, &GodotPanel::addPath, addressPanel_, &AddressListPanel::addPath);
    connect(godotPanel_, &GodotPanel::logMessage, this, &MainWindow::log);
    connect(godotPanel_, &GodotPanel::browseMemoryRequested, this, &MainWindow::showMemory);
    connect(godotPanel_, &GodotPanel::ready, this, &MainWindow::updateEngineTabs);
    auto decompile = [this](quint64 at) {
        QString error;
        decompilePanel_->decompileAt(at, &error);
        tabs_->setCurrentWidget(decompilePanel_);
    };
    connect(unityPanel_, &UnityPanel::decompileRequested, this, [this](quint64 at, const QString& method) {
        QString error;
        decompilePanel_->decompileAt(at, &error, method);
        tabs_->setCurrentWidget(decompilePanel_);
    });
    connect(unityPanel_, &UnityPanel::csharpRequested, this, [this](const QString& className, const QString& method) {
        auto client = process_ ? MonoLink::instance().client(process_->pid()) : nullptr;
        if (!client) return;
        QString error;
        QApplication::setOverrideCursor(Qt::WaitCursor);
        // IL2CPP: no C# is left, so the class's outline (its fields' values and what its methods
        // return can be changed).
        const bool il2cpp = client->il2cpp();
        const auto code = il2cpp ? classOutline(*client, *process_, className, nullptr, &error)
                                 : csharpSourceInGame(*client, className, method, &error);
        QApplication::restoreOverrideCursor();
        const QString what = method.isEmpty() || il2cpp ? className : className + "." + method;
        if (!code) {
            decompilePanel_->showText(tr("No C# source for %1").arg(what), QStringLiteral("// ") + error);
        } else {
            decompilePanel_->showCSharp(il2cpp ? tr("C# outline of %1 (IL2CPP: from the running game)").arg(what)
                                               : tr("C# source of %1 (from the game's assembly, by ILSpy's decompiler)").arg(what),
                                        *code, className, il2cpp ? QString() : method);
            const int edited = CSharpEdits::instance().edits(process_->pid(), className).size();
            decompilePanel_->setCSharpStatus(edited ? tr("%n edit(s) of %1 are in the game (what's shown is the game's own; "
                                                         "Revoke takes them out).", nullptr, edited).arg(className)
                                                    : QString(),
                                             false, edited > 0);
        }
        tabs_->setCurrentWidget(decompilePanel_);
    });
    connect(decompilePanel_, &DecompilePanel::csharpApplyRequested, this,
            [this](const QString& className, const QString& method, const QString& shown, const QString& edited) {
                auto client = process_ ? MonoLink::instance().client(process_->pid()) : nullptr;
                if (!client) {
                    decompilePanel_->setCSharpStatus(tr("Not connected to the game's C# code any more."), true,
                                                     false);
                    return;
                }
                QString error;
                QApplication::setOverrideCursor(Qt::WaitCursor);
                const auto names = CSharpEdits::instance().apply(*client, *process_, className, method, shown, edited, &error);
                QApplication::restoreOverrideCursor();
                const bool any = !CSharpEdits::instance().edits(process_->pid(), className).isEmpty();
                if (!names) {
                    decompilePanel_->setCSharpStatus(error, true, any);
                    return;
                }
                const QString list = names->join(QStringLiteral(", "));
                QString status = tr("Applied: %1 changed in the game. Revoke puts the game's own back.").arg(list);
                status += QLatin1Char(' ') + tr("Where the game had already built a changed method into another one, that place "
                                                "keeps the old code.");
                for (const QString& note : CSharpEdits::instance().notes()) status += QLatin1Char(' ') + note;
                decompilePanel_->setCSharpStatus(status, false, any);
                log(tr("Edited C# in the game: %1 of %2.").arg(list, className));
            });
    connect(decompilePanel_, &DecompilePanel::csharpSaveModRequested, this,
            [this](const QString& className, const QString& method, const QString& shown, const QString& edited) {
                auto client = process_ ? MonoLink::instance().client(process_->pid()) : nullptr;
                const bool any = process_ && !CSharpEdits::instance().edits(process_->pid(), className).isEmpty();
                if (!client) {
                    decompilePanel_->setCSharpStatus(tr("Not connected to the game's C# code any more."), true, any);
                    return;
                }
                if (client->il2cpp()) {
                    decompilePanel_->setCSharpStatus(tr("Saving as a mod works for Mono games (BepInEx 5) so far; in IL2CPP games, "
                                                        "changes are applied while the game runs."),
                                                     true, any);
                    return;
                }
                // The mod loader: BepInEx 5 in the game's folder.
                const QString game = gameFolderOf(QString::fromStdWString(process_->path()));
                const QString core = QDir(game).filePath(QStringLiteral("BepInEx/core"));
                if (!QFileInfo::exists(core + QStringLiteral("/BepInEx.dll"))) {
                    decompilePanel_->setCSharpStatus(
                        QFileInfo::exists(core + QStringLiteral("/BepInEx.Unity.Mono.dll"))
                            ? tr("This game has BepInEx 6, and MMOD makes mods for BepInEx 5 so far.")
                            : tr("A mod needs a mod loader in the game: install BepInEx 5 (for Mono games) into %1 first, start the "
                                 "game once, then Save as mod again.").arg(QDir::toNativeSeparators(game)),
                        true, any);
                    return;
                }
                const QString simple = className.mid(className.lastIndexOf(QRegularExpression(QStringLiteral("[.+]"))) + 1);
                ModLibrary library(game);
                QString error;
                if (!library.open(&error)) {
                    decompilePanel_->setCSharpStatus(error, true, any);
                    return;
                }
                QString name = tr("%1 edits (MMOD)").arg(simple);
                for (int n = 2; library.mod(name); ++n) name = tr("%1 edits %2 (MMOD)").arg(simple).arg(n);
                QStringList skipped;
                QApplication::setOverrideCursor(Qt::WaitCursor);
                const auto folder = CSharpEdits::instance().saveAsMod(*client, className, method, shown, edited, core, name, &skipped, &error);
                QApplication::restoreOverrideCursor();
                if (!folder) {
                    decompilePanel_->setCSharpStatus(error, true, any);
                    return;
                }
                QString added;
                const bool ok = library.addMod(*folder, name, QStringLiteral("BepInEx/plugins"), &error, &added);
                QDir(*folder).removeRecursively();
                if (!ok) {
                    decompilePanel_->setCSharpStatus(error, true, any);
                    return;
                }
                // An earlier mod of the same class would change the same methods: it's switched off.
                QStringList off;
                for (const ModInfo& m : library.mods()) {
                    if (m.enabled && m.name != added && m.name != name && m.installTo == QStringLiteral("BepInEx/plugins") &&
                        (m.name == tr("%1 edits (MMOD)").arg(simple) || m.name.startsWith(tr("%1 edits ").arg(simple))) &&
                        m.name.endsWith(QStringLiteral("(MMOD)")) && library.setEnabled(m.name, false).ok) {
                        off << m.name;
                    }
                }
                const ModChange on = library.setEnabled(added.isEmpty() ? name : added, true);
                QString status = on.ok ? tr("Saved as the mod \"%1\", switched on (Tools > Mods): BepInEx loads it each time the game "
                                            "starts, from the next start on.").arg(added.isEmpty() ? name : added)
                                       : tr("Saved as the mod \"%1\" in Tools > Mods, but it couldn't be switched on: %2")
                                             .arg(added.isEmpty() ? name : added, on.error);
                if (!off.isEmpty()) {
                    status += QLatin1Char(' ') + tr("The earlier %1 was switched off (it changes the same class).")
                                                     .arg(off.join(QStringLiteral(", ")));
                }
                if (!skipped.isEmpty()) {
                    status += QLatin1Char(' ') + tr("Objects' values (%1) can't go into a mod: the objects don't exist yet when it "
                                                    "loads.").arg(skipped.join(QStringLiteral(", ")));
                }
                decompilePanel_->setCSharpStatus(status, !on.ok, any);
                log(tr("Made the mod \"%1\" from edited C# of %2.").arg(added.isEmpty() ? name : added, className));
            });
    connect(decompilePanel_, &DecompilePanel::csharpRevokeRequested, this, [this](const QString& className) {
        if (!process_) return;
        QStringList notPutBack;
        const int count = CSharpEdits::instance().revoke(*process_, className, &notPutBack);
        if (!notPutBack.isEmpty()) {
            decompilePanel_->setCSharpStatus(tr("Revoked, but %1 couldn't be put back in the game's memory: restart the game to "
                                                "be sure it's the game's own.").arg(notPutBack.join(QStringLiteral(", "))),
                                             true, false);
            log(tr("Couldn't put back the game's own %1 of %2.").arg(notPutBack.join(QStringLiteral(", ")), className));
            return;
        }
        decompilePanel_->setCSharpStatus(tr("Revoked: %n edit(s); the game's own code and values are back.", nullptr, count), false,
                                         false);
        log(tr("Put back the game's own code and values of %n C# edit(s) of %1.", nullptr, count).arg(className));
    });
    connect(memoryPanel_, &MemoryPanel::decompileRequested, this, decompile);
    connect(decompilePanel_, &DecompilePanel::logMessage, this, &MainWindow::log);
    connect(&FunctionNotes::instance(), &FunctionNotes::changed, this, [this] { addressPanel_->model()->setModified(true); });
    connect(&UserTypes::instance(), &UserTypes::changed, this, [this] { addressPanel_->model()->setModified(true); });
    connect(&CSharpNames::instance(), &CSharpNames::changed, this, [this] { addressPanel_->model()->setModified(true); });
    // Connected to a Unity game's C# code: address list entries made from Mono paths are found
    // again (they lead somewhere new after the game restarts).
    connect(&MonoLink::instance(), &MonoLink::connected, this, [this](quint32 pid) {
        if (!process_ || process_->pid() != pid) return;
        auto client = MonoLink::instance().client(pid);
        if (!client) return;
        const int found = addressPanel_->model()->updateSources([&](const QString& source) -> std::optional<mmod::PointerPath> {
            if (!mmod::mono::is_path(source.toStdString())) return std::nullopt;
            const auto target = mmod::mono::resolve_path(*client, *process_, source.toStdString());
            if (!target) return std::nullopt;
            return target->path;
        });
        if (found) log(tr("Found %n address list entry(s) again by their Mono path.", nullptr, found));
    });
    connect(unrealPanel_, &UnrealPanel::logMessage, this, &MainWindow::log);
    connect(assistantPanel_, &AssistantPanel::logMessage, this, &MainWindow::log);
    connect(unrealPanel_, &UnrealPanel::ready, this, &MainWindow::updateEngineTabs);
    connect(unrealPanel_, &UnrealPanel::ready, this, [this] {
        assistantPanel_->toolbox()->setReader(unrealPanel_->reader());
        agentSession_->setReader(unrealPanel_->reader());
        if (autoShowUnreal_ && tabs_->currentWidget() == scanPanel_) tabs_->setCurrentWidget(unrealPanel_);
        autoShowUnreal_ = false;
    });
    connect(addressPanel_->model(), &AddressListModel::modifiedChanged, this, &MainWindow::updateTitle);
    connect(unrealPanel_, &UnrealPanel::ready, this, [this] {
        memoryPanel_->setReader(unrealPanel_->reader());
        dissectPanel_->setReader(unrealPanel_->reader());
        scriptsPanel_->setReader(unrealPanel_->reader());
        refreshGameSpeed();
    });
    connect(dissectPanel_, &DissectPanel::logMessage, this, &MainWindow::log);
    connect(scriptsPanel_, &ScriptsPanel::logMessage, this, &MainWindow::log);
    connect(scriptsPanel_, &ScriptsPanel::scriptsChanged, this, [this] { addressPanel_->model()->setModified(true); });
    connect(memoryPanel_, &MemoryPanel::injectionRequested, this, [this](mmod::Address at, bool aob) {
        QString error;
        if (scriptsPanel_->createInjection(at, aob, &error).isEmpty()) {
            QMessageBox::warning(this, tr("Code injection"), error);
            return;
        }
        tabs_->setCurrentWidget(scriptsPanel_);
    });
    connect(dissectPanel_, &DissectPanel::addRequested, addressPanel_, &AddressListPanel::addPath);
    connect(dissectPanel_, &DissectPanel::browseMemoryRequested, this, &MainWindow::showMemory);
    connect(dissectPanel_, &DissectPanel::watchRequested, this,
            [this](mmod::Address at, int size, mmod::WatchKind kind) { startAccessWatch(at, size, kind); });
    connect(dissectPanel_, &DissectPanel::layoutsChanged, this, [this] { addressPanel_->model()->setModified(true); });
    connect(memoryPanel_, &MemoryPanel::dissectRequested, this, [this](mmod::Address at) {
        showDissect(QStringLiteral("0x%1").arg(at, 0, 16));
    });
    connect(unrealPanel_, &UnrealPanel::dissectRequested, this, [this](const QString& path) { showDissect(path); });
    connect(unrealPanel_, &UnrealPanel::dissectStructRequested, this, [this](quint64 at, quint64 type, const QString& label) {
        if (dissectPanel_->dissectUnrealStruct(at, type, label)) tabs_->setCurrentWidget(dissectPanel_);
    });
    connect(addressPanel_, &AddressListPanel::dissectRequested, this, [this](quint64 at) {
        showDissect(QStringLiteral("0x%1").arg(at, 0, 16));
    });
    connect(memoryPanel_, &MemoryPanel::logMessage, this, &MainWindow::log);
    connect(memoryPanel_, &MemoryPanel::addRequested, addressPanel_, &AddressListPanel::addPath);
    connect(memoryPanel_, &MemoryPanel::watchRequested, this,
            [this](mmod::Address at, int size, mmod::WatchKind kind) { startAccessWatch(at, size, kind); });
    connect(memoryPanel_, &MemoryPanel::debugRequested, this, [this](mmod::Address at) { startDebugger(at); });
    auto watch = [this](quint64 at, int size, mmod::WatchKind kind) { startAccessWatch(at, size, kind); };
    connect(addressPanel_, &AddressListPanel::browseMemoryRequested, this, &MainWindow::showMemory);
    connect(addressPanel_, &AddressListPanel::watchRequested, this, watch);
    connect(scanPanel_, &ScanPanel::browseMemoryRequested, this, &MainWindow::showMemory);
    connect(scanPanel_, &ScanPanel::watchRequested, this, watch);
    connect(unrealPanel_, &UnrealPanel::browseMemoryRequested, this, &MainWindow::showMemory);
    connect(unrealPanel_, &UnrealPanel::watchRequested, this, watch);

    for (int i = 0; i < tabs_->count(); ++i) {
        auto* shortcut = new QAction(this);
        shortcut->setShortcut(QKeySequence(Qt::CTRL | static_cast<Qt::Key>(Qt::Key_1 + i)));
        connect(shortcut, &QAction::triggered, this, [this, i] { tabs_->setCurrentIndex(i); });
        addAction(shortcut);
        tabs_->setTabToolTip(i, tr("Ctrl+%1").arg(i + 1));
    }

    statusLabel_ = new QLabel(tr("Not attached"));
    statusLabel_->setObjectName(QStringLiteral("statusLabel"));
    statusBar()->addWidget(statusLabel_, 1);

    aliveTimer_ = new QTimer(this);
    aliveTimer_->setInterval(1000);
    connect(aliveTimer_, &QTimer::timeout, this, &MainWindow::checkProcessAlive);

    defaultState_ = saveState(kLayoutVersion);
    QSettings settings;
    restoreGeometry(settings.value("window/geometry").toByteArray());
    restoreState(settings.value("window/state").toByteArray(), kLayoutVersion);  // older layouts are ignored
    hideSystemCheck_->setChecked(settings.value("processes/hideSystem", true).toBool());

    updateRecentMenu();
    updateTitle();
    updateOverview();
    refreshProcesses();
    setAgentAccess(settings.value("agents/enabled", true).toBool());
}

MainWindow::~MainWindow() {
    if (agentServer_) agentServer_->close();
}

void MainWindow::log(const QString& message) {
    log_->appendPlainText(QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss")) +
                          QStringLiteral("  ") + message);
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (!maybeSave()) {
        event->ignore();
        return;
    }
    // Stop background work (and agents) before the process handle goes away.
    agentServer_->close();
    assistantPanel_->assistant()->stop();
    // Detaching takes MMOD's helper out of the game (closing used to leave it there).
    if (process_) detach();
    scanPanel_->setProcess(nullptr);
    unrealPanel_->setProcess(nullptr, {});
    unityPanel_->setProcess(nullptr, {});
    godotPanel_->setProcess(nullptr, {});
    decompilePanel_->setProcess(nullptr, {});
    if (watchDialog_) watchDialog_->close();
    if (debuggerDialog_) debuggerDialog_->close();
    memoryPanel_->setProcess(nullptr, {});
    dissectPanel_->setProcess(nullptr, {});
    scriptsPanel_->setProcess(nullptr, {});
    if (gameClock_) gameClock_->setProcess(nullptr);  // the game's clocks back to normal
    if (pointerDialog_) pointerDialog_->setProcess(nullptr);
    QSettings settings;
    settings.setValue("window/geometry", saveGeometry());
    settings.setValue("window/state", saveState(kLayoutVersion));
    settings.setValue("processes/hideSystem", hideSystemCheck_->isChecked());
    QMainWindow::closeEvent(event);
}

// ---- UI construction ------------------------------------------------------------------

void MainWindow::buildActions() {
    refreshAction_ = new QAction(tr("&Refresh processes"), this);
    refreshAction_->setShortcut(QKeySequence::Refresh);
    refreshAction_->setObjectName(QStringLiteral("refreshProcessesAction"));
    connect(refreshAction_, &QAction::triggered, this, &MainWindow::refreshProcesses);

    attachAction_ = new QAction(tr("&Attach"), this);
    attachAction_->setObjectName(QStringLiteral("attachAction"));
    attachAction_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Return));
    attachAction_->setToolTip(tr("Attach to the selected process (or double-click it)"));
    attachAction_->setEnabled(false);
    connect(attachAction_, &QAction::triggered, this, &MainWindow::attachSelected);

    detachAction_ = new QAction(tr("&Detach"), this);
    detachAction_->setObjectName(QStringLiteral("detachAction"));
    detachAction_->setEnabled(false);
    connect(detachAction_, &QAction::triggered, this, &MainWindow::detach);
}

void MainWindow::buildDocks() {
    auto makeDock = [this](const QString& title, const QString& name, QWidget* widget,
                           Qt::DockWidgetArea area) {
        auto* dock = new QDockWidget(title, this);
        dock->setObjectName(name);  // needed so saveState()/restoreState() can find it
        dock->setWidget(widget);
        addDockWidget(area, dock);
        docks_.append(dock);
        return dock;
    };

    // Processes (left), with a filter for Windows components and services
    processModel_ = new QStandardItemModel(0, 4, this);
    processModel_->setHorizontalHeaderLabels({tr("Name"), tr("PID"), tr("Arch"), tr("Path")});
    processProxy_ = makeProxy(processModel_, this);
    processView_ = makeTable(processProxy_, this);
    processView_->setObjectName(QStringLiteral("processView"));
    processView_->setColumnWidth(0, 190);
    processView_->setColumnWidth(1, 60);
    processView_->setColumnWidth(2, 55);
    processView_->sortByColumn(0, Qt::AscendingOrder);
    connect(processView_, &QTableView::doubleClicked, this, &MainWindow::attachSelected);
    connect(processView_->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            [this] { attachAction_->setEnabled(selectedPid().has_value()); });

    hideSystemCheck_ = new QCheckBox(tr("Hide Windows components and services"));
    hideSystemCheck_->setObjectName(QStringLiteral("hideSystemCheck"));
    hideSystemCheck_->setChecked(true);
    connect(hideSystemCheck_, &QCheckBox::toggled, this, &MainWindow::refreshProcesses);
    // Games started after MMOD show up by themselves (not only after Refresh).
    processTimer_ = new QTimer(this);
    processTimer_->setInterval(2000);
    connect(processTimer_, &QTimer::timeout, this, [this] {
        if (processView_->isVisible()) updateProcesses(false);
    });
    processTimer_->start();

    auto* processesWidget = new QWidget(this);
    auto* processesLayout = new QVBoxLayout(processesWidget);
    processesLayout->setContentsMargins(8, 8, 8, 8);
    processesLayout->setSpacing(6);
    auto* processesHint = new QLabel(tr("Double-click a game to attach to it."));
    processesHint->setForegroundRole(QPalette::PlaceholderText);
    auto* processesTop = new QHBoxLayout;
    processesTop->addWidget(hideSystemCheck_);
    processesTop->addStretch();
    processesTop->addWidget(processesHint);
    processesLayout->addLayout(processesTop);
    processesLayout->addWidget(processView_, 1);
    tabs_->insertTab(0, processesWidget, tr("Processes"));
    tabs_->setCurrentIndex(0);

    // Unreal Engine browser
    unrealPanel_ = new UnrealPanel(this);
    unrealPanel_->setObjectName(QStringLiteral("unrealPanel"));
    tabs_->addTab(unrealPanel_, tr("Unreal"));
    // Find a value… looks at the player's fields by name first in Unreal games.
    scanPanel_->setNamedFields([this](const QString& word) { return unrealPanel_->namedFields(word); },
                               [this](const QString& path, QString* error) { return unrealPanel_->addField(path, error); });

    // Unity (Mono) browser
    unityPanel_ = new UnityPanel(this);
    unityPanel_->setObjectName(QStringLiteral("unityPanel"));
    tabs_->addTab(unityPanel_, tr("Unity"));
    godotPanel_ = new GodotPanel(this);
    godotPanel_->setObjectName(QStringLiteral("godotPanel"));
    tabs_->addTab(godotPanel_, tr("Godot"));

    // Memory viewer and disassembly
    memoryPanel_ = new MemoryPanel(this);
    memoryPanel_->setObjectName(QStringLiteral("memoryPanel"));
    tabs_->addTab(memoryPanel_, tr("Memory"));

    // Decompiler (the game's code, or files from disk)
    decompilePanel_ = new DecompilePanel(this);
    decompilePanel_->setObjectName(QStringLiteral("decompilePanel"));
    tabs_->addTab(decompilePanel_, tr("Decompile"));

    // Data dissector
    dissectPanel_ = new DissectPanel(this);
    dissectPanel_->setObjectName(QStringLiteral("dissectPanel"));
    tabs_->addTab(dissectPanel_, tr("Dissect"));

    // Auto Assembler scripts
    scriptsPanel_ = new ScriptsPanel(this);
    scriptsPanel_->setObjectName(QStringLiteral("scriptsPanel"));
    tabs_->addTab(scriptsPanel_, tr("Scripts"));

    // Address list
    addressPanel_ = new AddressListPanel(this);
    // Entries from Cheat Engine tables can start at a symbol a script registers ("pPlayer+10").
    addressPanel_->model()->setSymbolLookup([this](const QString& name) -> std::optional<mmod::Address> {
        const auto assembler = scriptsPanel_->assembler();
        if (!assembler) return std::nullopt;
        return assembler->symbol(name.toStdString());
    });

    // AI assistant
    assistantPanel_ = new AssistantPanel(this);
    assistantPanel_->setObjectName(QStringLiteral("assistantPanel"));
    assistantPanel_->toolbox()->setAddressList(addressPanel_->model());
    tabs_->addTab(assistantPanel_, tr("Assistant"));
    // What each tab is for, on hover.
    const std::pair<QWidget*, QString> tips[] = {
        {processesWidget, tr("The programs running on this PC: pick your game here")},
        {scanPanel_, tr("Find a value you can see in the game (health, gold) by scanning for it")},
        {unrealPanel_, tr("Unreal Engine games (4.25+, 5): the player and the world by name")},
        {unityPanel_, tr("Unity games: the game's C# classes, fields, objects and methods")},
        {godotPanel_, tr("Godot 4 games: the scene tree and the nodes' script variables")},
        {memoryPanel_, tr("Raw memory and the game's code (disassembly)")},
        {decompilePanel_, tr("The game's code (or a program file) as readable C; C# source for Unity Mono games")},
        {dissectPanel_, tr("The layout of a structure in memory: the values around one you know")},
        {scriptsPanel_, tr("Lua and Auto Assembler scripts: hotkeys, timers, code changes")},
        {assistantPanel_, tr("Ask Claude to find or change things for you (you approve every change)")},
    };
    for (const auto& [widget, tip] : tips) tabs_->setTabToolTip(tabs_->indexOf(widget), tip);
    // Lua scripts see the address list and the Dissect tab's saved structs; the assistant and
    // agents run theirs in the same engine, so they show up in the Scripts tab.
    // The speedhack, shared by the toolbar, agents and Lua.
    gameClock_ = std::make_shared<GameClock>();
    connect(gameClock_.get(), &GameClock::speedChanged, this, [this] { refreshGameSpeed(); });
    assistantPanel_->toolbox()->shareClock(gameClock_);
    scriptsPanel_->luaRuntime()->setGameClock(gameClock_);
    scriptsPanel_->luaRuntime()->setAddressList(addressPanel_->model());
    scriptsPanel_->luaRuntime()->setStructLookup([this](const QString& name) { return dissectPanel_->savedLayout(name); });
    assistantPanel_->toolbox()->shareLua(scriptsPanel_->luaRuntime());
    auto* addressDock = makeDock(tr("Address List"), QStringLiteral("addressListDock"), addressPanel_,
                                 Qt::BottomDockWidgetArea);

    // Summary of the attached process
    auto* overview = new QWidget(this);
    auto* form = new QFormLayout(overview);
    overviewName_ = valueLabel(QStringLiteral("overviewName"));
    overviewPid_ = valueLabel(QStringLiteral("overviewPid"));
    overviewPath_ = valueLabel(QStringLiteral("overviewPath"));
    overviewModules_ = valueLabel(QStringLiteral("overviewModules"));
    overviewMemory_ = valueLabel(QStringLiteral("overviewMemory"));
    form->addRow(tr("Name:"), overviewName_);
    form->addRow(tr("PID:"), overviewPid_);
    form->addRow(tr("Path:"), overviewPath_);
    form->addRow(tr("Modules:"), overviewModules_);
    form->addRow(tr("Memory:"), overviewMemory_);
    overviewAntiCheat_ = valueLabel(QStringLiteral("overviewAntiCheat"));
    overviewAntiCheat_->setWordWrap(true);
    form->addRow(tr("Anti-cheat:"), overviewAntiCheat_);
    auto* processDock = makeDock(tr("Process"), QStringLiteral("processDock"), overview,
                                 Qt::BottomDockWidgetArea);

    // Modules of the attached process
    moduleModel_ = new QStandardItemModel(0, 4, this);
    moduleModel_->setHorizontalHeaderLabels({tr("Name"), tr("Base"), tr("Size"), tr("Path")});
    moduleProxy_ = makeProxy(moduleModel_, this);
    moduleView_ = makeTable(moduleProxy_, this);
    moduleView_->setObjectName(QStringLiteral("moduleView"));
    moduleView_->setColumnWidth(0, 200);
    moduleView_->setColumnWidth(1, 150);
    moduleView_->setColumnWidth(2, 80);
    moduleView_->sortByColumn(0, Qt::AscendingOrder);  // Qt's default indicator is descending
    auto* modulesDock = makeDock(tr("Modules"), QStringLiteral("modulesDock"), moduleView_,
                                 Qt::BottomDockWidgetArea);

    // Log
    log_ = new QPlainTextEdit(this);
    log_->setObjectName(QStringLiteral("logView"));
    log_->setReadOnly(true);
    log_->setMaximumBlockCount(5000);
    auto* logDock = makeDock(tr("Log"), QStringLiteral("logDock"), log_, Qt::BottomDockWidgetArea);

    // What local agents (mmod-cli / MCP) are doing
    agentPanel_ = new AgentActivityPanel(this);
    agentDock_ = makeDock(tr("Agent Activity"), QStringLiteral("agentActivityDock"), agentPanel_,
                          Qt::BottomDockWidgetArea);

    tabifyDockWidget(addressDock, processDock);
    tabifyDockWidget(processDock, modulesDock);
    tabifyDockWidget(modulesDock, logDock);
    tabifyDockWidget(logDock, agentDock_);
    addressDock->raise();

    resizeDocks({addressDock}, {280}, Qt::Vertical);
}

void MainWindow::buildMenus() {
    auto* file = menuBar()->addMenu(tr("&File"));
    file->addAction(tr("&New Project"), QKeySequence::New, this, &MainWindow::newProjectAction);
    file->addAction(tr("&Open Project…"), QKeySequence::Open, this, &MainWindow::openProjectAction);
    recentMenu_ = file->addMenu(tr("Open &Recent"));
    file->addAction(tr("&Save Project"), QKeySequence::Save, this, &MainWindow::saveProjectAction);
    file->addAction(tr("Save Project &As…"), QKeySequence::SaveAs, this, &MainWindow::saveProjectAsAction);
    auto* exportTrainer = file->addAction(tr("Export &Trainer…"), this, &MainWindow::exportTrainerAction);
    exportTrainer->setObjectName(QStringLiteral("exportTrainerAction"));
    exportTrainer->setStatusTip(tr("Make a small program, separate from MMOD, that switches values and scripts on and off"));
    file->addSeparator();
    file->addAction(refreshAction_);
    file->addAction(attachAction_);
    file->addAction(detachAction_);
    file->addSeparator();
    auto* quit = file->addAction(tr("E&xit"), this, &QWidget::close);
    quit->setShortcut(QKeySequence::Quit);

    auto* tools = menuBar()->addMenu(tr("&Tools"));
    tools->addAction(tr("&Pointer Scanner…"), QKeySequence(Qt::CTRL | Qt::Key_P), this,
                     [this] { showPointerScanner(); });
    auto* testHelperAction = tools->addAction(tr("Test the &in-game helper…"));
    testHelperAction->setObjectName(QStringLiteral("testHelperAction"));
    testHelperAction->setToolTip(tr("Check that MMOD can run code inside the game (needed by the speedhack)"));
    connect(testHelperAction, &QAction::triggered, this, [this] {
        if (!process_) {
            QMessageBox::information(this, tr("In-game helper"), tr("Attach to a game first."));
            return;
        }
        const auto answer = QMessageBox::question(
            this, tr("In-game helper"),
            tr("Some features (the speedhack) need a little MMOD code running inside the game.\n\n"
               "MMOD will load its helper (MMOD-Helper.dll) into %1, check that it answers, and remove it "
               "again. It refuses if anti-cheat is running in the game. Only do this with single-player "
               "games.\n\nContinue?")
                .arg(QString::fromStdWString(process_->name())));
        if (answer != QMessageBox::Yes) return;
        bool ok = false;
        const QString result = testHelper(&ok);
        if (ok) {
            QMessageBox::information(this, tr("In-game helper"), result);
        } else {
            QMessageBox::warning(this, tr("In-game helper"), result);
        }
    });
    auto* injectDllAction = tools->addAction(tr("Inject a &DLL…"));
    injectDllAction->setObjectName(QStringLiteral("injectDllAction"));
    injectDllAction->setToolTip(tr("Load a DLL file (a mod or tool made for this game) into the game"));
    connect(injectDllAction, &QAction::triggered, this, [this] {
        if (!process_) {
            QMessageBox::information(this, tr("Inject a DLL"), tr("Attach to a game first."));
            return;
        }
        const QString path = QFileDialog::getOpenFileName(this, tr("Choose a DLL to load into the game"),
                                                          QSettings().value("injectDll/folder").toString(),
                                                          tr("DLL files (*.dll);;All files (*)"));
        if (path.isEmpty()) return;
        QSettings().setValue("injectDll/folder", QFileInfo(path).absolutePath());
        injectDll(path);
    });
    auto* dumpAction = tools->addAction(tr("D&ump game files…"));
    dumpAction->setObjectName(QStringLiteral("dumpGameAction"));
    dumpAction->setToolTip(tr("Copy what's in a game's files (C# code, textures, models, sounds) out into a folder"));
    connect(dumpAction, &QAction::triggered, this, [this] {
        const QString exe = process_ ? QString::fromStdWString(process_->path()) : QString();
        (new DumpDialog(gameFolderOf(exe), process_ ? process_->pid() : 0, this))->show();
    });
    auto* putBackAction = tools->addAction(tr("Put edited files &back into a game…"));
    putBackAction->setObjectName(QStringLiteral("putBackAction"));
    putBackAction->setToolTip(tr("Put files you changed in a dump folder back into the game (keeps a backup; Godot 4, Unity, RPG "
                                 "Maker MV/MZ, Ren'Py and GameMaker games)"));
    connect(putBackAction, &QAction::triggered, this, [this] { (new PutBackDialog(this))->show(); });
    auto* modsAction = tools->addAction(tr("&Mods…"));
    modsAction->setObjectName(QStringLiteral("modsAction"));
    modsAction->setToolTip(tr("Switch a game's mods on and off, with the game's own files put back exactly"));
    connect(modsAction, &QAction::triggered, this, [this] {
        const QString exe = process_ ? QString::fromStdWString(process_->path()) : QString();
        auto* dialog = new ModsDialog(exe.isEmpty() ? QString() : gameFolderOf(exe), this);
        connect(dialog, &ModsDialog::logMessage, this, &MainWindow::log);
        dialog->show();
    });
    auto* backupsAction = tools->addAction(tr("Save &backups…"));
    backupsAction->setObjectName(QStringLiteral("saveBackupsAction"));
    backupsAction->setToolTip(tr("Copy a game's save folder automatically whenever the game saves"));
    connect(backupsAction, &QAction::triggered, this, [this] { (new SaveBackupsDialog(*saveBackups_, this))->show(); });
    auto* saveEditorAction = tools->addAction(tr("Edit a &save file…"));
    saveEditorAction->setObjectName(QStringLiteral("saveEditorAction"));
    saveEditorAction->setToolTip(tr("Find and change values in a game's save file (keeps a backup)"));
    connect(saveEditorAction, &QAction::triggered, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Open a save file"),
                                                          QSettings().value("saveEditor/folder").toString());
        if (path.isEmpty()) return;
        QSettings().setValue("saveEditor/folder", QFileInfo(path).absolutePath());
        auto* editor = new SaveEditor(this);
        QString error;
        if (!editor->openFile(path, &error)) {
            QMessageBox::warning(this, tr("Save file"), error);
            editor->deleteLater();
            return;
        }
        editor->show();
    });
    auto* prefsAction = tools->addAction(tr("Edit Unity &PlayerPrefs…"));
    prefsAction->setObjectName(QStringLiteral("playerPrefsAction"));
    prefsAction->setToolTip(tr("Change the settings and progress Unity games keep in Windows' registry (keeps a backup)"));
    connect(prefsAction, &QAction::triggered, this, [this] { (new PlayerPrefsDialog(this))->show(); });
    tools->addSeparator();
    agentAccessAction_ = tools->addAction(tr("Let &agents control MMOD (mmod-cli / MCP)"));
    agentAccessAction_->setObjectName(QStringLiteral("agentAccessAction"));
    agentAccessAction_->setCheckable(true);
    connect(agentAccessAction_, &QAction::toggled, this, [this](bool on) {
        if (on != agentAccess()) setAgentAccess(on);
    });
    followAgentsAction_ = tools->addAction(tr("&Follow agents in the tabs"));
    followAgentsAction_->setObjectName(QStringLiteral("followAgentsAction"));
    followAgentsAction_->setToolTip(tr("Switch to the Scanner, Unreal, Godot or Memory tab to show what an agent is doing"));
    followAgentsAction_->setCheckable(true);
    followAgentsAction_->setChecked(QSettings().value("agents/follow", true).toBool());
    connect(followAgentsAction_, &QAction::toggled, this, [](bool on) { QSettings().setValue("agents/follow", on); });

    auto* view = menuBar()->addMenu(tr("&View"));
    auto* themeMenu = view->addMenu(tr("&Theme"));
    auto* themeGroup = new QActionGroup(this);
    const QString current = QSettings().value("ui/theme", defaultThemeId()).toString();
    for (const auto& theme : themes()) {
        auto* action = themeMenu->addAction(theme.name);
        action->setCheckable(true);
        action->setChecked(theme.id == current);
        themeGroup->addAction(action);
        connect(action, &QAction::triggered, this, [this, id = theme.id, name = theme.name] {
            applyTheme(id);
            QSettings().setValue("ui/theme", id);
            log(tr("Theme: %1").arg(name));
        });
    }
    view->addSeparator();
    for (auto* dock : docks_) view->addAction(dock->toggleViewAction());
    view->addSeparator();
    view->addAction(tr("&Reset layout"), this, [this] { restoreState(defaultState_, kLayoutVersion); });

    auto* help = menuBar()->addMenu(tr("&Help"));
    auto* guide = help->addAction(tr("&Getting started"), this, &MainWindow::showGettingStarted);
    guide->setObjectName(QStringLiteral("gettingStartedAction"));
    auto* practice = help->addAction(tr("Open the &practice program"), this, [this] {
        QString error;
        if (!openPracticeProgram(&error)) QMessageBox::warning(this, tr("Practice program"), error);
    });
    practice->setObjectName(QStringLiteral("practiceAction"));
    auto* diagnose = help->addAction(tr("&Diagnose this game…"), this, [this] {
        // What MMOD can do in the attached game, and why not where it can't.
        QDialog dialog(this);
        dialog.setWindowTitle(tr("Diagnose this game"));
        dialog.resize(760, 520);
        auto* layout = new QVBoxLayout(&dialog);
        auto* text = new QPlainTextEdit(assistantPanel_->toolbox()->diagnose());
        text->setObjectName(QStringLiteral("diagnosisText"));
        text->setReadOnly(true);
        layout->addWidget(text);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
        auto* copy = buttons->addButton(tr("Copy"), QDialogButtonBox::ActionRole);
        connect(copy, &QPushButton::clicked, text, [text] { QGuiApplication::clipboard()->setText(text->toPlainText()); });
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout->addWidget(buttons);
        dialog.exec();
    });
    diagnose->setObjectName(QStringLiteral("diagnoseAction"));
    diagnose->setToolTip(tr("What MMOD can do in the attached game, and why not where it can't"));
    help->addSeparator();
    auto* updates = help->addAction(tr("Check for &updates…"), this, [this] { checkForUpdates(true); });
    updates->setObjectName(QStringLiteral("checkUpdatesAction"));
    updates->setToolTip(tr("Ask GitHub which MMOD version is the latest (nothing about you is sent)"));
    auto* updatesAtStart = help->addAction(tr("Check for updates when MMOD starts"));
    updatesAtStart->setObjectName(QStringLiteral("checkUpdatesAtStartAction"));
    updatesAtStart->setCheckable(true);
    updatesAtStart->setChecked(QSettings().value("updates/checkAtStart", false).toBool());
    connect(updatesAtStart, &QAction::toggled, this, [](bool on) { QSettings().setValue("updates/checkAtStart", on); });
    if (updatesAtStart->isChecked()) QTimer::singleShot(3000, this, [this] { checkForUpdates(false); });
    help->addSeparator();
    help->addAction(tr("&About MMOD"), this, [this] {
        QMessageBox box(this);
        box.setWindowTitle(tr("About MMOD"));
        box.setText(tr("<b>MMOD %1</b><br>Game modding and runtime-analysis tool "
                       "for single-player and offline games.")
                        .arg(QApplication::applicationVersion()));
        const QPixmap logo(QStringLiteral(":/mmod-logo.png"));  // built into MMOD.exe
        if (!logo.isNull()) box.setIconPixmap(logo.scaledToWidth(200, Qt::SmoothTransformation));
        box.exec();
    });
}

void MainWindow::checkForUpdates(bool interactive) {
    if (!updateChecker_) {
        updateChecker_ = new UpdateChecker(this);
        connect(updateChecker_, &UpdateChecker::finished, this,
                [this](bool ok, const QString& latest, const QUrl& page, const QString& error) {
                    const QString current = QStringLiteral(MMOD_VERSION);
                    const bool newer = ok && isNewerVersion(latest, current);
                    if (!ok) {
                        lastUpdateMessage_ = tr("Couldn't check for updates: %1").arg(error);
                    } else if (newer) {
                        lastUpdateMessage_ = tr("MMOD %1 is out (you have %2): %3").arg(latest, current, page.toString());
                    } else {
                        lastUpdateMessage_ = tr("MMOD %1 is the latest version.").arg(current);
                    }
                    log(lastUpdateMessage_);
                    if (newer) statusBar()->showMessage(tr("MMOD %1 is out. Help > Check for updates.").arg(latest));
                    if (!updateInteractive_) return;
                    updateInteractive_ = false;
                    if (!newer) {
                        QMessageBox::information(this, tr("Updates"), lastUpdateMessage_);
                        return;
                    }
                    QMessageBox box(QMessageBox::Information, tr("Updates"),
                                    tr("MMOD %1 is out (you have %2).").arg(latest, current), QMessageBox::Close, this);
                    box.setObjectName(QStringLiteral("updateBox"));
                    auto* install = box.addButton(tr("Download and install"), QMessageBox::AcceptRole);
                    install->setObjectName(QStringLiteral("updateInstallButton"));
                    auto* open = box.addButton(tr("Open the release page"), QMessageBox::ActionRole);
                    open->setObjectName(QStringLiteral("updatePageButton"));
                    box.exec();
                    if (box.clickedButton() == open) QDesktopServices::openUrl(page);
                    if (box.clickedButton() == install) installUpdate();
                });
    }
    updateInteractive_ = updateInteractive_ || interactive;
    updateChecker_->check();
}

void MainWindow::installUpdate() {
    namespace up = mmod::app::updater;
    QString error;
    const auto release = updateChecker_ ? up::parseRelease(updateChecker_->lastRelease(), &error) : std::nullopt;
    const QUrl page = release && release->page.isValid() ? release->page : QUrl(QStringLiteral("https://github.com/Wverit/MMOD/releases/latest"));
    auto refuse = [&](const QString& why) {
        lastUpdateMessage_ = why;
        log(why);
        QMessageBox box(QMessageBox::Information, tr("Updates"), why, QMessageBox::Close, this);
        box.setObjectName(QStringLiteral("updateRefusedBox"));
        auto* open = box.addButton(tr("Open the release page"), QMessageBox::AcceptRole);
        box.exec();
        if (box.clickedButton() == open) QDesktopServices::openUrl(page);
    };
    if (!release) return refuse(error.isEmpty() ? tr("Check for updates first.") : error);
    if (!isNewerVersion(release->version, QStringLiteral(MMOD_VERSION))) return refuse(tr("MMOD %1 is the latest version.").arg(MMOD_VERSION));
    if (const QString why = up::cannotUpdateIn(QCoreApplication::applicationDirPath()); !why.isEmpty()) return refuse(why);

    const QString folder = QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
                               .filePath(QStringLiteral("update/%1-%2").arg(release->version).arg(QDateTime::currentSecsSinceEpoch()));
    auto* progress = new QProgressDialog(tr("Downloading MMOD %1...").arg(release->version), tr("Cancel"), 0, 0, this);
    progress->setObjectName(QStringLiteral("updateProgress"));
    progress->setWindowTitle(tr("Updates"));
    progress->setMinimumDuration(0);
    progress->setAutoClose(false);
    progress->setAutoReset(false);
    auto* downloader = new up::Downloader(this);
    connect(downloader, &up::Downloader::progress, progress, [progress](qint64 got, qint64 total) {
        if (total > 0) progress->setMaximum(static_cast<int>(total / 1024));
        progress->setValue(static_cast<int>(got / 1024));
    });
    connect(progress, &QProgressDialog::canceled, downloader, &up::Downloader::cancel);
    const QString version = release->version;
    connect(downloader, &up::Downloader::finished, this, [this, progress, downloader, folder, version](bool ok, const QString& result) {
        progress->deleteLater();
        downloader->deleteLater();
        if (!ok) {
            QDir(folder).removeRecursively();
            lastUpdateMessage_ = tr("MMOD wasn't updated: %1").arg(result);
            log(lastUpdateMessage_);
            if (result != tr("Stopped.")) QMessageBox::warning(this, tr("Updates"), lastUpdateMessage_);
            return;
        }
        lastUpdateMessage_ = tr("MMOD %1 is downloaded.").arg(version);
        log(lastUpdateMessage_);
        QMessageBox box(QMessageBox::Question, tr("Updates"),
                        tr("MMOD %1 is downloaded, and its SHA-256 matches the one published with the release (so the "
                           "download isn't damaged). Install it now? MMOD closes (detaching from the game, and stopping "
                           "frozen values), puts the new version in its folder and starts again. If anything goes wrong, "
                           "the old version is put back.")
                            .arg(version),
                        QMessageBox::NoButton, this);
        box.setObjectName(QStringLiteral("updateReadyBox"));
        auto* now = box.addButton(tr("Install and restart"), QMessageBox::AcceptRole);
        now->setObjectName(QStringLiteral("updateRestartButton"));
        box.addButton(tr("Not now"), QMessageBox::RejectRole);
        box.exec();
        if (box.clickedButton() != now) {
            QDir(folder).removeRecursively();
            return;
        }
        if (!close()) return;  // e.g. the project wasn't saved and the user said Cancel
        const QString pid = QString::number(QCoreApplication::applicationPid());
        if (!QProcess::startDetached(QDir(result).filePath(QStringLiteral("MMOD.exe")),
                                     {QStringLiteral("--finish-update"), QDir::toNativeSeparators(QCoreApplication::applicationDirPath()), pid, version},
                                     result)) {
            QMessageBox::warning(nullptr, tr("Updates"), tr("The new version couldn't be started, so MMOD wasn't updated."));
            return;
        }
        QCoreApplication::quit();
    });
    downloader->start(*release, folder);
}

void MainWindow::buildToolbar() {
    auto* toolbar = addToolBar(tr("Main"));
    toolbar->setObjectName(QStringLiteral("mainToolbar"));
    toolbar->setMovable(false);
    toolbar->addAction(refreshAction_);
    toolbar->addAction(attachAction_);
    toolbar->addAction(detachAction_);
    toolbar->addSeparator();

    search_ = new QLineEdit(toolbar);
    search_->setObjectName(QStringLiteral("searchBox"));
    search_->setPlaceholderText(tr("Search processes and modules (Ctrl+F)"));
    search_->setClearButtonEnabled(true);
    search_->setMaximumWidth(420);
    toolbar->addWidget(search_);
    connect(search_, &QLineEdit::textChanged, this, [this](const QString& text) {
        // Searching for a game that was just started: look for new processes first.
        if (processView_->isVisible()) updateProcesses(false);
        processProxy_->setFilterFixedString(text);
        moduleProxy_->setFilterFixedString(text);
    });

    // The game's speed: Unreal's world time dilation, or the speedhack (the game's clocks).
    auto* spacer = new QWidget(toolbar);
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    toolbar->addWidget(spacer);
    speedBox_ = new QWidget(toolbar);
    speedBox_->setObjectName(QStringLiteral("gameSpeedBox"));
    auto* speedLayout = new QHBoxLayout(speedBox_);
    speedLayout->setContentsMargins(0, 0, 8, 0);
    speedLayout->addWidget(new QLabel(tr("Game speed:")));
    speedSpin_ = new QDoubleSpinBox(speedBox_);
    speedSpin_->setObjectName(QStringLiteral("gameSpeedSpin"));
    speedSpin_->setRange(mmod::unreal::kMinGameSpeed, mmod::unreal::kMaxGameSpeed);
    speedSpin_->setDecimals(2);
    speedSpin_->setSingleStep(0.25);
    speedSpin_->setSuffix(QStringLiteral("x"));
    speedSpin_->setValue(1.0);
    speedSpin_->setKeyboardTracking(false);
    speedMethod_ = new QComboBox(speedBox_);
    speedMethod_->setObjectName(QStringLiteral("gameSpeedMethod"));
    speedMethod_->addItem(tr("World time"));
    speedMethod_->addItem(tr("Game clock"));
    speedMethod_->addItem(tr("Your character"));
    speedMethod_->setToolTip(tr("World time: Unreal's time dilation (resets when a new map loads).\n"
                                "Game clock: the speedhack, through MMOD's helper in the game (any game without "
                                "anti-cheat).\n"
                                "Your character: only the player character moves and animates faster; the world, "
                                "enemies and timers stay normal (until the character is replaced)."));
    speedMethod_->hide();
    connect(speedMethod_, &QComboBox::currentIndexChanged, this, [this] { refreshGameSpeed(); });
    auto* normal = new QPushButton(tr("Normal"), speedBox_);
    normal->setObjectName(QStringLiteral("gameSpeedNormalButton"));
    speedLayout->addWidget(speedMethod_);
    speedLayout->addWidget(speedSpin_);
    speedLayout->addWidget(normal);
    toolbar->addWidget(speedBox_);
    speedBox_->hide();
    connect(normal, &QPushButton::clicked, this, [this] { speedSpin_->setValue(1.0); });
    connect(speedSpin_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        if (!speedSpin_->property("userChange").toBool()) return;  // set by refreshGameSpeed()
        if (!process_) return;
        if (unrealPanel_->reader() && speedMethod_->currentIndex() == 2) {
            QString error;
            if (setCharacterSpeed(value, &error)) {
                log(tr("Your character runs at %1x.").arg(value));
            } else {
                log(tr("Couldn't set the character's speed: %1").arg(error));
                QMessageBox::warning(this, tr("Character speed"), error);
                refreshGameSpeed();
            }
            return;
        }
        const bool clock = !unrealPanel_->reader() || speedMethod_->currentIndex() == 1;
        if (clock && !clockConfirmed_ && !gameClock_->active() && value != 1.0) {
            const auto answer = QMessageBox::question(
                this, tr("Game clock speed"),
                tr("To change the speed of the game's clock, MMOD loads its small helper (MMOD-Helper.dll) into %1. "
                   "It's refused if anti-cheat is running in the game. Only do this with single-player games.\n\n"
                   "Continue?")
                    .arg(QString::fromStdWString(process_->name())));
            if (answer != QMessageBox::Yes) {
                refreshGameSpeed();
                return;
            }
            clockConfirmed_ = true;
        }
        QString error;
        if (setGameSpeed(value, clock, &error)) {
            log(clock ? tr("The game's clock runs at %1x.").arg(value) : tr("Game speed set to %1x.").arg(value));
        } else {
            log(tr("Couldn't set the game speed: %1").arg(error));
            QMessageBox::warning(this, tr("Game speed"), error);
            refreshGameSpeed();
        }
    });
    speedSpin_->setProperty("userChange", true);

    auto* focusSearch = new QAction(this);
    focusSearch->setShortcut(QKeySequence::Find);
    connect(focusSearch, &QAction::triggered, this, [this] {
        search_->setFocus();
        search_->selectAll();
    });
    addAction(focusSearch);
}

PointerScanDialog* MainWindow::showPointerScanner(quint64 target, mmod::ValueType type, int length) {
    if (!pointerDialog_) {
        pointerDialog_ = new PointerScanDialog(this);
        pointerDialog_->setProcess(process_ ? &*process_ : nullptr);
        connect(pointerDialog_, &PointerScanDialog::logMessage, this, &MainWindow::log);
        connect(pointerDialog_, &PointerScanDialog::addPaths, this,
                [this](const QList<mmod::PointerPath>& paths, mmod::ValueType t, int len) {
                    auto* model = addressPanel_->model();
                    const int first = model->rowCount();
                    // The new entries: found by the game's code too, if the scanner says so.
                    const auto survive = qScopeGuard([this, model, first] {
                        if (!pointerDialog_->surviveUpdates()) return;
                        int made = 0;
                        QString why;
                        for (int row = first; row < model->rowCount(); ++row) made += model->addSignatures(row, &why) > 0 ? 1 : 0;
                        const int added = model->rowCount() - first;
                        if (added == 0) return;
                        log(made == added ? tr("The new entries survive game updates too (found by the game's code).")
                                          : tr("%1 of %2 new entries survive game updates; the others: %3").arg(made).arg(added).arg(why));
                    });
                    if (paths.size() > 1) {
                        QMessageBox ask(QMessageBox::Question, tr("Add to address list"),
                                        tr("Add the %n chains as one entry? The first is used, the others are its "
                                           "backups: the address most of them agree on is used, so the entry keeps "
                                           "working if one of them breaks.",
                                           nullptr, static_cast<int>(paths.size())),
                                        QMessageBox::NoButton, pointerDialog_);
                        auto* one = ask.addButton(tr("One entry with backups"), QMessageBox::AcceptRole);
                        auto* each = ask.addButton(tr("One entry each"), QMessageBox::NoRole);
                        ask.addButton(QMessageBox::Cancel);
                        ask.exec();
                        if (ask.clickedButton() == one) {
                            addressPanel_->addWithBackups(paths, t, len, tr("Pointer"));
                            return;
                        }
                        if (ask.clickedButton() != each) return;
                    }
                    for (const auto& path : paths) addressPanel_->addPath(path, t, len, tr("Pointer"));
                });
    }
    if (target) pointerDialog_->setTarget(target, type, length);
    pointerDialog_->show();
    pointerDialog_->raise();
    pointerDialog_->activateWindow();
    return pointerDialog_;
}

// ---- Agents (mmod-cli / MCP) ------------------------------------------------------------

bool MainWindow::agentAccess() const {
    return agentServer_ && agentServer_->isListening();
}

void MainWindow::setAgentAccess(bool enabled) {
    QSettings().setValue("agents/enabled", enabled);
    if (agentAccessAction_) {
        const QSignalBlocker block(agentAccessAction_);
        agentAccessAction_->setChecked(enabled);
    }
    if (!enabled) {
        if (agentServer_->isListening()) log(tr("Agent access switched off."));
        agentServer_->close();
        agentPanel_->setAccessEnabled(false);
        return;
    }
    if (agentServer_->isListening()) return;

    const QString name = service::pipeName();
    QString note;
    if (const auto who = service::whoIsServing(name)) {
        if (*who == QLatin1String("window")) {
            note = tr("Another MMOD window is already serving agents, so this one isn't.");
            agentPanel_->setAccessEnabled(false, note);
            log(note);
            return;
        }
        // The hidden background service: take over, so agents' work is visible here.
        QString ignored;
        service::Client(name).request({{"cmd", "shutdown"}}, &ignored, false);
        for (int i = 0; i < 30 && service::whoIsServing(name); ++i) QThread::msleep(100);
        note = tr("Took over from the hidden mmod-cli service (its scan results and frozen values were released).");
    }
    QString error;
    if (!agentServer_->listen(name, &error)) {
        agentPanel_->setAccessEnabled(false, tr("Couldn't start: %1").arg(error));
        log(tr("Couldn't start serving agents: %1").arg(error));
        return;
    }
    agentPanel_->setAccessEnabled(true, note);
    if (!note.isEmpty()) log(note);
}

ai::ToolResult MainWindow::hostAttach(std::uint32_t pid) {
    const bool already = process_ && process_->pid() == pid;
    QString error;
    if (!attachTo(pid, false, &error)) return {error, true};
    if (!already) {
        // Wait for the Unreal check (in the background), so the agent's next command can use
        // Unreal paths. The window stays responsive meanwhile.
        QEventLoop loop;
        QTimer timeout;
        timeout.setSingleShot(true);
        connect(unrealPanel_, &UnrealPanel::checkFinished, &loop, &QEventLoop::quit);
        connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
        timeout.start(20000);
        loop.exec();
    }
    QString text = tr("Attached to %1 (PID %2) in MMOD's window.").arg(QString::fromStdWString(process_->name())).arg(pid);
    if (unityPanel_->isUnityGame()) {
        text += tr(" A Unity game: mono_connect reads its C# classes.");
    } else if (std::string version; !unrealPanel_->isReady() && mmod::godot::is_godot(*process_, mmod::ModuleMap(process_->modules()), &version)) {
        text += tr(" A Godot %1 game: godot_tree shows its scene tree, godot_describe a node's script variables (godot: paths).").arg(QString::fromStdString(version));
    } else if (!unrealPanel_->isReady() && mmod::unreal::named_like_unreal(*process_)) {
        text += tr(" It looks like %1 (%2); use the memory scanner.").arg(tr("an Unreal Engine game MMOD can't read (a custom engine build, or a version it doesn't know)"), unrealPanel_->lastError());
    } else if (!unrealPanel_->isReady()) {
        text += tr(" Not an Unreal Engine, Unity or Godot game MMOD knows; use the memory scanner.");
    }
    return {text};
}

ai::ToolResult MainWindow::hostDetach() {
    if (!process_) return {tr("Not attached.")};
    const QString name = QString::fromStdWString(process_->name());
    detach();
    return {tr("Detached from %1.").arg(name)};
}

ai::ToolResult MainWindow::hostOpenProject(const QString& path) {
    if (addressPanel_->model()->isModified()) {
        return {tr("The address list in MMOD's window has unsaved changes. Save them first (save_project) or ask "
                   "the user."),
                true};
    }
    QString error;
    if (!openProject(path, &error)) return {error, true};
    if (!lastImportReport_.isEmpty()) return {lastImportReport_.join(QLatin1Char('\n'))};
    return {tr("Opened %1 in MMOD's window: %2 entries.")
                .arg(QDir::toNativeSeparators(projectPath_))
                .arg(addressPanel_->model()->rowCount())};
}

ai::ToolResult MainWindow::hostSaveProject(const QString& path) {
    QString error;
    if (!saveProject(path, &error)) return {error, true};
    return {tr("Saved %1 entries to %2.").arg(addressPanel_->model()->rowCount()).arg(QDir::toNativeSeparators(projectPath_))};
}

void MainWindow::agentCommandStarted(const QString& client, const QString& tool, const QJsonObject& input) {
    // After a quiet spell (or for anything that changes the game), bring the panel forward.
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - lastAgentCommand_ > 60'000 || service::Session::changesGame(tool)) {
        agentDock_->show();
        agentDock_->raise();
    }
    lastAgentCommand_ = now;
    agentPanel_->commandStarted(client, tool, input);
    if (tool == QLatin1String("scan_first") || tool == QLatin1String("scan_next")) {
        if (scanPanel_->busyReason().isEmpty()) scanPanel_->externalScanStarted(tr("An agent (%1)").arg(client));
    }
    statusBar()->showMessage(tr("Agent (%1): %2 %3…").arg(client, tool, describeInput(input)));
    statusBar()->repaint();
}

void MainWindow::agentCommandFinished(const service::Activity& activity) {
    lastAgentCommand_ = QDateTime::currentMSecsSinceEpoch();
    agentPanel_->commandFinished(activity);
    followAgent(activity);
    log(tr("Agent (%1): %2 %3 → %4%5")
            .arg(activity.client, activity.tool, describeInput(activity.input), activity.result.section('\n', 0, 0))
            .arg(activity.isError ? tr(" [problem]") : QString()));
    statusBar()->showMessage(tr("Agent (%1): %2 done.").arg(activity.client, activity.tool), 5000);
}

// ---- Projects -------------------------------------------------------------------------

void MainWindow::newProject() {
    addressPanel_->model()->setEntries({});
    dissectPanel_->loadLayoutsJson({});
    scriptsPanel_->loadScriptsJson({});
    FunctionNotes::instance().clear();
    UserTypes::instance().clear();
    CSharpNames::instance().clear();
    projectExtras_ = {};
    addressPanel_->model()->setModified(false);
    projectPath_.clear();
    updateTitle();
}

bool MainWindow::openProject(const QString& path, QString* error) {
    lastImportReport_.clear();
    if (path.endsWith(QLatin1String(".ct"), Qt::CaseInsensitive)) return openCheatTable(path, error);
    QString problem;
    QString processName;
    QJsonObject extras;
    if (readProjectFile(path, addressPanel_->model(), &processName, &problem, &extras)) {
        lastProcessName_ = processName;
        QString layoutProblem;
        if (!dissectPanel_->loadLayoutsJson(extras.value(QStringLiteral("structs")).toArray(), &layoutProblem)) {
            log(layoutProblem);
        }
        extras.remove(QStringLiteral("structs"));
        scriptsPanel_->loadScriptsJson(extras.value(QStringLiteral("scripts")).toArray());
        extras.remove(QStringLiteral("scripts"));
        FunctionNotes::instance().fromJson(extras.value(QStringLiteral("functions")).toArray());
        extras.remove(QStringLiteral("functions"));
        UserTypes::instance().fromJson(extras.value(QStringLiteral("types")).toObject());
        extras.remove(QStringLiteral("types"));
        CSharpNames::instance().fromJson(extras.value(QStringLiteral("names")).toObject());
        extras.remove(QStringLiteral("names"));
        projectExtras_ = extras;
    } else {
        log(problem);
        if (error) *error = problem;
        return false;
    }

    projectPath_ = QFileInfo(path).absoluteFilePath();
    addressPanel_->model()->setModified(false);
    addRecentProject(projectPath_);
    updateTitle();
    log(tr("Opened %1 (%n address(es)).", nullptr, addressPanel_->model()->rowCount())
            .arg(QDir::toNativeSeparators(projectPath_)));
    if (!process_ && !lastProcessName_.isEmpty()) {
        log(tr("This project is for %1. Attach to it to see the values.").arg(lastProcessName_));
    }
    return true;
}

bool MainWindow::openCheatTable(const QString& path, QString* error) {
    const QString name = QFileInfo(path).fileName();
    QFile file(path);
    CheatTableImport table;
    QString problem;
    if (!file.open(QIODevice::ReadOnly)) {
        problem = tr("Can't open %1: %2").arg(QDir::toNativeSeparators(path), file.errorString());
    } else if (!readCheatTable(file.readAll(), &table, &problem)) {
        problem = tr("%1: %2").arg(name, problem);
    }
    if (!problem.isEmpty()) {
        log(problem);
        if (error) *error = problem;
        return false;
    }
    // Like opening a project: the table's entries and scripts replace what's there. Nothing in it
    // runs: scripts come in switched off and nothing is frozen.
    QString ignored;
    addressPanel_->model()->fromJson(QJsonArray(), &ignored);
    for (const auto& entry : table.entries) addressPanel_->model()->addEntry(entry);
    QJsonArray scripts;
    for (const auto& s : table.scripts) scripts.append(QJsonObject{{"name", s.name}, {"text", s.text}});
    scriptsPanel_->loadScriptsJson(scripts);
    // Nothing from the previous project carries over into this one.
    QString layoutProblem;
    dissectPanel_->loadLayoutsJson(QJsonArray(), &layoutProblem);
    FunctionNotes::instance().fromJson(QJsonArray());
    UserTypes::instance().clear();
    CSharpNames::instance().fromJson(QJsonObject());
    projectExtras_ = QJsonObject();
    lastProcessName_.clear();
    projectPath_.clear();  // saving asks where to keep it as an MMOD project
    addressPanel_->model()->setModified(true);
    updateTitle();

    lastImportReport_.append(tr("Opened the Cheat Engine table %1: %n value(s) in the address list", nullptr,
                                static_cast<int>(table.entries.size()))
                                 .arg(name) +
                             tr(" and %n Auto Assembler script(s) in the Scripts tab (switched off).", nullptr,
                                static_cast<int>(table.scripts.size())) +
                             (table.skipped.isEmpty() ? QString()
                                                      : tr(" %n thing(s) weren't brought over (see details).", nullptr,
                                                           static_cast<int>(table.skipped.size()))) +
                             tr(" Save it to keep it as an MMOD project."));
    for (const auto& s : table.skipped) lastImportReport_.append(tr("Not brought over: %1").arg(s));
    for (const auto& n : table.notes) lastImportReport_.append(n);
    for (const auto& line : lastImportReport_) log(line);
    return true;
}

bool MainWindow::saveProject(const QString& path, QString* error) {
    if (process_) lastProcessName_ = QString::fromStdWString(process_->name());
    QString problem;
    QJsonObject extras = projectExtras_;
    const QJsonArray layouts = dissectPanel_->layoutsJson();
    if (!layouts.isEmpty()) extras[QStringLiteral("structs")] = layouts;
    const QJsonArray scripts = scriptsPanel_->scriptsJson();
    if (!scripts.isEmpty()) extras[QStringLiteral("scripts")] = scripts;
    if (FunctionNotes::instance().count() > 0) extras[QStringLiteral("functions")] = FunctionNotes::instance().toJson();
    if (!UserTypes::instance().empty()) extras[QStringLiteral("types")] = UserTypes::instance().toJson();
    if (CSharpNames::instance().count() > 0) extras[QStringLiteral("names")] = CSharpNames::instance().toJson();
    if (!writeProjectFile(path, *addressPanel_->model(), lastProcessName_, &problem, extras)) {
        log(problem);
        if (error) *error = problem;
        return false;
    }
    projectPath_ = QFileInfo(path).absoluteFilePath();
    addressPanel_->model()->setModified(false);
    addRecentProject(projectPath_);
    updateTitle();
    log(tr("Saved %1.").arg(QDir::toNativeSeparators(projectPath_)));
    return true;
}

void MainWindow::exportTrainerAction() {
    const QString processName = process_ ? QString::fromStdWString(process_->name()) : lastProcessName_;
    // (Connected to a Unity game, a trainer can be just game functions, added in the dialog.)
    const bool unity = process_ && MonoLink::instance().client(process_->pid());
    if (addressPanel_->model()->rowCount() == 0 && scriptsPanel_->scripts().isEmpty() && !unity) {
        QMessageBox::information(this, tr("Export trainer"),
                                 tr("A trainer is made from the address list and the Scripts tab, and both are empty. "
                                    "Find a value first (Scanner tab), or write a script."));
        return;
    }
    ExportTrainerDialog dialog(*addressPanel_->model(), scriptsPanel_->scripts(), processName, this);
    dialog.setGame(process_ ? process_->pid() : 0);
    const QJsonObject before = projectExtras_.value(QStringLiteral("trainer")).toObject();
    dialog.applySettings(before);
    const QJsonObject start = dialog.settings();
    dialog.exec();
    // Kept with the project (exported or not), so the next export starts from here.
    const QJsonObject after = dialog.settings();
    if (after != start) {
        projectExtras_[QStringLiteral("trainer")] = after;
        addressPanel_->model()->setModified(true);
        updateTitle();
    }
}

void MainWindow::newProjectAction() {
    if (maybeSave()) newProject();
}

void MainWindow::openProjectAction() {
    if (!maybeSave()) return;
    const QString start = projectPath_.isEmpty()
                              ? QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)
                              : QFileInfo(projectPath_).absolutePath();
    const QString path = QFileDialog::getOpenFileName(this, tr("Open Project"), start, tr(kOpenFilter));
    if (path.isEmpty()) return;
    QString error;
    if (!openProject(path, &error)) {
        QMessageBox::warning(this, tr("Open Project"), error);
    } else if (!lastImportReport_.isEmpty()) {
        QMessageBox box(QMessageBox::Information, tr("Cheat Engine table"), lastImportReport_.first(), QMessageBox::Ok, this);
        box.setObjectName(QStringLiteral("cheatTableReport"));
        if (lastImportReport_.size() > 1) box.setDetailedText(lastImportReport_.mid(1).join(QLatin1Char('\n')));
        box.exec();
    }
}

bool MainWindow::saveProjectAction() {
    if (projectPath_.isEmpty()) return saveProjectAsAction();
    QString error;
    if (saveProject(projectPath_, &error)) return true;
    QMessageBox::warning(this, tr("Save Project"), error);
    return false;
}

bool MainWindow::saveProjectAsAction() {
    QString suggested = projectPath_;
    if (suggested.isEmpty()) {
        QString name = lastProcessName_;
        if (process_) name = QString::fromStdWString(process_->name());
        name = QFileInfo(name).completeBaseName();
        if (name.isEmpty()) name = QStringLiteral("project");
        suggested = QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation))
                        .filePath(name + QStringLiteral(".mmod"));
    }
    const QString path = QFileDialog::getSaveFileName(this, tr("Save Project As"), suggested, tr(kProjectFilter));
    if (path.isEmpty()) return false;
    QString error;
    if (saveProject(path, &error)) return true;
    QMessageBox::warning(this, tr("Save Project"), error);
    return false;
}

bool MainWindow::maybeSave() {
    if (!addressPanel_->model()->isModified()) return true;
    const auto answer = QMessageBox::question(
        this, tr("Unsaved changes"), tr("Save the changes to the address list first?"),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
    if (answer == QMessageBox::Cancel) return false;
    if (answer == QMessageBox::Save) return saveProjectAction();
    return true;
}

void MainWindow::addRecentProject(const QString& path) {
    QSettings settings;
    QStringList recent = settings.value("projects/recent").toStringList();
    recent.removeAll(path);
    recent.prepend(path);
    while (recent.size() > kMaxRecent) recent.removeLast();
    settings.setValue("projects/recent", recent);
    updateRecentMenu();
}

void MainWindow::updateRecentMenu() {
    recentMenu_->clear();
    const QStringList recent = QSettings().value("projects/recent").toStringList();
    for (const QString& path : recent) {
        recentMenu_->addAction(QDir::toNativeSeparators(path), this, [this, path] {
            if (!maybeSave()) return;
            QString error;
            if (!openProject(path, &error)) QMessageBox::warning(this, tr("Open Project"), error);
        });
    }
    recentMenu_->setEnabled(!recent.isEmpty());
}

// ---- Processes ------------------------------------------------------------------------

void MainWindow::refreshProcesses() {
    updateProcesses(true);
}

void MainWindow::updateProcesses(bool report) {
    const auto keep = selectedPid();

    std::vector<mmod::ProcessInfo> processes;
    try {
        processes = mmod::list_processes();
    } catch (const std::system_error& e) {
        if (report) log(tr("Could not list processes: %1").arg(QString::fromLocal8Bit(e.what())));
        return;
    }

    // What should be listed, by PID (with its name and path: a PID can be reused by a new process).
    const bool hideSystem = hideSystemCheck_->isChecked();
    QHash<quint32, const mmod::ProcessInfo*> wanted;
    for (const auto& p : processes) {
        if (hideSystem && p.is_system) continue;
        wanted.insert(p.pid, &p);
    }
    // Rows that are gone (or whose PID now belongs to another program) go; the rest stay as they are.
    QSet<quint32> listed;
    for (int row = processModel_->rowCount() - 1; row >= 0; --row) {
        const auto pid = processModel_->item(row, 0)->data(kPidRole).toUInt();
        const auto it = wanted.constFind(pid);
        const bool same = it != wanted.constEnd() &&
                          processModel_->item(row, 0)->text() == QString::fromStdWString((*it)->name) &&
                          processModel_->item(row, 3)->text() == QString::fromStdWString((*it)->path);
        if (same) {
            listed.insert(pid);
        } else {
            processModel_->removeRow(row);
        }
    }
    QFileIconProvider iconProvider;
    QHash<QString, QIcon> icons;
    bool added = false;
    for (const auto& p : processes) {
        if (!wanted.contains(p.pid) || listed.contains(p.pid)) continue;
        const QString name = QString::fromStdWString(p.name);
        const QString path = QString::fromStdWString(p.path);

        auto* nameCell = cell(name, name.toLower());
        nameCell->setData(p.pid, kPidRole);
        if (!path.isEmpty()) {
            auto icon = icons.find(path);
            if (icon == icons.end()) icon = icons.insert(path, iconProvider.icon(QFileInfo(path)));
            nameCell->setIcon(*icon);
        }
        processModel_->appendRow({
            nameCell,
            cell(QString::number(p.pid), p.pid),
            cell(p.is64bit ? QStringLiteral("x64") : QStringLiteral("x86"), p.is64bit),
            cell(path, path.toLower()),
        });
        added = true;
    }

    if (!report) return;  // quiet updates leave the columns and the selection as they are
    if (added) processView_->resizeColumnsToContents();
    if (keep) {
        for (int row = 0; row < processProxy_->rowCount(); ++row) {
            if (processProxy_->index(row, 0).data(kPidRole).toUInt() == *keep) {
                processView_->selectRow(row);
                break;
            }
        }
    }
    log(hideSystem ? tr("Found %1 processes (%2 shown; Windows components and services hidden).")
                         .arg(processes.size())
                         .arg(processModel_->rowCount())
                   : tr("Found %1 processes.").arg(processes.size()));
}

std::optional<std::uint32_t> MainWindow::selectedPid() const {
    const auto rows = processView_->selectionModel()->selectedRows(0);
    if (rows.isEmpty()) return std::nullopt;
    return rows.first().data(kPidRole).toUInt();
}

void MainWindow::attachSelected() {
    if (const auto pid = selectedPid()) attachTo(*pid);
}

bool MainWindow::attachTo(std::uint32_t pid, bool interactive, QString* error) {
    if (process_ && process_->pid() == pid) {
        log(tr("Already attached to PID %1.").arg(pid));
        return true;
    }

    mmod::Process opened;
    try {
        opened = mmod::Process::open(pid);
    } catch (const std::system_error& e) {
        const QString reason = QString::fromLocal8Bit(e.what());
        const QString message = tr("MMOD could not open process %1.\n\n%2\n\n"
                                   "Some processes (system services, or games started as administrator) can only "
                                   "be opened when MMOD runs as administrator.")
                                    .arg(pid)
                                    .arg(reason);
        log(tr("Could not attach to PID %1: %2").arg(pid).arg(reason));
        if (error) *error = QString(message).replace("\n\n", " ");
        if (interactive) QMessageBox::warning(this, tr("Could not attach"), message);
        return false;
    }

    detach();
    process_.emplace(std::move(opened));
    lastProcessName_ = QString::fromStdWString(process_->name());
    scanPanel_->setProcess(&*process_);
    refreshModules();
    unrealPanel_->setProcess(&*process_, mmod::ModuleMap(process_->modules()));
    unityPanel_->setProcess(&*process_, mmod::ModuleMap(process_->modules()));
    godotPanel_->setProcess(&*process_, mmod::ModuleMap(process_->modules()));
    decompilePanel_->setProcess(&*process_, mmod::ModuleMap(process_->modules()));
    // Address list entries made from Mono paths wait until they're found again in this game.
    if (MonoLink::instance().client(process_->pid())) {
        emit MonoLink::instance().connected(process_->pid());
    } else {
        int waiting = 0;
        for (int r = 0; r < addressPanel_->model()->rowCount(); ++r) waiting += addressPanel_->model()->entry(r).source.isEmpty() ? 0 : 1;
        if (waiting) {
            log(tr("%n address list entry(s) made from Unity paths will be found again when you press Connect in the "
                   "Unity tab (until then they aren't read or written).", nullptr, waiting));
        }
    }
    memoryPanel_->setProcess(&*process_, mmod::ModuleMap(process_->modules()));
    dissectPanel_->setProcess(&*process_, mmod::ModuleMap(process_->modules()));
    scriptsPanel_->setProcess(&*process_, mmod::ModuleMap(process_->modules()));
    assistantPanel_->toolbox()->setProcess(&*process_, mmod::ModuleMap(process_->modules()));
    agentSession_->setTarget(&*process_, mmod::ModuleMap(process_->modules()));
    // Agents scan with the Scanner tab's scanner, so their scans show up there.
    agentSession_->shareScanner(scanPanel_->sharedScanner(), [this] { return scanPanel_->busyReason(); });
    agentSession_->shareAssembler(scriptsPanel_->assembler());
    assistantPanel_->toolbox()->shareAssembler(scriptsPanel_->assembler());
    agentSession_->shareLua(scriptsPanel_->luaRuntime());
    agentSession_->shareClock(gameClock_);
    gameClock_->setProcess(&*process_);
    clockConfirmed_ = false;
    // Go to the scanner; if this turns out to be an Unreal game, the Unreal tab follows. Unity
    // games go straight to the Unity tab.
    tabs_->setCurrentWidget(unityPanel_->isUnityGame() ? static_cast<QWidget*>(unityPanel_) : scanPanel_);
    autoShowUnreal_ = !unityPanel_->isUnityGame();
    if (pointerDialog_) pointerDialog_->setProcess(&*process_);
    updateOverview();
    updateTitle();
    detachAction_->setEnabled(true);
    aliveTicks_ = 0;
    aliveTimer_->start();

    const QString name = QString::fromStdWString(process_->name());
    statusLabel_->setText(tr("Attached: %1 (PID %2)").arg(name).arg(pid));
    updateEngineTabs();
    log(tr("Attached to %1 (PID %2), %3 modules loaded.")
            .arg(name)
            .arg(pid)
            .arg(moduleModel_->rowCount()));
    return true;
}

void MainWindow::detach() {
    if (!process_) return;
    log(tr("Detached from %1 (PID %2).")
            .arg(QString::fromStdWString(process_->name()))
            .arg(process_->pid()));
    // Everything that uses the handle must let go of it before it closes.
    scanPanel_->setProcess(nullptr);
    addressPanel_->setProcess(nullptr, {});
    unrealPanel_->setProcess(nullptr, {});
    unityPanel_->setProcess(nullptr, {});
    godotPanel_->setProcess(nullptr, {});
    decompilePanel_->setProcess(nullptr, {});
    if (watchDialog_) watchDialog_->close();
    if (debuggerDialog_) debuggerDialog_->close();
    memoryPanel_->setProcess(nullptr, {});
    dissectPanel_->setProcess(nullptr, {});
    scriptsPanel_->setProcess(nullptr, {});
    if (speedBox_) speedBox_->hide();
    assistantPanel_->assistant()->stop();  // a tool may be using the process
    // Edited C# methods get the game's own code back (MMOD couldn't revoke them once detached).
    if (process_->is_running()) {
        if (const int revoked = CSharpEdits::instance().revoke(*process_)) {
            log(tr("Put back the game's own code and values of %n C# edit(s).", nullptr, revoked));
        }
    }
    CSharpEdits::instance().forget(process_->pid());
    // The C# connection: the helper leaves the game too, unless the speedhack still needs it (then
    // the game clock decides, just below).
    MonoLink::instance().disconnect(*process_, !gameClock_->active());
    if (const QString clock = gameClock_->setProcess(nullptr); !clock.isEmpty()) log(clock);
    assistantPanel_->toolbox()->setProcess(nullptr, {});
    agentSession_->setTarget(nullptr, {});
    if (pointerDialog_) pointerDialog_->setProcess(nullptr);  // keeps its results for a rescan
    process_.reset();
    aliveTimer_->stop();
    moduleModel_->setRowCount(0);
    detachAction_->setEnabled(false);
    statusLabel_->setText(tr("Not attached"));
    updateEngineTabs();
    updateOverview();
    updateTitle();
}

void MainWindow::refreshModules() {
    const int previousCount = moduleModel_->rowCount();
    moduleModel_->setRowCount(0);
    if (!process_) return;
    const mmod::ModuleMap map(process_->modules());
    for (const auto& m : map.modules()) {
        const QString name = QString::fromStdWString(m.name);
        const QString path = QString::fromStdWString(m.path);
        moduleModel_->appendRow({
            cell(name, name.toLower()),
            cell(formatAddress(m.base), static_cast<qulonglong>(m.base)),
            cell(formatSize(m.size), static_cast<qulonglong>(m.size)),
            cell(path, path.toLower()),
        });
    }
    // Fit the columns when the list changes (not on every periodic refresh, which would undo
    // a column the user resized).
    if (moduleModel_->rowCount() != previousCount) moduleView_->resizeColumnsToContents();
    scanPanel_->setModules(map);
    addressPanel_->setProcess(&*process_, map);
    unrealPanel_->setModules(map);
    decompilePanel_->setModules(map);
    // A Unity game attached to early, before its Mono runtime loaded.
    if (!unityPanel_->isUnityGame() && mmod::mono::supported(map)) {
        unityPanel_->setProcess(&*process_, map);
        updateEngineTabs();
    }
    memoryPanel_->setModules(map);
    dissectPanel_->setModules(map);
    scriptsPanel_->setModules(map);
    assistantPanel_->toolbox()->setModules(map);
    if (agentSession_) agentSession_->setModules(map);
}

void MainWindow::updateEngineTabs() {
    const bool unreal = !process_ || unrealPanel_->isReady();
    const bool unity = !process_ || unityPanel_->isUnityGame();
    tabs_->setTabVisible(tabs_->indexOf(unrealPanel_), unreal);
    tabs_->setTabVisible(tabs_->indexOf(unityPanel_), unity);
    tabs_->setTabVisible(tabs_->indexOf(godotPanel_), !process_ || godotPanel_->isGodotGame());
    if (!process_) return;
    QStringList engines;
    if (unrealPanel_->isReady()) engines << QString::fromStdString(unrealPanel_->reader()->engine_name());
    if (godotPanel_->isGodotGame()) engines << QString::fromStdString(godotPanel_->reader()->engine_name());
    if (unityPanel_->isUnityGame()) {
        engines << (mmod::mono::present(mmod::ModuleMap(process_->modules())) ? tr("Unity (Mono)") : tr("Unity (IL2CPP)"));
    }
    statusLabel_->setText(tr("Attached: %1 (PID %2)%3")
                              .arg(QString::fromStdWString(process_->name()))
                              .arg(process_->pid())
                              .arg(engines.isEmpty() ? QString() : QStringLiteral(" — ") + engines.join(QStringLiteral(", "))));
}

void MainWindow::updateOverview() {
    if (!process_) {
        for (auto* label : {overviewName_, overviewPid_, overviewPath_, overviewModules_,
                            overviewMemory_, overviewAntiCheat_}) {
            label->setText(QStringLiteral("—"));
        }
        return;
    }

    overviewName_->setText(QString::fromStdWString(process_->name()));
    overviewPid_->setText(QString::number(process_->pid()));
    overviewPath_->setText(QString::fromStdWString(process_->path()));
    overviewModules_->setText(QString::number(moduleModel_->rowCount()));

    quint64 committed = 0;
    quint64 writable = 0;
    const auto regions = process_->regions();
    for (const auto& r : regions) {
        committed += r.size;
        if (r.writable()) writable += r.size;
    }
    overviewMemory_->setText(tr("%1 committed in %2 regions (%3 writable)")
                                 .arg(formatSize(committed))
                                 .arg(regions.size())
                                 .arg(formatSize(writable)));
    const auto findings = mmod::detect_anti_cheat(*process_, mmod::ModuleMap(process_->modules()));
    overviewAntiCheat_->setText(QString::fromStdString(mmod::describe_anti_cheat(findings)));
    overviewAntiCheat_->setStyleSheet(mmod::anti_cheat_running(findings) ? QStringLiteral("color: #e5534b;") : QString());
}

QString MainWindow::testHelper(bool* ok) {
    if (!process_) {
        if (ok) *ok = false;
        return tr("Attach to a game first.");
    }
    const auto result = ai::Toolbox::testHelper(*process_, mmod::ModuleMap(process_->modules()));
    if (ok) *ok = !result.isError;
    log(result.content);
    return result.content;
}

InjectDllDialog* MainWindow::injectDll(const QString& path) {
    if (!process_) return nullptr;
    const QString game = QString::fromStdWString(process_->name());
    auto* dialog = new InjectDllDialog(path, game, process_->pointer_size() == 8, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    const std::uint32_t pid = process_->pid();
    connect(dialog, &QDialog::accepted, this, [this, dialog, pid] {
        if (!process_ || process_->pid() != pid) {
            QMessageBox::warning(this, tr("Inject a DLL"), tr("The game MMOD was attached to has changed. Nothing was loaded."));
            return;
        }
        const auto result = mmod::inject_dll(*process_, mmod::ModuleMap(process_->modules()),
                                             dialog->path().toStdWString(), dialog->check().sha256);
        const QString message = QString::fromStdString(result.message);
        log(tr("Inject a DLL: %1").arg(message));
        if (result.ok) {
            QMessageBox::information(this, tr("Inject a DLL"), message);
        } else {
            QMessageBox::warning(this, tr("Inject a DLL"), message);
        }
    });
    dialog->open();
    return dialog;
}

void MainWindow::updateTitle() {
    QString title = QStringLiteral("MMOD");
    if (process_) {
        title += QStringLiteral(" — %1 (PID %2)")
                     .arg(QString::fromStdWString(process_->name()))
                     .arg(process_->pid());
    }
    if (!projectPath_.isEmpty() || addressPanel_->model()->isModified()) {
        const QString name = projectPath_.isEmpty() ? tr("Untitled") : QFileInfo(projectPath_).fileName();
        title += QStringLiteral(" — ") + name;
        if (addressPanel_->model()->isModified()) title += QLatin1Char('*');
    }
    setWindowTitle(title);
}

void MainWindow::checkProcessAlive() {
    if (!process_) return;
    if (!process_->is_running()) {
        log(tr("%1 has exited.").arg(QString::fromStdWString(process_->name())));
        detach();
        refreshProcesses();
        return;
    }
    // Games load DLLs as they go; pick up new modules every few seconds.
    if (++aliveTicks_ % 5 == 0) {
        const auto count = moduleModel_->rowCount();
        refreshModules();
        if (moduleModel_->rowCount() != count) updateOverview();
    }
    refreshGameSpeed();
}

}  // namespace mmod::app

namespace mmod::app {

DebuggerDialog* MainWindow::startDebugger(quint64 address) {
    if (!process_) return nullptr;
    // Windows allows one debugger per game: close a watch or an earlier debugger first.
    if (watchDialog_) watchDialog_->close();
    if (debuggerDialog_) debuggerDialog_->close();
    auto* dialog = new DebuggerDialog(process_->pid(), mmod::ModuleMap(process_->modules()), address, this);
    connect(dialog, &DebuggerDialog::logMessage, this, &MainWindow::log);
    connect(dialog, &DebuggerDialog::showCodeRequested, this, [this](mmod::Address at) {
        memoryPanel_->showCode(at);
        tabs_->setCurrentWidget(memoryPanel_);
    });
    if (!dialog->started()) log(tr("Couldn't start debugging at %1: %2").arg(formatAddress(address), dialog->startError()));
    else log(tr("Debugging: the game pauses when it reaches %1.").arg(formatAddress(address)));
    debuggerDialog_ = dialog;
    dialog->show();
    return dialog;
}

void MainWindow::showMemory(quint64 address) {
    if (!process_) return;
    memoryPanel_->showMemory(address);
    tabs_->setCurrentWidget(memoryPanel_);
}

AccessWatchDialog* MainWindow::startAccessWatch(quint64 address, int size, mmod::WatchKind kind) {
    if (!process_) return nullptr;
    // Windows allows one debugger per game, so one watch at a time.
    if (watchDialog_) watchDialog_->close();
    if (debuggerDialog_) debuggerDialog_->close();
    auto* dialog = new AccessWatchDialog(process_->pid(), mmod::ModuleMap(process_->modules()), address, size, kind,
                                         unrealPanel_->reader(), this);
    connect(dialog, &AccessWatchDialog::logMessage, this, &MainWindow::log);
    connect(dialog, &AccessWatchDialog::showCodeRequested, this, [this](mmod::Address at) {
        memoryPanel_->showCode(at);
        tabs_->setCurrentWidget(memoryPanel_);
    });
    connect(dialog, &AccessWatchDialog::disableRequested, this, [this, dialog](mmod::Address at) {
        const auto answer = QMessageBox::question(
            dialog, tr("Disable instruction"),
            tr("Replace the instruction at this address with NOPs?\n\nThe game stops doing whatever it does (for "
               "example, draining the value) until you restore it in the Memory tab or restart the game. It can "
               "also make the game misbehave or crash."));
        if (answer != QMessageBox::Yes) return;
        QString error;
        if (!memoryPanel_->disableInstruction(at, &error)) QMessageBox::warning(dialog, tr("Disable instruction"), error);
        memoryPanel_->showCode(at);
    });
    if (!dialog->started()) log(tr("Couldn't watch %1: %2").arg(formatAddress(address), dialog->startError()));
    else log(tr("Watching %1 (%2).").arg(formatAddress(address), QString::fromUtf8(mmod::to_string(kind).data(), static_cast<qsizetype>(mmod::to_string(kind).size()))));
    watchDialog_ = dialog;
    dialog->show();
    return dialog;
}

}  // namespace mmod::app

namespace mmod::app {

// Shows in the tabs what an agent just did: its scans in Scanner, the objects it browsed in
// Unreal or Godot, the memory and code it read in Memory. Tools > Follow Agents in the Tabs turns the tab
// switching off (scan results still land in the Scanner tab, which shares the agent's scanner).
void MainWindow::followAgent(const service::Activity& activity) {
    const QString& tool = activity.tool;
    const bool follow = followAgentsAction_ && followAgentsAction_->isChecked() && !activity.isError;
    if (tool == QLatin1String("scan_first") || tool == QLatin1String("scan_next")) {
        if (activity.isError && activity.result.contains(QStringLiteral("Scanner tab"))) return;  // refused: user's scan
        scanPanel_->externalScanFinished(tr("an agent (%1)").arg(activity.client), activity.result.section('\n', 0, 0));
        if (follow) tabs_->setCurrentWidget(scanPanel_);
        return;
    }
    if (!follow || !process_) return;
    if (tool == QLatin1String("unreal_describe")) {
        if (unrealPanel_->showPath(activity.input.value("path").toString())) tabs_->setCurrentWidget(unrealPanel_);
    } else if (tool == QLatin1String("unreal_find_objects")) {
        unrealPanel_->searchFor(activity.input.value("query").toString());
        tabs_->setCurrentWidget(unrealPanel_);
    } else if (tool == QLatin1String("godot_describe") || tool == QLatin1String("godot_tree")) {
        const QString path = activity.input.value("path").toString();
        if (!path.trimmed().isEmpty() && godotPanel_->showPath(path)) tabs_->setCurrentWidget(godotPanel_);
    } else if ((tool == QLatin1String("read_value") || tool == QLatin1String("write_value") || tool == QLatin1String("freeze_value")) &&
               activity.input.value("target").toString().trimmed().startsWith(QLatin1String("godot:"))) {
        if (godotPanel_->showPath(activity.input.value("target").toString())) tabs_->setCurrentWidget(godotPanel_);
    } else if (tool == QLatin1String("read_memory") || tool == QLatin1String("disassemble")) {
        if (memoryPanel_->goTo(activity.input.value("target").toString())) tabs_->setCurrentWidget(memoryPanel_);
    } else if (tool == QLatin1String("dissect") || tool == QLatin1String("watch_changes")) {
        if (dissectPanel_->dissect(activity.input.value("target").toString())) tabs_->setCurrentWidget(dissectPanel_);
    } else if (tool == QLatin1String("injection_template")) {
        if (memoryPanel_->goTo(activity.input.value("address").toString())) tabs_->setCurrentWidget(memoryPanel_);
    } else if (tool == QLatin1String("run_script")) {
        const bool enabled = activity.input.value("section").toString("enable") != QLatin1String("disable");
        scriptsPanel_->noteAgentScript(activity.input.value("name").toString(), activity.input.value("script").toString(), enabled);
        tabs_->setCurrentWidget(scriptsPanel_);
    } else if (tool == QLatin1String("disable_instruction")) {
        if (memoryPanel_->goTo(activity.input.value("address").toString())) tabs_->setCurrentWidget(memoryPanel_);
    } else if (tool == QLatin1String("run_lua")) {
        // The Scripts tab lists it already (whether or not tabs follow agents).
        scriptsPanel_->select(activity.input.value("name").toString().trimmed());
        tabs_->setCurrentWidget(scriptsPanel_);
    }
}

}  // namespace mmod::app

namespace mmod::app {

bool MainWindow::showDissect(const QString& text, QString* error) {
    if (!process_) return false;
    QString problem;
    if (!dissectPanel_->dissect(text, &problem)) {
        if (error) *error = problem;
        log(tr("Can't dissect %1: %2").arg(text, problem));
        return false;
    }
    tabs_->setCurrentWidget(dissectPanel_);
    return true;
}

}  // namespace mmod::app

namespace mmod::app {

bool MainWindow::setGameSpeed(double speed, bool clock, QString* error) {
    if (!process_) {
        if (error) *error = tr("Attach to a game first.");
        return false;
    }
    if (clock) return gameClock_->setSpeed(speed, error);
    const auto reader = unrealPanel_->reader();
    if (!reader) {
        if (error) *error = tr("World time only exists in Unreal Engine games; use the game clock.");
        return false;
    }
    std::string problem;
    if (!mmod::unreal::set_game_speed(*reader, *process_, mmod::ModuleMap(process_->modules()), static_cast<float>(speed), &problem)) {
        if (error) *error = QString::fromStdString(problem);
        return false;
    }
    refreshGameSpeed();
    return true;
}

bool MainWindow::setCharacterSpeed(double speed, QString* error) {
    const auto reader = process_ ? unrealPanel_->reader() : nullptr;
    if (!reader) {
        if (error) *error = process_ ? tr("The character's speed can only be set in Unreal Engine games.") : tr("Attach to a game first.");
        return false;
    }
    std::string problem;
    if (!mmod::unreal::set_character_speed(*reader, *process_, mmod::ModuleMap(process_->modules()), static_cast<float>(speed),
                                           &problem)) {
        if (error) *error = QString::fromStdString(problem);
        return false;
    }
    refreshGameSpeed();
    return true;
}

// Shows the game's current speed (it can change: the game, an agent, a new map).
void MainWindow::refreshGameSpeed() {
    if (!process_) {
        speedBox_->hide();
        return;
    }
    const auto reader = unrealPanel_->reader();
    speedMethod_->setVisible(reader != nullptr);
    const bool clock = !reader || speedMethod_->currentIndex() == 1;
    const bool character = reader && speedMethod_->currentIndex() == 2;
    speedSpin_->setToolTip(character ? tr("How fast your character moves and animates (its own time dilation): 1x is "
                                          "normal, 2x twice as fast. The world, enemies and timers stay normal. It's "
                                          "lost when the character is replaced (death, a new map). Single-player only.")
                           : clock ? tr("How fast the game's clock runs (the speedhack): 1x is normal, 2x twice as fast, "
                                      "0.5x half speed. MMOD's helper goes into the game the first time. Single-player "
                                      "only.")
                                 : tr("How fast the whole game runs (Unreal's time dilation): 1x is normal, 2x twice as "
                                      "fast, 0.5x half speed. It resets when a new map loads. Single-player only."));
    std::optional<double> speed;
    if (character) {
        // No character (a menu, loading): show 1x rather than hiding the whole box.
        speed = mmod::unreal::character_speed(*reader, *process_, mmod::ModuleMap(process_->modules())).value_or(1.0f);
    } else if (clock) {
        speed = gameClock_->speed();
    } else if (const auto world = mmod::unreal::game_speed(*reader, *process_, mmod::ModuleMap(process_->modules()))) {
        speed = *world;
    }
    speedBox_->setVisible(speed.has_value());
    if (!speed || speedSpin_->hasFocus()) return;
    if (std::abs(speedSpin_->value() - *speed) > 0.001) {
        speedSpin_->setProperty("userChange", false);
        speedSpin_->setValue(*speed);
        speedSpin_->setProperty("userChange", true);
    }
}

void MainWindow::showGettingStarted() {
    auto* dialog = new GettingStartedDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &GettingStartedDialog::practiceRequested, this, [this] {
        QString error;
        if (!openPracticeProgram(&error)) QMessageBox::warning(this, tr("Practice program"), error);
    });
    dialog->show();
}

bool MainWindow::openPracticeProgram(QString* error) {
    const QString program = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("MMOD-TestTarget.exe"));
    if (!QFileInfo::exists(program)) {
        if (error) *error = tr("The practice program (MMOD-TestTarget.exe) isn't next to MMOD.exe.");
        return false;
    }
    // In its own console window, where its values and keys are shown.
    qint64 pid = 0;
    QProcess process;
    process.setProgram(program);
    process.setWorkingDirectory(QFileInfo(program).absolutePath());
    process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
        args->flags |= 0x00000010;  // CREATE_NEW_CONSOLE: its own console window, where its values show
    });
    if (!process.startDetached(&pid)) {
        if (error) *error = tr("The practice program couldn't be started.");
        return false;
    }
    log(tr("Started the practice program (PID %1). Pick MMOD-TestTarget.exe in Processes to attach to it.").arg(pid));
    refreshProcesses();
    return true;
}

}  // namespace mmod::app
