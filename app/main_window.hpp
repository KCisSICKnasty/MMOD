#pragma once

#include <QJsonObject>
#include <QList>
#include <QMainWindow>
#include <QPointer>
#include <QString>

#include <cstdint>
#include <optional>

#include <mmod/core/debugger.hpp>
#include <mmod/core/process.hpp>
#include <mmod/core/value.hpp>

#include "service/session.hpp"

class QAction;
class QCheckBox;
class QDockWidget;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QMenu;
class QPlainTextEdit;
class QSortFilterProxyModel;
class QStandardItemModel;
class QTabWidget;
class QTableView;
class QTimer;

namespace mmod::app {

class GameClock;

class AccessWatchDialog;
class AddressListPanel;
class AgentActivityPanel;
class AssistantPanel;
class DissectPanel;
class ScriptsPanel;
class MemoryPanel;
class PointerScanDialog;
class ScanPanel;
class DecompilePanel;
class UnityPanel;
class GodotPanel;
class InjectDllDialog;
class DebuggerDialog;
class UpdateChecker;
class SaveBackups;
class UnrealPanel;

namespace service {
class Server;
}

// The window also serves local agents (mmod-cli / MCP): their commands run here, against the
// attached game and the address list, and show up in the Agent Activity panel.
class MainWindow final : public QMainWindow, private service::SessionHost {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    // Lets agents control MMOD (on by default; Tools menu). Takes over from a hidden service.
    void setAgentAccess(bool enabled);
    bool agentAccess() const;

    // Adds a timestamped line to the Log panel.
    void log(const QString& message);
    // Help > Getting started (also shown on the first start, from main.cpp).
    void showGettingStarted();
    // Starts MMOD-TestTarget.exe (the practice program, next to MMOD.exe) in its own console.
    bool openPracticeProgram(QString* error = nullptr);

    // Project files (*.mmod). These don't ask questions; the menu actions wrap them with
    // file dialogs and "save changes?" prompts.
    void newProject();
    // An MMOD project, or a Cheat Engine table (.ct: its values and Auto Assembler scripts).
    bool openProject(const QString& path, QString* error = nullptr);
    // What the last Cheat Engine table brought over and left out (first line: the summary).
    QStringList lastImportReport() const { return lastImportReport_; }
    bool saveProject(const QString& path, QString* error = nullptr);
    QString projectPath() const { return projectPath_; }

    // Opens the pointer scanner, optionally aimed at an address.
    PointerScanDialog* showPointerScanner(quint64 target = 0, mmod::ValueType type = mmod::ValueType::Int32,
                                          int length = 4);

    // The Memory tab at an address, and "find out what writes/accesses this address".
    void showMemory(quint64 address);
    AccessWatchDialog* startAccessWatch(quint64 address, int size, mmod::WatchKind kind);
    // Memory tab > Pause the game here: the Debugger window, with a breakpoint at `address`.
    DebuggerDialog* startDebugger(quint64 address);
    // Help > Check for updates (interactive: says the result in a message box; else only the
    // log and, for a new version, the status bar).
    void checkForUpdates(bool interactive);
    // Help > Check for updates > Download and install (see updater.hpp).
    void installUpdate();
    QString lastUpdateMessage() const { return lastUpdateMessage_; }
    MemoryPanel* memoryPanel() const { return memoryPanel_; }
    DissectPanel* dissectPanel() const { return dissectPanel_; }
    ScriptsPanel* scriptsPanel() const { return scriptsPanel_; }
    // The Dissect tab on whatever `text` points at (address, chain or Unreal path).
    bool showDissect(const QString& text, QString* error = nullptr);
    // Sets the game's speed: Unreal's world time dilation, or (`clock`, any game) the speedhack.
    // No questions asked (the toolbar asks before the speedhack's first use).
    bool setGameSpeed(double speed, bool clock, QString* error = nullptr);
    // Unreal games: only the player character's speed (see mmod::unreal::kCharacterSpeedPath).
    bool setCharacterSpeed(double speed, QString* error = nullptr);
    GameClock* gameClock() const { return gameClock_.get(); }
    // Tools > Test the in-game helper, without the question first. Returns what happened.
    QString testHelper(bool* ok = nullptr);
    // Tools > Inject a DLL, for a chosen file: opens the warning dialog (window-modal, returned so
    // tests can drive it); Inject there loads the DLL into the attached game.
    InjectDllDialog* injectDll(const QString& path);

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void buildActions();
    void buildDocks();
    void buildMenus();
    void buildToolbar();

    // Menu actions.
    void newProjectAction();
    void exportTrainerAction();
    void openProjectAction();
    bool openCheatTable(const QString& path, QString* error);
    bool saveProjectAction();
    bool saveProjectAsAction();
    bool maybeSave();  // false = the user cancelled
    void addRecentProject(const QString& path);
    void updateRecentMenu();

