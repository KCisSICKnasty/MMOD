#pragma once

#include <QWidget>

#include <atomic>
#include <memory>
#include <vector>
#include <optional>

#include <mmod/core/pe.hpp>
#include <mmod/core/process.hpp>
#include <mmod/core/xref.hpp>

#include "program_file.hpp"

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTreeWidget;

namespace mmod::decompiler {
class Decompiler;
}

namespace mmod::app {

// Decompiles the function containing `address` in the game: its start comes from the C# runtime
// (Unity games, once connected), the module's function table, or the padding before it. Names
// callees by C# method, export or import, else Module+offset. GUI thread only (it may ask the
// in-game helper for names).
// `csharpMethod` ("il2cpp:Class:Method"): the C# method asked for, when the code may be shared by
// several methods (IL2CPP); it's named and typed as that one.
Decompiled decompileInGame(const mmod::Process& process, const mmod::ModuleMap& modules, mmod::Address address,
                           const std::string& csharpMethod = {});
// Drops what was kept for a game (call when detaching).
void forgetGameDecompiler(std::uint32_t pid);
// Drops every game's decompiler (names changed: the next decompile starts fresh).
void forgetGameDecompilers();

// The Decompile tab: Ghidra's decompiler on the attached game's code, or on an EXE/DLL opened
// from disk (its functions listed by export name and from its function table).
class DecompilePanel final : public QWidget {
    Q_OBJECT
public:
    explicit DecompilePanel(QWidget* parent = nullptr);
    ~DecompilePanel() override;

    void setProcess(mmod::Process* process, const mmod::ModuleMap& modules);
    void setModules(const mmod::ModuleMap& modules) { modules_ = modules; }

    // Decompiles the function containing `address` in the game.
    bool decompileAt(mmod::Address address, QString* error = nullptr, const QString& csharpMethod = {});
    // Decompiles what `text` names: an address, Module+offset, a pointer chain or mono:Class:Method
    // (in the game), or, with a file open and no game target, an address in the file.
    bool decompileText(const QString& text, QString* error = nullptr);
    // Opens an EXE or DLL from disk and lists its functions.
    bool openFile(const QString& path, QString* error = nullptr);
    // Decompiles the function containing `address` in the open file (addresses as the file
    // expects to be loaded: image base + RVA).
    bool decompileInFile(mmod::Address address, QString* error = nullptr);
    void closeFile();
    QString code() const;
    // What calls the function shown (in the game, or the open file). Returns how many were found.
    int showCallers(QString* error = nullptr);
    // Strings containing `text` in the open file, or in the game's module holding the shown
    // function (else the game's EXE). Returns how many were found.
    int showStrings(const QString& text, QString* error = nullptr);
    // What uses the data at `address` (e.g. a string from showStrings).
    int showReferences(mmod::Address address, QString* error = nullptr);
    // Opens result `row`: a reference decompiles the function it's in; a string lists its users.
    bool openResult(int row, QString* error = nullptr);
    // Shows text that isn't decompiled machine code (a Unity game's C# source).
    void showText(const QString& title, const QString& text);
    // A Unity (Mono) game's C# source of `className` (or of its `method`), which can be edited and
    // applied to the game (csharpApplyRequested) and revoked (csharpRevokeRequested).
    void showCSharp(const QString& title, const QString& text, const QString& className, const QString& method);
    // What became of applying or revoking (shown under the code); `edited`: the class has edits in the game.
    void setCSharpStatus(const QString& text, bool problem, bool edited);
    QString csharpClass() const { return csharpClass_; }
    // Gives the function shown your name and note (saved with the project), and shows it again.
    bool renameShown(const QString& name, const QString& note, QString* error = nullptr);

    // The signature of the function shown: yours, else its first line as decompiled.
    QString shownSignature() const;
    // Gives the function shown a signature in C (empty: removes yours), and shows it again.
    bool setShownSignature(const QString& prototype, QString* error = nullptr);
    // Your types (Types… button): replaces them with `c` if it reads as C, and shows the
    // function again. False with *error saying what's wrong.
    bool setTypes(const QString& c, QString* error = nullptr);
    void editTypes();

    // What the function shown calls (functions and imports). Returns how many.
    int showCalls(QString* error = nullptr);
    // Goes to a function named in the code: FUN_140001000, func_0x140001000, Game_exe_1A2B0, or a
    // name you gave or an export's. False if `word` names no function.
    bool openName(const QString& word, QString* error = nullptr);
    // The functions shown before and after this one (as a browser's back and forward).
    bool goBack();
    bool goForward();
    bool canGoBack() const { return historyAt_ > 0; }
    bool canGoForward() const { return historyAt_ + 1 < static_cast<int>(history_.size()); }

    // In the background, on the open file: lines of decompiled code containing `text` (shown in
    // the results), or every function written as C into `folder`. busy() while it runs.
    bool startSearch(const QString& text, const QString& filter, QString* error = nullptr);
    bool startExport(const QString& folder, const QString& filter, QString* error = nullptr);
    bool busy() const { return busy_; }
    void stopWork();

signals:
    void logMessage(const QString& message);
    // `shown` is the C# as MMOD showed it, `edited` the user's version of it.
    void csharpApplyRequested(const QString& className, const QString& method, const QString& shown, const QString& edited);
    void csharpRevokeRequested(const QString& className);
    // The same changes, made into a mod (Save as mod).
    void csharpSaveModRequested(const QString& className, const QString& method, const QString& shown, const QString& edited);
    void browseMemoryRequested(quint64 address);

private:
    void show(const Decompiled& d, const QString& where);
    void chooseFile();
    void fillFunctions(const QString& filter);

    mmod::Process* process_ = nullptr;
    mmod::ModuleMap modules_;
    std::shared_ptr<ProgramFile> file_;
    struct Place {
        bool inFile = false;
        mmod::Address at = 0;
    };
    std::vector<Place> history_;
    int historyAt_ = -1;
    bool navigating_ = false;
    void remember(bool inFile, mmod::Address at);
    void updateHistoryButtons();
    bool busy_ = false;
    std::shared_ptr<std::atomic<bool>> stop_;
    void setBusy(bool busy, const QString& text = {});
    bool eventFilter(QObject* watched, QEvent* event) override;
    QPushButton* backButton_ = nullptr;
    QPushButton* forwardButton_ = nullptr;
    QPushButton* stopButton_ = nullptr;
    QPushButton* exportButton_ = nullptr;
    QPushButton* searchButton_ = nullptr;
    mmod::Address shownStart_ = 0;
    bool shownInFile_ = false;
    void showResults(const QString& title, const std::vector<mmod::CodeReference>& refs, bool inFile);
    // References to `address` in the file (inFile) or the game.
    int showReferencesIn(mmod::Address address, bool inFile, QString* error);
    QString shownKey() const;

    QLineEdit* targetEdit_ = nullptr;
    QPushButton* decompileButton_ = nullptr;
    QPushButton* openButton_ = nullptr;
    QLabel* whatLabel_ = nullptr;
    QLineEdit* filterEdit_ = nullptr;
    QTreeWidget* functions_ = nullptr;
    QWidget* fileSide_ = nullptr;
    QPlainTextEdit* view_ = nullptr;
    // Editing C# (showCSharp).
    QWidget* csharpBar_ = nullptr;
    QPushButton* csharpEdit_ = nullptr;
    QPushButton* csharpApply_ = nullptr;
    QPushButton* csharpRevoke_ = nullptr;
    QPushButton* csharpSaveMod_ = nullptr;
    QLabel* csharpStatus_ = nullptr;
    QString csharpClass_, csharpMethod_, csharpShown_;
    void endCSharp();
    QLabel* resultsLabel_ = nullptr;
    QTreeWidget* results_ = nullptr;
};

}  // namespace mmod::app