    void refreshProcesses();  // Refresh: reads the list again and says how many there are
    // Brings the list up to date in place (new processes added, closed ones removed; the selection
    // and scroll position stay), every 2 s while it's on screen and as the search text changes.
    void updateProcesses(bool report);
    void attachSelected();
    // interactive: show a message box on failure (menus); agents get *error instead.
    bool attachTo(std::uint32_t pid, bool interactive = true, QString* error = nullptr);

    // SessionHost: what agents' attach/detach/project commands do in the window.
    ai::ToolResult hostAttach(std::uint32_t pid) override;
    ai::ToolResult hostDetach() override;
    ai::ToolResult hostOpenProject(const QString& path) override;
    ai::ToolResult hostSaveProject(const QString& path) override;
    void agentCommandStarted(const QString& client, const QString& tool, const QJsonObject& input);
    void agentCommandFinished(const service::Activity& activity);
    void detach();
    void refreshModules();
    void updateEngineTabs();  // Unreal/Unity tabs only for games that use them; the engine in the status bar
    void updateOverview();
    void updateTitle();
    void checkProcessAlive();
    std::optional<std::uint32_t> selectedPid() const;

    std::optional<mmod::Process> process_;
    QStringList lastImportReport_;
    UpdateChecker* updateChecker_ = nullptr;
    bool updateInteractive_ = false;
    QString lastUpdateMessage_;
    SaveBackups* saveBackups_ = nullptr;
    QString projectPath_;
    QString lastProcessName_;  // saved in the project so it can suggest what to attach to
    int aliveTicks_ = 0;

    QTabWidget* tabs_ = nullptr;     // Processes | Scanner | Unreal | Memory | Dissect | Scripts | Assistant
    bool autoShowUnreal_ = false;    // switch to Unreal once it's recognised after attaching
    ScanPanel* scanPanel_ = nullptr;
    AddressListPanel* addressPanel_ = nullptr;
    UnrealPanel* unrealPanel_ = nullptr;
    UnityPanel* unityPanel_ = nullptr;
    GodotPanel* godotPanel_ = nullptr;
    DecompilePanel* decompilePanel_ = nullptr;
    MemoryPanel* memoryPanel_ = nullptr;
    DissectPanel* dissectPanel_ = nullptr;
    ScriptsPanel* scriptsPanel_ = nullptr;
    QJsonObject projectExtras_;  // project sections the window doesn't use itself
    QPointer<AccessWatchDialog> watchDialog_;
    QPointer<DebuggerDialog> debuggerDialog_;
    AssistantPanel* assistantPanel_ = nullptr;
    PointerScanDialog* pointerDialog_ = nullptr;  // created on first use
    AgentActivityPanel* agentPanel_ = nullptr;
    QDockWidget* agentDock_ = nullptr;
    service::Session* agentSession_ = nullptr;
    service::Server* agentServer_ = nullptr;
    QAction* agentAccessAction_ = nullptr;
    QAction* followAgentsAction_ = nullptr;  // the tabs show what agents do
    QWidget* speedBox_ = nullptr;            // toolbar: the game's speed
    QDoubleSpinBox* speedSpin_ = nullptr;
    QComboBox* speedMethod_ = nullptr;       // Unreal games: world time dilation or the game clock
    std::shared_ptr<GameClock> gameClock_;   // the speedhack
    bool clockConfirmed_ = false;            // the user agreed to the helper for this game
    void refreshGameSpeed();
    void followAgent(const service::Activity& activity);
    qint64 lastAgentCommand_ = 0;  // ms since epoch; to bring the panel forward after a quiet spell

    QStandardItemModel* processModel_ = nullptr;
    QSortFilterProxyModel* processProxy_ = nullptr;
    QTableView* processView_ = nullptr;
    QCheckBox* hideSystemCheck_ = nullptr;

    QStandardItemModel* moduleModel_ = nullptr;
    QSortFilterProxyModel* moduleProxy_ = nullptr;
    QTableView* moduleView_ = nullptr;

    QPlainTextEdit* log_ = nullptr;
    QLineEdit* search_ = nullptr;

    QLabel* overviewName_ = nullptr;
    QLabel* overviewPid_ = nullptr;
    QLabel* overviewPath_ = nullptr;
    QLabel* overviewModules_ = nullptr;
    QLabel* overviewMemory_ = nullptr;
    QLabel* overviewAntiCheat_ = nullptr;
    QLabel* statusLabel_ = nullptr;

    QAction* attachAction_ = nullptr;
    QAction* detachAction_ = nullptr;
    QAction* refreshAction_ = nullptr;
    QMenu* recentMenu_ = nullptr;

    QList<QDockWidget*> docks_;
    QTimer* aliveTimer_ = nullptr;
    QTimer* processTimer_ = nullptr;  // keeps the process list current while it's shown
    QByteArray defaultState_;
};

}  // namespace mmod::app
