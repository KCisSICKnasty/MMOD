// GUI test: the Memory tab (hex view + code) and the "what writes to this address" window, against
// MMOD-TestTarget.exe, whose hunger value is drained 50 times a second by one instruction.
// Set MMOD_SCREENSHOT_DIR to save screenshots.

#include <algorithm>

#include <QCheckBox>
#include <QAction>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QTabWidget>
#include <QTableView>
#include <QTableWidget>
#include <QComboBox>
#include <QListWidget>
#include <QTemporaryDir>
#include <QElapsedTimer>
#include <QDoubleSpinBox>
#include <QTreeWidget>
#include <QFile>
#include <QScopeGuard>
#include <QStatusBar>
#include <QTextBrowser>
#include <QDialog>
#include <QtTest>

#include <windows.h>

#include <cstdint>
#include <cstring>

#include <mmod/core/disasm.hpp>
#include <mmod/core/helper.hpp>
#include <mmod/core/pe.hpp>
#include <mmod/core/process.hpp>
#include <mmod/scripting/lua_engine.hpp>

#include "map_dialog.hpp"
#include "access_watch_dialog.hpp"
#include "address_list.hpp"
#include "dissect_panel.hpp"
#include "scripts_panel.hpp"
#include "cheat_library.hpp"
#include "csharp_edit.hpp"
#include "mono_link.hpp"
#include "hex_view.hpp"
#include "game_clock.hpp"
#include "decompile_panel.hpp"
#include "unity_panel.hpp"
#include "unity_scene_view.hpp"
#include "lua_runtime.hpp"
#include "main_window.hpp"
#include "memory_panel.hpp"

class MemoryPanelTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void browseWatchAndDisable();
    void dissectData();
    void scriptsAndAssembler();
    void luaScripts();
    void gameRestartWithScripts();
    void inGameHelper();
    void gameClockSpeed();
    void unityPanel();
    void unitySceneView();
    void il2cppOutlineEdits();
    void unityGameViewWithoutPictures();
    void decompileTab();
    void screenshots();
    void liveGame();
    void cleanupTestCase();

private:
    void screenshot(QWidget* widget, const QString& name);

    QProcess target_;
    std::uint32_t pid_ = 0;
    mmod::Address unrealHealthAt_ = 0;
    mmod::Address hungerAt_ = 0;
    mmod::Address hungerCode_ = 0;
};

namespace {

bool anyRowContains(QTableWidget* table, int column, const QString& text) {
    for (int r = 0; r < table->rowCount(); ++r) {
        if (table->item(r, column) && table->item(r, column)->text().contains(text)) return true;
    }
    return false;
}

}  // namespace

void MemoryPanelTest::initTestCase() {
    QCoreApplication::setOrganizationName(QStringLiteral("MMOD-Tests"));
    QCoreApplication::setApplicationName(QStringLiteral("MMOD-MemoryTests"));
    qputenv("MMOD_PIPE", QStringLiteral("mmod-memtest-%1").arg(QCoreApplication::applicationPid()).toUtf8());

    target_.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {});
    QVERIFY(target_.waitForStarted(5000));
    pid_ = static_cast<std::uint32_t>(target_.processId());
    const QRegularExpression hungerLine(
        QStringLiteral(R"(hunger\s+\(int32\)\s+-?\d+\s+at 0x([0-9A-Fa-f]+).*code at 0x([0-9A-Fa-f]+))"));
    QString output;
    for (int i = 0; i < 50 && !hungerLine.match(output).hasMatch(); ++i) {
        target_.waitForReadyRead(100);
        output += QString::fromLocal8Bit(target_.readAllStandardOutput());
    }
    const auto hunger = hungerLine.match(output);
    QVERIFY2(hunger.hasMatch(), qPrintable(output));
    hungerAt_ = static_cast<mmod::Address>(hunger.captured(1).toULongLong(nullptr, 16));
    hungerCode_ = static_cast<mmod::Address>(hunger.captured(2).toULongLong(nullptr, 16));
    const auto unreal =
        QRegularExpression(QStringLiteral(R"(unreal health \(float\)\s+[\d.]+\s+at 0x([0-9A-Fa-f]+))")).match(output);
    QVERIFY2(unreal.hasMatch(), qPrintable(output));
    unrealHealthAt_ = static_cast<mmod::Address>(unreal.captured(1).toULongLong(nullptr, 16));
}

void MemoryPanelTest::browseWatchAndDisable() {
    mmod::app::MainWindow window;
    window.resize(1440, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("mainTabs"));
    auto* search = window.findChild<QLineEdit*>(QStringLiteral("searchBox"));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    auto* attach = window.findChild<QAction*>(QStringLiteral("attachAction"));
    auto* memory = window.findChild<mmod::app::MemoryPanel*>(QStringLiteral("memoryPanel"));
    auto* hex = window.findChild<mmod::app::HexView*>(QStringLiteral("memoryHexView"));
    auto* addressEdit = window.findChild<QLineEdit*>(QStringLiteral("memoryAddressEdit"));
    auto* region = window.findChild<QLabel*>(QStringLiteral("memoryRegionLabel"));
    auto* code = window.findChild<QTableWidget*>(QStringLiteral("memoryCodeTable"));
    auto* go = window.findChild<QPushButton*>(QStringLiteral("memoryGoButton"));
    QVERIFY(tabs && search && processes && attach && memory && hex && addressEdit && region && code && go);
    QCOMPARE(tabs->tabText(5), QStringLiteral("Memory"));

    // ---- Attach ----
    search->setText(QStringLiteral("MMOD-TestTarget"));
    int row = -1;
    for (int r = 0; r < processes->model()->rowCount(); ++r) {
        if (processes->model()->index(r, 1).data().toString() == QString::number(pid_)) row = r;
    }
    QVERIFY(row >= 0);
    processes->selectRow(row);
    attach->trigger();
    QVERIFY(window.windowTitle().contains(QStringLiteral("MMOD-TestTarget.exe")));

    // The Memory tab starts at the game's own module.
    QVERIFY2(addressEdit->text().startsWith(QStringLiteral("MMOD-TestTarget.exe+")), qPrintable(addressEdit->text()));
    QVERIFY(code->rowCount() > 50);

    // ---- Browse memory at the hunger value: the hex view shows its bytes ----
    auto process = mmod::Process::open(pid_);
    window.showMemory(hungerAt_);
    QCOMPARE(tabs->currentWidget(), memory);
    QCOMPARE(hex->selectedAddress(), hungerAt_);
    QVERIFY2(region->text().contains(QStringLiteral("read/write")), qPrintable(region->text()));
    {
        const QByteArray bytes = hex->visibleBytes();
        const qsizetype at = static_cast<qsizetype>(hungerAt_ - hex->topAddress());
        QVERIFY(at >= 0 && at + 4 <= bytes.size());
        std::int32_t shown = 0;
        std::memcpy(&shown, bytes.constData() + at, 4);
        const std::int32_t now = process.read<std::int32_t>(hungerAt_).value_or(0);
        QVERIFY2(shown >= now && shown - now < 1000, qPrintable(QStringLiteral("%1 vs %2").arg(shown).arg(now)));
    }
    screenshot(&window, QStringLiteral("memory-1-hex"));

    // ---- The address box takes Unreal paths (once the target is recognised as an Unreal game) ----
    QTRY_VERIFY_WITH_TIMEOUT(memory->goTo(QStringLiteral("player.Health")), 10000);
    QCOMPARE(hex->selectedAddress(), unrealHealthAt_);
    // ...and Module.exe+offset text, typed in.
    addressEdit->setText(QStringLiteral("MMOD-TestTarget.exe+0"));
    go->click();
    QVERIFY(hex->topAddress() <= hex->selectedAddress());
    QVERIFY(region->text().contains(QStringLiteral("part of MMOD-TestTarget.exe")));

    // ---- The code that drains hunger ----
    memory->showCode(hungerCode_);
    QVERIFY(code->item(0, 0)->text().startsWith(QStringLiteral("MMOD-TestTarget.exe+0x")));
    QVERIFY2(anyRowContains(code, 2, QStringLiteral("dword ptr [rcx]")), "the drain instruction is missing");
    // The practice program's .pdb (next to it) names the function on its first line.
    if (QFileInfo::exists(QStringLiteral(MMOD_TEST_TARGET_PATH).chopped(4) + QStringLiteral(".pdb"))) {
        QTRY_VERIFY2_WITH_TIMEOUT(code->item(0, 2)->text().contains(QStringLiteral("drain_hunger:")),
                                  qPrintable(code->item(0, 2)->text()), 10000);
    }
    screenshot(&window, QStringLiteral("memory-2-code"));

    auto drains = [&] {
        const auto a = process.read<std::int32_t>(hungerAt_).value_or(0);
        QTest::qWait(250);
        return process.read<std::int32_t>(hungerAt_).value_or(0) < a;
    };

    // ---- What writes to hunger: exactly one instruction, with registers ----
    QVERIFY(drains());
    auto* dialog = window.startAccessWatch(hungerAt_, 4, mmod::WatchKind::Writes);
    QVERIFY(dialog);
    QVERIFY2(dialog->started(), qPrintable(dialog->startError()));
    auto* hits = dialog->findChild<QTableWidget*>(QStringLiteral("accessWatchTable"));
    auto* registers = dialog->findChild<QPlainTextEdit*>(QStringLiteral("accessWatchRegisters"));
    auto* stop = dialog->findChild<QPushButton*>(QStringLiteral("accessWatchStopButton"));
    auto* status = dialog->findChild<QLabel*>(QStringLiteral("accessWatchStatus"));
    QVERIFY(hits && registers && stop && status);
    QTRY_VERIFY_WITH_TIMEOUT(hits->rowCount() == 1 && hits->item(0, 0)->text().toInt() >= 10, 5000);
    QVERIFY(hits->item(0, 1)->text().startsWith(QStringLiteral("MMOD-TestTarget.exe+0x")));
    QVERIFY(hits->item(0, 2)->text().contains(QStringLiteral("dword ptr [rcx]")));
    QVERIFY(registers->toPlainText().contains(QStringLiteral("RCX = ")));
    screenshot(dialog, QStringLiteral("memory-3-what-writes"));
    const auto writer = dialog->hits().front().instruction;
    stop->click();
    QVERIFY(status->text().startsWith(QStringLiteral("Stopped")));
    QVERIFY(drains());  // the game kept running after the watch

    // ---- Disable the instruction: hunger stops draining; restore: it drains again ----
    QString error;
    QVERIFY2(memory->disableInstruction(writer, &error), qPrintable(error));
    QVERIFY(!drains());
    memory->showCode(writer);
    QVERIFY(code->item(0, 2)->text().contains(QStringLiteral("changed by MMOD")));
    QVERIFY(code->item(0, 2)->text().contains(QStringLiteral("nop")));
    screenshot(&window, QStringLiteral("memory-4-disabled"));
    QVERIFY(memory->restoreInstruction(writer));
    QVERIFY(drains());
    QVERIFY(!code->item(0, 2)->text().contains(QStringLiteral("changed by MMOD")));

    // Closing the window stops a watch cleanly too.
    dialog = window.startAccessWatch(hungerAt_, 4, mmod::WatchKind::Accesses);
    QVERIFY(dialog && dialog->started());
    QTest::qWait(300);
    dialog->close();
    QVERIFY(drains());
}

// The Dissect tab: Unreal layouts, guessed layouts, snapshots A/B, editing, saved layouts.
void MemoryPanelTest::dissectData() {
    mmod::app::MainWindow window;
    window.resize(1440, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("mainTabs"));
    auto* search = window.findChild<QLineEdit*>(QStringLiteral("searchBox"));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    auto* attach = window.findChild<QAction*>(QStringLiteral("attachAction"));
    auto* dissect = window.findChild<mmod::app::DissectPanel*>(QStringLiteral("dissectPanel"));
    auto* table = window.findChild<QTableWidget*>(QStringLiteral("dissectTable"));
    auto* status = window.findChild<QLabel*>(QStringLiteral("dissectStatusLabel"));
    auto* layoutCombo = window.findChild<QComboBox*>(QStringLiteral("dissectLayoutCombo"));
    QVERIFY(tabs && dissect && table && status && layoutCombo);
    QCOMPARE(tabs->tabText(7), QStringLiteral("Dissect"));
    search->setText(QStringLiteral("MMOD-TestTarget"));
    for (int r = 0; r < processes->model()->rowCount(); ++r) {
        if (processes->model()->index(r, 1).data().toString() == QString::number(pid_)) processes->selectRow(r);
    }
    attach->trigger();
    auto process = mmod::Process::open(pid_);
    QVERIFY(process.write<float>(unrealHealthAt_, 87.5f));

    // An Unreal object gets its engine layout: names, types, live values.
    QTRY_VERIFY_WITH_TIMEOUT(window.showDissect(QStringLiteral("player")), 10000);
    QCOMPARE(tabs->currentWidget(), dissect);
    QCOMPARE(layoutCombo->currentData().toString(), QStringLiteral("unreal"));
    QCOMPARE(dissect->address(), unrealHealthAt_ - 0x400);
    const int healthRow = dissect->rowOfOffset(0x400);
    QVERIFY(healthRow >= 0);
    QCOMPARE(table->item(healthRow, mmod::app::DissectPanel::NameColumn)->text(), QStringLiteral("Health"));
    QTRY_COMPARE_WITH_TIMEOUT(table->item(healthRow, mmod::app::DissectPanel::ValueColumn)->text(), QStringLiteral("87.5"), 2000);
    const int speedsRow = dissect->rowOfOffset(0x440);
    QVERIFY(speedsRow >= 0);
    QCOMPARE(table->item(speedsRow, mmod::app::DissectPanel::ValueColumn)->text(), QStringLiteral("3 items"));

    // Snapshots: A, change Health in the game, B: only Health differs.
    dissect->takeSnapshot(false);
    QVERIFY(process.write<float>(unrealHealthAt_, 12.0f));
    dissect->takeSnapshot(true);
    QVERIFY2(status->text().startsWith(QStringLiteral("1 field")), qPrintable(status->text()));
    dissect->setFilter(mmod::app::DissectPanel::Filter::Changed);
    QCOMPARE(table->rowCount(), 1);
    QCOMPARE(table->item(0, mmod::app::DissectPanel::NameColumn)->text(), QStringLiteral("Health"));
    QCOMPARE(table->item(0, mmod::app::DissectPanel::AColumn)->text(), QStringLiteral("87.5"));
    QCOMPARE(table->item(0, mmod::app::DissectPanel::BColumn)->text(), QStringLiteral("12"));
    screenshot(&window, QStringLiteral("dissect-1-changed"));
    dissect->setFilter(mmod::app::DissectPanel::Filter::All);

    // Values can be written through the dissector.
    int ammo = -1;
    for (int i = 0; i < static_cast<int>(dissect->layout().fields.size()); ++i) {
        if (dissect->layout().fields[static_cast<std::size_t>(i)].name == "Ammo") ammo = i;
    }
    QVERIFY(ammo >= 0);
    QString error;
    QVERIFY2(dissect->writeValue(ammo, QStringLiteral("55"), &error), qPrintable(error));
    QCOMPARE(process.read<std::int32_t>(unrealHealthAt_ + 0x10).value_or(0), 55);
    QVERIFY(dissect->writeValue(ammo, QStringLiteral("30"), &error));
    QVERIFY(process.write<float>(unrealHealthAt_, 87.5f));

    // An object field is followed to the object.
    QVERIFY(window.showDissect(QStringLiteral("world.OwningGameInstance")));
    QCOMPARE(QString::fromStdString(dissect->layout().name), QStringLiteral("GameInstance"));

    // A struct field gets its struct's layout.
    QVERIFY(window.showDissect(QStringLiteral("player.Stats")));
    QCOMPARE(QString::fromStdString(dissect->layout().name), QStringLiteral("TestStats"));
    QCOMPARE(dissect->layout().fields.size(), std::size_t{2});
    QTRY_COMPARE_WITH_TIMEOUT(dissect->valueText(0), QStringLiteral("7"), 2000);

    // Anything else: a guessed layout, which can be retyped, renamed and saved with the project.
    QVERIFY(window.showDissect(QStringLiteral("0x%1").arg(hungerAt_, 0, 16)));
    QCOMPARE(layoutCombo->currentData().toString(), QStringLiteral("guess"));
    QVERIFY(dissect->rowOfOffset(0) >= 0);
    dissect->retype(0, mmod::ValueType::Int32, 4, false);
    dissect->rename(0, QStringLiteral("hunger"));
    QCOMPARE(QString::fromStdString(dissect->layout().fields[0].name), QStringLiteral("hunger"));
    // hunger drains 50x a second: A/B sees it change.
    dissect->takeSnapshot(false);
    QTest::qWait(100);
    dissect->takeSnapshot(true);
    dissect->setFilter(mmod::app::DissectPanel::Filter::Changed);
    QVERIFY(table->rowCount() >= 1);
    QCOMPARE(table->item(0, mmod::app::DissectPanel::NameColumn)->text(), QStringLiteral("hunger"));
    dissect->setFilter(mmod::app::DissectPanel::Filter::All);
    QVERIFY(dissect->saveLayout(QStringLiteral("Survival")));
    QCOMPARE(dissect->layoutNames(), QStringList{QStringLiteral("Survival")});

    QTemporaryDir dir;
    const QString file = dir.filePath(QStringLiteral("dissect.mmod"));
    QVERIFY(window.saveProject(file, &error));
    window.newProject();
    QVERIFY(dissect->layoutNames().isEmpty());
    QVERIFY2(window.openProject(file, &error), qPrintable(error));
    QCOMPARE(dissect->layoutNames(), QStringList{QStringLiteral("Survival")});
    QVERIFY(dissect->applyLayout(QStringLiteral("Survival")));
    QCOMPARE(QString::fromStdString(dissect->layout().fields[0].name), QStringLiteral("hunger"));
    screenshot(&window, QStringLiteral("dissect-2-saved-layout"));
    window.newProject();
}

// The Scripts tab (code injection from a template, enable/disable, saved in the project) and
// "Assemble here" in the Memory tab.
void MemoryPanelTest::scriptsAndAssembler() {
    mmod::app::MainWindow window;
    window.resize(1440, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("mainTabs"));
    auto* search = window.findChild<QLineEdit*>(QStringLiteral("searchBox"));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    auto* attach = window.findChild<QAction*>(QStringLiteral("attachAction"));
    auto* scripts = window.findChild<mmod::app::ScriptsPanel*>(QStringLiteral("scriptsPanel"));
    auto* memory = window.findChild<mmod::app::MemoryPanel*>(QStringLiteral("memoryPanel"));
    auto* list = window.findChild<QListWidget*>(QStringLiteral("scriptsList"));
    auto* editor = window.findChild<QPlainTextEdit*>(QStringLiteral("scriptEditor"));
    auto* status = window.findChild<QLabel*>(QStringLiteral("scriptStatus"));
    QVERIFY(tabs && scripts && memory && list && editor && status);
    QCOMPARE(tabs->tabText(8), QStringLiteral("Scripts"));
    search->setText(QStringLiteral("MMOD-TestTarget"));
    for (int r = 0; r < processes->model()->rowCount(); ++r) {
        if (processes->model()->index(r, 1).data().toString() == QString::number(pid_)) processes->selectRow(r);
    }
    attach->trigger();
    auto process = mmod::Process::open(pid_);
    auto drains = [&] {
        const auto a = process.read<std::int32_t>(hungerAt_).value_or(0);
        QTest::qWait(150);
        return process.read<std::int32_t>(hungerAt_).value_or(0) < a;
    };

    // A code injection template from the Memory tab's right-click menu.
    emit memory->injectionRequested(hungerCode_, false);
    QCOMPARE(tabs->currentWidget(), scripts);
    QCOMPARE(list->count(), 1);
    const QString name = list->item(0)->text();
    QVERIFY2(name.startsWith(QStringLiteral("Injection at MMOD-TestTarget.exe+0x")), qPrintable(name));
    QVERIFY(editor->toPlainText().contains(QStringLiteral("[DISABLE]")));
    QString text = scripts->scripts().front().text;
    text.replace(QStringLiteral("// Your code here: it runs before the original code."), QStringLiteral("mov dword ptr [rcx], #777777"));
    QVERIFY(scripts->setText(name, text));
    QString report;
    QVERIFY2(scripts->check(name, &report), qPrintable(report));
    QVERIFY(report.startsWith(QStringLiteral("Looks good")));
    QVERIFY(drains());  // checking changes nothing

    // Enable: hunger is pinned. The checkbox shows it.
    QString error;
    QVERIFY2(scripts->setEnabled(name, true, &error), qPrintable(error));
    QCOMPARE(list->item(0)->checkState(), Qt::Checked);
    QTest::qWait(100);
    QCOMPARE(process.read<std::int32_t>(hungerAt_).value_or(0), 777776);
    QVERIFY(!drains());
    screenshot(&window, QStringLiteral("scripts-1-enabled"));

    // Scripts are saved with the project and load disabled (an enabled one is kept, still enabled).
    QTemporaryDir dir;
    const QString file = dir.filePath(QStringLiteral("scripts.mmod"));
    QVERIFY(window.saveProject(file, &error));
    QVERIFY(window.openProject(file, &error));
    QCOMPARE(list->count(), 1);
    QVERIFY(scripts->isEnabled(name));

    // Disable: the original code is back and hunger drains again.
    QVERIFY2(scripts->setEnabled(name, false, &error), qPrintable(error));
    QCOMPARE(list->item(0)->checkState(), Qt::Unchecked);
    QVERIFY(drains());

    // A broken script reports its line and leaves the game alone.
    const QString broken = scripts->addScript(QStringLiteral("Broken"), QStringLiteral("[ENABLE]\nalloc(m, 100)\nm:\n  jmp nowhere\n[DISABLE]\n"));
    QVERIFY(!scripts->setEnabled(broken, true, &error));
    QVERIFY2(error.startsWith(QStringLiteral("Line 4:")), qPrintable(error));
    QVERIFY(!scripts->isEnabled(broken));
    QVERIFY(drains());
    QVERIFY(scripts->removeScript(broken));

    // Assemble here: replace the 'dec' that drains hunger with a nop (padded), then restore it.
    mmod::Address decAt = 0;
    for (const auto& i : mmod::disassemble(process, hungerCode_, 24)) {
        if (QString::fromStdString(i.text).startsWith(QStringLiteral("dec ")) && !decAt) decAt = i.address;
    }
    QVERIFY(decAt);
    memory->showCode(decAt);
    QVERIFY2(memory->assembleAt(decAt, QStringLiteral("nop"), &error), qPrintable(error));
    QVERIFY(!drains());
    QVERIFY(memory->isDisabled(decAt));
    QVERIFY(memory->restoreInstruction(decAt));
    QVERIFY(drains());
    QVERIFY(!memory->assembleAt(decAt, QStringLiteral("frobnicate"), &error));
    window.newProject();
}

// Lua in the Scripts tab: a script with a timer (tick to run, untick to stop and call onDisable),
// the console, Unreal paths, the address list, errors with their line, starters, project files.
void MemoryPanelTest::luaScripts() {
    mmod::app::MainWindow window;
    window.resize(1440, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto* search = window.findChild<QLineEdit*>(QStringLiteral("searchBox"));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    auto* attach = window.findChild<QAction*>(QStringLiteral("attachAction"));
    auto* scripts = window.findChild<mmod::app::ScriptsPanel*>(QStringLiteral("scriptsPanel"));
    auto* list = window.findChild<QListWidget*>(QStringLiteral("scriptsList"));
    auto* log = window.findChild<QPlainTextEdit*>(QStringLiteral("scriptLog"));
    auto* console = window.findChild<QLineEdit*>(QStringLiteral("luaConsole"));
    auto* addresses = window.findChild<QTableView*>(QStringLiteral("addressListView"));
    QVERIFY(scripts && list && log && console);
    search->setText(QStringLiteral("MMOD-TestTarget"));
    for (int r = 0; r < processes->model()->rowCount(); ++r) {
        if (processes->model()->index(r, 1).data().toString() == QString::number(pid_)) processes->selectRow(r);
    }
    attach->trigger();
    auto process = mmod::Process::open(pid_);
    const QString hunger = QStringLiteral("0x%1").arg(hungerAt_, 0, 16);

    // A script with a timer that holds hunger, and onDisable.
    const QString keeper = scripts->addScript(
        QStringLiteral("Keeper"),
        QStringLiteral("local at = %1\n"
                       "createTimer(10, function() writeInteger(at, 5000000) end)\n"
                       "print('started')\n"
                       "function onDisable() print('bye') end\n")
            .arg(hunger),
        true);
    QVERIFY(list->item(0)->text().contains(QStringLiteral("[Lua]")));
    QString report;
    QVERIFY2(scripts->check(keeper, &report), qPrintable(report));
    QString error;
    QVERIFY2(scripts->setEnabled(keeper, true, &error), qPrintable(error));
    QCOMPARE(list->item(0)->checkState(), Qt::Checked);
    QVERIFY(log->toPlainText().contains(QStringLiteral("[Keeper] started")));
    QTest::qWait(150);
    QVERIFY(process.read<std::int32_t>(hungerAt_).value_or(0) >= 4'999'990);
    screenshot(&window, QStringLiteral("lua-1-running"));

    // The console: expressions show their value; errors are shown; globals persist.
    QVERIFY(scripts->runConsole(QStringLiteral("readInteger(%1) > 4000000").arg(hunger)));
    QVERIFY(log->toPlainText().contains(QStringLiteral("= true")));
    QVERIFY(!scripts->runConsole(QStringLiteral("nope()")));
    QVERIFY(log->toPlainText().contains(QStringLiteral("Error: ")));
    console->setText(QStringLiteral("answer = 6 * 7"));
    QTest::keyClick(console, Qt::Key_Return);
    QVERIFY(scripts->runConsole(QStringLiteral("answer")));
    QVERIFY(log->toPlainText().contains(QStringLiteral("= 42")));

    // Unreal paths once the Unreal tab has recognised the fake engine.
    QTRY_VERIFY_WITH_TIMEOUT(scripts->runConsole(QStringLiteral("assert(unreal.isUnreal())")), 10000);
    QVERIFY(scripts->runConsole(QStringLiteral("unreal.object('player').Health")));
    QVERIFY2(log->toPlainText().contains(QStringLiteral("= 87.5")), qPrintable(log->toPlainText().right(300)));

    // The address list.
    QVERIFY(scripts->runConsole(QStringLiteral("addressList.add(%1, 'int32', 'Hunger from Lua')").arg(hunger)));
    QCOMPARE(addresses->model()->rowCount(), 1);
    QCOMPARE(addresses->model()->index(0, 1).data().toString(), QStringLiteral("Hunger from Lua"));
    QVERIFY(scripts->runConsole(QStringLiteral("addressList.get('Hunger from Lua').value > 0")));

    // Saved with the project as Lua; loading keeps the running script.
    QTemporaryDir dir;
    const QString file = dir.filePath(QStringLiteral("lua.mmod"));
    QVERIFY(window.saveProject(file, &error));
    QVERIFY(window.openProject(file, &error));
    QVERIFY(scripts->scripts().front().lua);
    QVERIFY(scripts->isEnabled(keeper));

    // Untick: onDisable runs, the timer stops, hunger drains again.
    list->item(0)->setCheckState(Qt::Unchecked);
    QCOMPARE(list->item(0)->checkState(), Qt::Unchecked);
    QVERIFY(!scripts->isEnabled(keeper));
    QVERIFY(log->toPlainText().contains(QStringLiteral("[Keeper] bye")));
    const auto before = process.read<std::int32_t>(hungerAt_).value_or(0);
    QTest::qWait(150);
    QVERIFY(process.read<std::int32_t>(hungerAt_).value_or(0) < before);

    // A broken script: its line, nothing left running.
    const QString broken = scripts->addScript(QStringLiteral("Broken Lua"), QStringLiteral("print('a')\nlocal x = nil + 1\n"), true);
    QVERIFY(!scripts->setEnabled(broken, true, &error));
    QVERIFY2(error.startsWith(QStringLiteral("Line 2:")), qPrintable(error));
    QVERIFY(!scripts->isEnabled(broken));

    // Every starter script compiles.
    QCOMPARE(mmod::app::ScriptsPanel::luaStarterNames().size(), 6);
    for (const auto& name : mmod::app::ScriptsPanel::luaStarterNames()) {
        const auto checked = mmod::scripting::LuaEngine::check(mmod::app::ScriptsPanel::luaStarter(name).toStdString(), "starter");
        QVERIFY2(checked.ok, qPrintable(name + ": " + QString::fromStdString(checked.error)));
    }
    // The game-speed starter runs on the fake engine (and stops it again on untick).
    const QString speed = scripts->addScript(QStringLiteral("Speed"), mmod::app::ScriptsPanel::luaStarter(
                                                                          mmod::app::ScriptsPanel::luaStarterNames().front()),
                                             true);
    QVERIFY2(scripts->setEnabled(speed, true, &error), qPrintable(error));
    QVERIFY(scripts->runConsole(QStringLiteral("unreal.setGameSpeed(2)")));
    QVERIFY(scripts->setEnabled(speed, false, &error));
    QVERIFY(scripts->runConsole(QStringLiteral("assert(unreal.gameSpeed() == 1)")));
    // The faster-character starter: 2x while ticked, 1x again after.
    const QString faster = scripts->addScript(QStringLiteral("Faster"), mmod::app::ScriptsPanel::luaStarter(
                                                                             mmod::app::ScriptsPanel::luaStarterNames().at(1)),
                                              true);
    QVERIFY2(scripts->setEnabled(faster, true, &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(scripts->runConsole(QStringLiteral("assert(unreal.characterSpeed() == 2)")), 3000);
    QVERIFY(scripts->setEnabled(faster, false, &error));
    QVERIFY(scripts->runConsole(QStringLiteral("assert(unreal.characterSpeed() == 1)")));

    // A cheat's setting: the "-- setting:" line read and rewritten...
    const QString sample = QStringLiteral("local a = 1\nlocal times = 0.33  -- setting: Gravity (times the game's)\n"
                                          "local n = -2 -- setting: Count\nlocal b = 3 -- not one\n");
    const auto found = mmod::app::cheatSettings(sample);
    QCOMPARE(found.size(), 2);
    QCOMPARE(found[0].variable, QStringLiteral("times"));
    QCOMPARE(found[0].label, QStringLiteral("Gravity (times the game's)"));
    QCOMPARE(found[0].value, 0.33);
    QCOMPARE(found[1].value, -2.0);
    QCOMPARE(mmod::app::withCheatSetting(sample, QStringLiteral("times"), 2.5),
             QString(sample).replace(QStringLiteral("= 0.33"), QStringLiteral("= 2.5")));
    QCOMPARE(mmod::app::withCheatSetting(sample, QStringLiteral("b"), 9), sample);  // not a setting
    // ...as a number box in the Scripts tab: the library's Gravity at a third, then (changed while
    // it runs) started again at twice the game's, and the game's own back when it's stopped.
    const auto library = mmod::app::cheatLibrary();
    const auto gravityCheat = std::find_if(library.begin(), library.end(), [](const auto& c) { return c.name == QStringLiteral("Gravity"); });
    QVERIFY(gravityCheat != library.end());
    const QString gravity = scripts->addScript(gravityCheat->name, gravityCheat->script, true);
    scripts->select(gravity);
    auto* box = scripts->findChild<QDoubleSpinBox*>(QStringLiteral("scriptSetting_times"));
    QVERIFY(box && box->isVisibleTo(scripts));
    QCOMPARE(box->value(), 0.33);
    QVERIFY2(scripts->setEnabled(gravity, true, &error), qPrintable(error));
    const QString scale = QStringLiteral("player.CharacterMovement.GravityScale");
    QVERIFY(scripts->runConsole(QStringLiteral("assert(math.abs(unreal.read('%1') - 0.33) < 0.001)").arg(scale)));
    box->setValue(2);
    QVERIFY(scripts->isEnabled(gravity));
    QVERIFY(scripts->scripts().last().text.contains(QStringLiteral("local times = 2  -- setting:")));
    QVERIFY(scripts->runConsole(QStringLiteral("assert(unreal.read('%1') == 2)").arg(scale)));
    QVERIFY(scripts->setEnabled(gravity, false, &error));
    QVERIFY(scripts->runConsole(QStringLiteral("assert(unreal.read('%1') == 1)").arg(scale)));
    window.newProject();
}

// The game closes with an Auto Assembler and a Lua script enabled, and starts again: the scripts
// are switched off (with a message that says so, and no failing onDisable()), and work again
// after attaching to the new game.
void MemoryPanelTest::gameRestartWithScripts() {
    auto startGame = [](QProcess& game, mmod::Address* hunger) {
        game.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {});
        QVERIFY(game.waitForStarted(5000));
        const QRegularExpression line(QStringLiteral(R"(hunger\s+\(int32\)\s+-?\d+\s+at 0x([0-9A-Fa-f]+))"));
        QString output;
        for (int i = 0; i < 50 && !line.match(output).hasMatch(); ++i) {
            game.waitForReadyRead(100);
            output += QString::fromLocal8Bit(game.readAllStandardOutput());
        }
        QVERIFY2(line.match(output).hasMatch(), qPrintable(output));
        *hunger = static_cast<mmod::Address>(line.match(output).captured(1).toULongLong(nullptr, 16));
    };
    mmod::app::MainWindow window;
    window.resize(1440, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto* scripts = window.findChild<mmod::app::ScriptsPanel*>(QStringLiteral("scriptsPanel"));
    auto* scriptLog = window.findChild<QPlainTextEdit*>(QStringLiteral("scriptLog"));
    auto* mainLog = window.findChild<QPlainTextEdit*>(QStringLiteral("logView"));
    QVERIFY(scripts && scriptLog && mainLog);
    // Attaching and detaching through the Processes tab.
    auto attachTo = [&](qint64 pid) {
        window.findChild<QAction*>(QStringLiteral("refreshProcessesAction"))->trigger();
        window.findChild<QLineEdit*>(QStringLiteral("searchBox"))->setText(QStringLiteral("MMOD-TestTarget"));
        auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
        for (int r = 0; r < processes->model()->rowCount(); ++r) {
            if (processes->model()->index(r, 1).data().toString() == QString::number(pid)) processes->selectRow(r);
        }
        window.findChild<QAction*>(QStringLiteral("attachAction"))->trigger();
    };

    QString error;
    const QString aa = scripts->addScript(QStringLiteral("Memory"), QStringLiteral("[ENABLE]\nalloc(restartmem, 100)\n"
                                                                                   "registersymbol(restartmem)\nrestartmem:\n  dd #5\n"
                                                                                   "[DISABLE]\nunregistersymbol(restartmem)\n"
                                                                                   "dealloc(restartmem)\n"));
    for (int round = 0; round < 2; ++round) {
        QProcess game;
        mmod::Address hunger = 0;
        startGame(game, &hunger);
        if (QTest::currentTestFailed()) return;
        attachTo(game.processId());
        QVERIFY(window.windowTitle().contains(QStringLiteral("MMOD-TestTarget")));
        const QString keeper = round == 0
                                   ? scripts->addScript(QStringLiteral("Keeper"),
                                                        QStringLiteral("createTimer(10, function() writeInteger(0x%1, 5000000) end)\n"
                                                                       "function onDisable() writeInteger(0x%1, 1) unreal.setGameSpeed(1) end\n")
                                                            .arg(hunger, 0, 16),
                                                        true)
                                   : QStringLiteral("Keeper");
        if (round == 1) {
            scripts->setText(keeper, QStringLiteral("createTimer(10, function() writeInteger(0x%1, 5000000) end)\n").arg(hunger, 0, 16));
        }
        QVERIFY2(scripts->setEnabled(aa, true, &error), qPrintable(error));
        QVERIFY2(scripts->setEnabled(keeper, true, &error), qPrintable(error));
        auto process = mmod::Process::open(static_cast<std::uint32_t>(game.processId()));
        QTRY_VERIFY(process.read<std::int32_t>(hunger).value_or(0) >= 4'999'990);
        if (round == 1) {
            QVERIFY(scripts->setEnabled(keeper, false, &error));
            QVERIFY(scripts->setEnabled(aa, false, &error));
            window.findChild<QAction*>(QStringLiteral("detachAction"))->trigger();
            game.kill();
            game.waitForFinished(5000);
            break;
        }
        // The game closes: MMOD notices within a couple of seconds.
        game.kill();
        QVERIFY(game.waitForFinished(5000));
        QTRY_VERIFY_WITH_TIMEOUT(!scripts->isEnabled(aa) && !scripts->isEnabled(keeper), 5000);
        QVERIFY2(mainLog->toPlainText().contains(QStringLiteral("The game closed, so these scripts are off now: Memory, Keeper")),
                 qPrintable(mainLog->toPlainText().right(400)));
        QVERIFY(!mainLog->toPlainText().contains(QStringLiteral("still active in the game")));
        QVERIFY2(!scriptLog->toPlainText().contains(QStringLiteral("onDisable")), qPrintable(scriptLog->toPlainText()));
    }
    window.newProject();
}

// The Process overview shows the anti-cheat check, and Tools > Test the in-game helper loads the
// helper into the practice program, checks it answers and removes it.
void MemoryPanelTest::inGameHelper() {
    mmod::app::MainWindow window;
    window.resize(1440, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    bool ok = true;
    QCOMPARE(window.testHelper(&ok), QStringLiteral("Attach to a game first."));
    QVERIFY(!ok);
    window.findChild<QLineEdit*>(QStringLiteral("searchBox"))->setText(QStringLiteral("MMOD-TestTarget"));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    for (int r = 0; r < processes->model()->rowCount(); ++r) {
        if (processes->model()->index(r, 1).data().toString() == QString::number(pid_)) processes->selectRow(r);
    }
    window.findChild<QAction*>(QStringLiteral("attachAction"))->trigger();
    QCOMPARE(window.findChild<QLabel*>(QStringLiteral("overviewAntiCheat"))->text(), QStringLiteral("None found."));
    QVERIFY(window.findChild<QAction*>(QStringLiteral("testHelperAction")));

    const QString result = window.testHelper(&ok);
    QVERIFY2(ok, qPrintable(result));
    QVERIFY2(result.contains(QStringLiteral("answered (pong %1 %2)").arg(mmod::kHelperProtocol).arg(pid_)), qPrintable(result));
    auto process = mmod::Process::open(pid_);
    QVERIFY(!mmod::helper_loaded(process));
    QVERIFY(window.findChild<QPlainTextEdit*>(QStringLiteral("logView"))->toPlainText().contains(QStringLiteral("its helper loaded")));
    window.newProject();
}

// The Unity tab on the practice program's fake Unity game: connect, browse classes and objects,
// change a value, add a field to the address list by its Mono path, and find it again after the
// game restarts. Detaching takes the helper out of the game.
// Unity tab > Scene: the loaded scene's objects (the fake IL2CPP game's), opened like folders, and
// changed from the window.
// A game that doesn't draw with Direct3D 11: the game view says so, and takes its camera out again.
void MemoryPanelTest::unityGameViewWithoutPictures() {
    QProcess game;
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("MMOD_FAKE_NO_D3D"), QStringLiteral("1"));
    game.setProcessEnvironment(env);
    game.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {QStringLiteral("--il2cpp")});
    QVERIFY(game.waitForStarted(5000));
    QString output;
    for (int i = 0; i < 50 && !output.contains(QStringLiteral("[q] quit")); ++i) {
        game.waitForReadyRead(100);
        output += QString::fromLocal8Bit(game.readAllStandardOutput());
    }
    mmod::app::MainWindow window;
    window.resize(1440, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.findChild<QAction*>(QStringLiteral("refreshProcessesAction"))->trigger();
    window.findChild<QLineEdit*>(QStringLiteral("searchBox"))->setText(QStringLiteral("MMOD-TestTarget"));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    for (int r = 0; r < processes->model()->rowCount(); ++r) {
        if (processes->model()->index(r, 1).data().toString() == QString::number(game.processId())) processes->selectRow(r);
    }
    window.findChild<QAction*>(QStringLiteral("attachAction"))->trigger();
    auto* panel = window.findChild<mmod::app::UnityPanel*>(QStringLiteral("unityPanel"));
    QVERIFY(panel && panel->isUnityGame());
    QString error;
    QVERIFY2(panel->connectToGame(&error), qPrintable(error));
    auto* view = panel->findChild<mmod::app::UnitySceneView*>(QStringLiteral("unitySceneView"));
    auto* map = view->openMap(-1001, QStringLiteral("Player"));
    QVERIFY(map);
    QVERIFY(!map->setGameView(true, &error));
    QVERIFY2(error.contains(QStringLiteral("Direct3D 11")), qPrintable(error));
    QVERIFY(!map->gameViewOn());
    view->refresh();
    auto* tree = view->findChild<QTreeWidget*>(QStringLiteral("unitySceneTree"));
    QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItemCount() == 1, 5000);
    QVERIFY(tree->findItems(QStringLiteral("MMOD map camera"), Qt::MatchRecursive).isEmpty());
    map->close();
    game.kill();
    game.waitForFinished(3000);
}

// IL2CPP games: the C# view shows the class's outline (static values filled in); a static value,
// an object field's value (in every object) and a void method made to do nothing go into the game,
// a method whose code IL2CPP shares with another is refused, and Revoke puts it all back.
void MemoryPanelTest::il2cppOutlineEdits() {
    QProcess game;
    game.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {QStringLiteral("--il2cpp")});
    QVERIFY(game.waitForStarted(5000));
    QString output;
    for (int i = 0; i < 50 && !output.contains(QStringLiteral("[q] quit")); ++i) {
        game.waitForReadyRead(100);
        output += QString::fromLocal8Bit(game.readAllStandardOutput());
    }
    mmod::app::MainWindow window;
    window.resize(1440, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.findChild<QAction*>(QStringLiteral("refreshProcessesAction"))->trigger();
    window.findChild<QLineEdit*>(QStringLiteral("searchBox"))->setText(QStringLiteral("MMOD-TestTarget"));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    for (int r = 0; r < processes->model()->rowCount(); ++r) {
        if (processes->model()->index(r, 1).data().toString() == QString::number(game.processId())) processes->selectRow(r);
    }
    window.findChild<QAction*>(QStringLiteral("attachAction"))->trigger();
    auto* panel = window.findChild<mmod::app::UnityPanel*>(QStringLiteral("unityPanel"));
    QVERIFY(panel && panel->isUnityGame());
    QString error;
    QVERIFY2(panel->connectToGame(&error), qPrintable(error));
    const auto pid = static_cast<std::uint32_t>(game.processId());
    auto client = mmod::app::MonoLink::instance().client(pid);
    QVERIFY(client);
    auto process = mmod::Process::open(pid);
    const auto stats = client->find("Game.PlayerStats");
    QVERIFY(stats);
    const auto fields = client->all_fields(*stats);
    const auto players = mmod::mono::find_instances(process, *stats, 10, &fields);
    QCOMPARE(players.size(), std::size_t{2});
    std::uint32_t healthAt = 0, countAt = 0;
    for (const auto& f : stats->fields) {
        if (f.name == "health") healthAt = f.offset;
        if (f.name == "count") countAt = f.offset;
    }
    auto health = [&](std::size_t i) { return process.read<float>(players[i] + healthAt).value_or(-1); };
    auto count = [&] { return process.read<std::int32_t>(stats->static_data + countAt).value_or(-1); };
    const float health0 = health(0), health1 = health(1);
    const std::int32_t count0 = count();
    const auto takeDamage = client->method_address("Game.PlayerStats:TakeDamage");
    QVERIFY(takeDamage);
    const auto firstByte = process.read<std::uint8_t>(*takeDamage).value_or(0);

    QVERIFY(panel->showClass(QStringLiteral("Game.PlayerStats")));
    auto* button = window.findChild<QPushButton*>(QStringLiteral("unityCSharpButton"));
    QVERIFY(button->isEnabled());
    QCOMPARE(button->text(), QStringLiteral("C# outline"));
    button->click();
    auto* decompiled = window.findChild<mmod::app::DecompilePanel*>(QStringLiteral("decompilePanel"));
    const QString shown = decompiled->code();
    QVERIFY2(shown.contains(QStringLiteral("public static int count = %1;").arg(count0)), qPrintable(shown));
    auto* view = decompiled->findChild<QPlainTextEdit*>(QStringLiteral("decompileView"));
    auto* edit = decompiled->findChild<QPushButton*>(QStringLiteral("csharpEditButton"));
    auto* apply = decompiled->findChild<QPushButton*>(QStringLiteral("csharpApplyButton"));
    auto* revoke = decompiled->findChild<QPushButton*>(QStringLiteral("csharpRevokeButton"));
    auto* status = decompiled->findChild<QLabel*>(QStringLiteral("csharpEditStatus"));
    QVERIFY(view && edit && apply && revoke && status);
    edit->click();

    // get_Health's code is also Inventory.get_Weight's: refused (once MMOD has gone through the methods).
    QString changed = shown;
    view->setPlainText(changed.replace(QStringLiteral("get_Health() { }"), QStringLiteral("get_Health() { return 5f; }")));
    for (int i = 0; i < 100 && !status->text().contains(QStringLiteral("shared")); ++i) {
        apply->click();
        QTest::qWait(100);
    }
    QVERIFY2(status->text().contains(QStringLiteral("shared with 1 other method")), qPrintable(status->text()));
    changed = shown;
    view->setPlainText(changed.replace(QStringLiteral("TakeDamage(float amount) { }"), QStringLiteral("TakeDamage(float amount) { health = 1; }")));
    apply->click();
    QVERIFY2(status->text().contains(QStringLiteral("return a fixed value")), qPrintable(status->text()));

    changed = shown;
    changed.replace(QStringLiteral("public static int count = %1;").arg(count0), QStringLiteral("public static int count = 9;"));
    changed.replace(QStringLiteral("private float health;"), QStringLiteral("private float health = 9.5f;"));
    changed.replace(QStringLiteral("TakeDamage(float amount) { }"), QStringLiteral("TakeDamage(float amount) { return; }"));
    view->setPlainText(changed);
    apply->click();
    QVERIFY2(status->text().startsWith(QStringLiteral("Applied")), qPrintable(status->text()));
    QVERIFY2(status->text().contains(QStringLiteral("health was set in 2 Game.PlayerStats object(s)")), qPrintable(status->text()));
    QCOMPARE(count(), 9);
    QCOMPARE(health(0), 9.5f);
    QCOMPARE(health(1), 9.5f);
    QCOMPARE(process.read<std::uint8_t>(*takeDamage).value_or(0), std::uint8_t{0xC3});  // ret
    QCOMPARE(mmod::app::CSharpEdits::instance().edits(pid).size(), 3);

    revoke->click();
    QVERIFY2(status->text().startsWith(QStringLiteral("Revoked")), qPrintable(status->text()));
    QCOMPARE(count(), count0);
    QCOMPARE(health(0), health0);
    QCOMPARE(health(1), health1);
    QCOMPARE(process.read<std::uint8_t>(*takeDamage).value_or(0), firstByte);
    QVERIFY(mmod::app::CSharpEdits::instance().edits(pid).isEmpty());
    window.findChild<QAction*>(QStringLiteral("detachAction"))->trigger();
    game.kill();
    game.waitForFinished(3000);
}

void MemoryPanelTest::unitySceneView() {
    QProcess game;
    game.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {QStringLiteral("--il2cpp")});
    QVERIFY(game.waitForStarted(5000));
    QString output;
    for (int i = 0; i < 50 && !output.contains(QStringLiteral("[q] quit")); ++i) {
        game.waitForReadyRead(100);
        output += QString::fromLocal8Bit(game.readAllStandardOutput());
    }
    mmod::app::MainWindow window;
    window.resize(1440, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.findChild<QAction*>(QStringLiteral("refreshProcessesAction"))->trigger();
    window.findChild<QLineEdit*>(QStringLiteral("searchBox"))->setText(QStringLiteral("MMOD-TestTarget"));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    for (int r = 0; r < processes->model()->rowCount(); ++r) {
        if (processes->model()->index(r, 1).data().toString() == QString::number(game.processId())) processes->selectRow(r);
    }
    window.findChild<QAction*>(QStringLiteral("attachAction"))->trigger();
    auto* panel = window.findChild<mmod::app::UnityPanel*>(QStringLiteral("unityPanel"));
    QVERIFY(panel && panel->isUnityGame());
    QString error;
    QVERIFY2(panel->connectToGame(&error), qPrintable(error));

    auto* pages = panel->findChild<QTabWidget*>(QStringLiteral("unityPages"));
    auto* view = panel->findChild<mmod::app::UnitySceneView*>(QStringLiteral("unitySceneView"));
    QVERIFY(pages && view);
    pages->setCurrentWidget(view);  // the first look reads the scene
    auto* tree = view->findChild<QTreeWidget*>(QStringLiteral("unitySceneTree"));
    QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 1, 5000);
    QTreeWidgetItem* scene = tree->topLevelItem(0);
    QCOMPARE(scene->text(0), QStringLiteral("Scene: FakeLevel"));
    QCOMPARE(scene->childCount(), 3);  // Player, Light, Secret
    QTreeWidgetItem* player = scene->child(0);
    QCOMPARE(player->text(0), QStringLiteral("Player"));
    QCOMPARE(player->checkState(1), Qt::Checked);
    QCOMPARE(player->text(2), QStringLiteral("1.5, 0, -2"));
    QCOMPARE(scene->child(2)->checkState(1), Qt::Unchecked);  // Secret is switched off
    player->setExpanded(true);
    QTRY_COMPARE_WITH_TIMEOUT(player->childCount(), 1, 5000);
    QCOMPARE(player->child(0)->text(0), QStringLiteral("Hat"));
    // Selecting it lists its components; the game's own one opens with its fields in Classes.
    tree->setCurrentItem(player);
    auto* components = view->findChild<QListWidget*>(QStringLiteral("unitySceneComponents"));
    QTRY_COMPARE_WITH_TIMEOUT(components->count(), 2, 5000);
    QVERIFY(components->item(1)->text().startsWith(QStringLiteral("PlayerHealth")));
    QVERIFY2(panel->showObject(components->item(1)->data(Qt::UserRole).toULongLong(), &error), qPrintable(error));
    QCOMPARE(pages->currentIndex(), 0);
    pages->setCurrentWidget(view);
    screenshot(&window, QStringLiteral("unity-scene"));

    // Changes go to the game and show in the tree.
    QVERIFY2(view->setValue(-1001, QStringLiteral("position"), QStringLiteral("2,3,4"), &error), qPrintable(error));
    QCOMPARE(player->text(2), QStringLiteral("2, 3, 4"));
    scene->child(2)->setCheckState(1, Qt::Checked);  // show Secret: through the Active box
    view->refresh();
    QCOMPARE(tree->topLevelItem(0)->child(2)->checkState(1), Qt::Checked);
    QCOMPARE(tree->topLevelItem(0)->child(0)->text(2), QStringLiteral("2, 3, 4"));
    QVERIFY(!view->setValue(99999, QStringLiteral("position"), QStringLiteral("1,1,1"), &error));
    QVERIFY(error.contains(QStringLiteral("no object with that ID")));

    // Spawn…: the loaded prefabs, a copy placed where the camera looks, and taken out again.
    {
        auto* spawn = view->findChild<QPushButton*>(QStringLiteral("unitySpawn"));
        QVERIFY(spawn && spawn->isEnabled());
        spawn->click();
        auto* dialog = view->findChild<QDialog*>(QStringLiteral("unitySpawnDialog"));
        QVERIFY(dialog);
        auto* prefabs = dialog->findChild<QListWidget*>(QStringLiteral("unitySpawnPrefabs"));
        dialog->findChild<QPushButton*>(QStringLiteral("unitySpawnFind"))->click();
        QCOMPARE(prefabs->count(), 1);
        QCOMPARE(prefabs->item(0)->text(), QStringLiteral("Crate"));
        prefabs->setCurrentRow(0);
        dialog->findChild<QPushButton*>(QStringLiteral("unitySpawnPlace"))->click();
        auto* status = dialog->findChild<QLabel*>(QStringLiteral("unitySpawnStatus"));
        QVERIFY2(status->text().contains(QStringLiteral("0,0,-2")), qPrintable(status->text()));
        auto* placed = dialog->findChild<QListWidget*>(QStringLiteral("unitySpawnPlaced"));
        QCOMPARE(placed->count(), 1);
        QCOMPARE(view->spawned().size(), std::size_t{1});
        dialog->findChild<QPushButton*>(QStringLiteral("unitySpawnRemoveAll"))->click();
        QCOMPARE(placed->count(), 0);
        QVERIFY(view->spawned().empty());
        // Also the ones not loaded: the practice program has no Unity files, and says so.
        dialog->findChild<QCheckBox*>(QStringLiteral("unitySpawnAllPrefabs"))->setChecked(true);
        dialog->findChild<QPushButton*>(QStringLiteral("unitySpawnFind"))->click();
        QVERIFY2(status->text().contains(QStringLiteral("globalgamemanagers")), qPrintable(status->text()));
        dialog->close();
    }

    // The map, with Player as the player: the scene's objects from above (Unity's X right and Z
    // up the map), in metres; going somewhere at the player's height moves it there.
    auto* map = view->openMap(-1001, QStringLiteral("Player"));
    QVERIFY(map);
    auto* mapStatus = map->findChild<QLabel*>(QStringLiteral("mapStatus"));
    QTRY_VERIFY_WITH_TIMEOUT(mapStatus->text().contains(QStringLiteral("actor")), 10000);
    QVERIFY2(map->goTo(5, -6, true, &error), qPrintable(error));  // map x 5, y -6: Unity x 5, z 6
    view->refresh();
    QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItem(0)->child(0)->text(2), QStringLiteral("5, 3, 6"), 5000);

    // Open map finds the player itself (the one object tagged Player).
    {
        QString why;
        const auto found = view->findPlayer(&why);
        QVERIFY2(found && found->first == -1001 && found->second == QStringLiteral("Player"), qPrintable(why));
    }
    // Game view: MMOD's camera above the player, its pictures copied off the graphics card and shown
    // north up (the fake game stores them upside down, as Unity does: south red, north green).
    QVERIFY2(map->setGameView(true, &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(map->picturesTaken() > 0 && !map->gameView()->frame().isNull(), 10000);
    {
        const QImage picture = map->gameView()->frame();
        const QRgb top = picture.pixel(picture.width() / 2, 2);
        const QRgb bottom = picture.pixel(picture.width() / 2, picture.height() - 3);
        QVERIFY2(qGreen(top) > qRed(top) && qRed(bottom) > qGreen(bottom),
                 qPrintable(QStringLiteral("top %1, bottom %2").arg(top, 0, 16).arg(bottom, 0, 16)));
    }
    view->refresh();
    QTRY_VERIFY_WITH_TIMEOUT(!tree->findItems(QStringLiteral("MMOD map camera"), Qt::MatchRecursive).isEmpty(), 5000);
    // Double-click the picture's middle: onto the floor below the camera (the game's physics: the
    // fake world's floor is at height 0), standing on it.
    QVERIFY2(map->goToPicked(0.5, 0.5, &error), qPrintable(error));
    view->refresh();
    QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItem(0)->child(0)->text(2).startsWith(QStringLiteral("5, 1.2")), 5000);
    // Off: the camera is taken out of the game.
    QVERIFY(map->setGameView(false, &error));
    view->refresh();
    QTRY_VERIFY_WITH_TIMEOUT(tree->findItems(QStringLiteral("MMOD map camera"), Qt::MatchRecursive).isEmpty(), 5000);
    map->close();
    game.kill();
    game.waitForFinished(3000);
}

void MemoryPanelTest::unityPanel() {
    auto startGame = [](QProcess& game) {
        game.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {QStringLiteral("--mono")});
        if (!game.waitForStarted(5000)) return mmod::Address{0};
        const QRegularExpression line(QStringLiteral(R"(mono player \(Game.PlayerStats\)\s+at 0x([0-9A-Fa-f]+))"));
        QString output;
        for (int i = 0; i < 50 && !line.match(output).hasMatch(); ++i) {
            game.waitForReadyRead(100);
            output += QString::fromLocal8Bit(game.readAllStandardOutput());
        }
        return static_cast<mmod::Address>(line.match(output).captured(1).toULongLong(nullptr, 16));
    };
    QProcess game;
    mmod::Address player = startGame(game);
    QVERIFY(player != 0);

    mmod::app::MainWindow window;
    window.resize(1440, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto attach = [&](qint64 pid) {
        window.findChild<QAction*>(QStringLiteral("refreshProcessesAction"))->trigger();
        window.findChild<QLineEdit*>(QStringLiteral("searchBox"))->setText(QStringLiteral("MMOD-TestTarget"));
        auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
        for (int r = 0; r < processes->model()->rowCount(); ++r) {
            if (processes->model()->index(r, 1).data().toString() == QString::number(pid)) processes->selectRow(r);
        }
        window.findChild<QAction*>(QStringLiteral("attachAction"))->trigger();
    };
    attach(game.processId());
    auto* panel = window.findChild<mmod::app::UnityPanel*>(QStringLiteral("unityPanel"));
    QVERIFY(panel);
    QVERIFY(panel->isUnityGame());
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("mainTabs"));
    QCOMPARE(tabs->currentWidget(), static_cast<QWidget*>(panel));  // Unity games open on the Unity tab
    QVERIFY(window.findChild<QPushButton*>(QStringLiteral("unityConnectButton"))->isVisible());

    QString error;
    QVERIFY2(panel->connectToGame(&error), qPrintable(error));
    QVERIFY(!window.findChild<QPushButton*>(QStringLiteral("unityConnectButton"))->isVisible());
    // The game's own classes are listed.
    auto* classes = window.findChild<QTreeWidget*>(QStringLiteral("unityClassList"));
    QCOMPARE(classes->topLevelItemCount(), 7);
    // An obfuscated class: listed by its stand-in, the game's own name in the tooltip.
    panel->searchFor(QStringLiteral("Class_SDM0EEAA"));
    QCOMPARE(classes->topLevelItemCount(), 1);
    QCOMPARE(classes->topLevelItem(0)->text(0), QStringLiteral("Ns_PJCZG692.Class_SDM0EEAA"));
    QVERIFY(classes->topLevelItem(0)->toolTip(0).contains(QStringLiteral("obfuscated")));
    // Renamed: listed by the new name, which a new project forgets.
    QVERIFY2(panel->rename(QStringLiteral("Class_SDM0EEAA"), QStringLiteral("Ghost"), &error), qPrintable(error));
    panel->searchFor(QStringLiteral("Ghost"));
    QCOMPARE(classes->topLevelItemCount(), 1);
    QCOMPARE(classes->topLevelItem(0)->text(0), QStringLiteral("Ns_PJCZG692.Ghost"));
    QVERIFY(!panel->rename(QStringLiteral("Ghost"), QStringLiteral("PlayerStats"), &error));  // taken
    window.newProject();
    panel->searchFor(QStringLiteral("Class_SDM0EEAA"));
    QCOMPARE(classes->topLevelItemCount(), 1);
    // Suggestions for it: the class (from GameManager.ghost) and its singleton field.
    QVERIFY2(panel->showClass(QStringLiteral("Class_SDM0EEAA"), &error), qPrintable(error));
    QVERIFY(window.findChild<QPushButton*>(QStringLiteral("unitySuggestNamesButton"))->isVisible());
    QCOMPARE(panel->suggestions().size(), std::size_t{2});
    // A game whose real names are in another alphabet: no stand-ins.
    auto* alphabets = window.findChild<QCheckBox*>(QStringLiteral("unityOtherAlphabetsBox"));
    QVERIFY(alphabets && alphabets->isChecked());
    alphabets->setChecked(false);
    panel->searchFor(QStringLiteral("Class_SDM0EEAA"));
    QCOMPARE(classes->topLevelItemCount(), 0);
    panel->searchFor(QString::fromUtf8("\xE0\xB4\xA2\xE0\xB4\xA3"));
    QCOMPARE(classes->topLevelItemCount(), 1);
    window.newProject();  // back to the default
    QVERIFY(alphabets->isChecked());
    panel->searchFor(QStringLiteral("Class_SDM0EEAA"));
    QCOMPARE(classes->topLevelItemCount(), 1);
    panel->searchFor(QStringLiteral("player"));
    QCOMPARE(classes->topLevelItemCount(), 1);
    QCOMPARE(classes->topLevelItem(0)->text(0), QStringLiteral("Game.PlayerStats"));

    // A class: static fields with their values, expandable into the objects they lead to.
    QVERIFY2(panel->showClass(QStringLiteral("Game.GameManager"), &error), qPrintable(error));
    auto* tree = window.findChild<QTreeWidget*>(QStringLiteral("unityTree"));
    auto find = [&](QTreeWidgetItem* parent, const QString& name) -> QTreeWidgetItem* {
        const int count = parent ? parent->childCount() : tree->topLevelItemCount();
        for (int i = 0; i < count; ++i) {
            auto* item = parent ? parent->child(i) : tree->topLevelItem(i);
            if (item->text(0) == name) return item;
        }
        return nullptr;
    };
    auto* statics = find(nullptr, QStringLiteral("Static fields"));
    QVERIFY(statics);
    QTRY_COMPARE(find(statics, QStringLiteral("difficulty"))->text(1), QStringLiteral("2"));
    auto* instance = find(statics, QStringLiteral("instance"));
    QVERIFY(instance);
    instance->setExpanded(true);
    auto* playerItem = find(instance, QStringLiteral("player"));
    QVERIFY(playerItem);
    playerItem->setExpanded(true);
    auto* gold = find(playerItem, QStringLiteral("gold"));
    QVERIFY(gold);
    QTRY_COMPARE(gold->text(1), QStringLiteral("250"));
    QTRY_COMPARE(find(playerItem, QStringLiteral("name"))->text(1), QStringLiteral("\"Gnome\""));
    QVERIFY2(panel->setValue(gold, QStringLiteral("300"), &error), qPrintable(error));
    auto process = mmod::Process::open(static_cast<std::uint32_t>(game.processId()));
    QCOMPARE(process.read<std::int32_t>(player + 0x14).value_or(0), 300);

    // Add it to the address list: it keeps its Mono path.
    tree->setCurrentItem(gold);
    window.findChild<QPushButton*>(QStringLiteral("unityAddButton"))->click();
    auto* list = window.findChild<QTableView*>(QStringLiteral("addressListView"));
    QVERIFY(list);
    auto* model = qobject_cast<mmod::app::AddressListModel*>(list->model());
    QVERIFY(model);
    QCOMPARE(model->rowCount(), 1);
    QCOMPARE(model->entry(0).source, QStringLiteral("mono:Game.GameManager.instance.player.gold"));

    // The class's C# source, shown in the Decompile tab.
    QVERIFY(panel->showClass(QStringLiteral("Game.PlayerStats")));
    window.findChild<QPushButton*>(QStringLiteral("unityCSharpButton"))->click();
    auto* decompiled = window.findChild<mmod::app::DecompilePanel*>(QStringLiteral("decompilePanel"));
    QTRY_VERIFY2(decompiled->code().contains(QStringLiteral("public void TakeDamage(float amount)")), qPrintable(decompiled->code()));
    QCOMPARE(tabs->currentWidget(), static_cast<QWidget*>(decompiled));

    // Edited C#: a mistake names its line, a changed field is refused, and a changed method runs in
    // the game (the fake Mono's stand-in for the compiled edit of TakeDamage sets health to 777)
    // until it's revoked.
    {
        auto* view = decompiled->findChild<QPlainTextEdit*>(QStringLiteral("decompileView"));
        auto* edit = decompiled->findChild<QPushButton*>(QStringLiteral("csharpEditButton"));
        auto* apply = decompiled->findChild<QPushButton*>(QStringLiteral("csharpApplyButton"));
        auto* revoke = decompiled->findChild<QPushButton*>(QStringLiteral("csharpRevokeButton"));
        auto* status = decompiled->findChild<QLabel*>(QStringLiteral("csharpEditStatus"));
        QVERIFY(view && edit && apply && revoke && status);
        QVERIFY(edit->isVisible() && view->isReadOnly() && !apply->isEnabled() && !revoke->isEnabled());
        const QString shown = view->toPlainText();
        edit->click();
        QVERIFY(!view->isReadOnly());
        QVERIFY(!apply->isEnabled());  // nothing changed yet
        QString changed = shown;
        view->setPlainText(changed.replace(QStringLiteral("health -= amount;"), QStringLiteral("health -= nonsense;")));
        QVERIFY(apply->isEnabled());
        apply->click();
        QTRY_VERIFY_WITH_TIMEOUT(status->text().contains(QStringLiteral("nonsense")), 60000);
        QVERIFY2(status->text().startsWith(QStringLiteral("Line ")), qPrintable(status->text()));
        QVERIFY(!revoke->isEnabled());
        // A field's type can't change; its value can: set in each PlayerStats object, and put back.
        changed = shown;
        view->setPlainText(changed.replace(QStringLiteral("public int gold = 250;"), QStringLiteral("public long gold = 250;")));
        apply->click();
        QTRY_VERIFY_WITH_TIMEOUT(status->text().contains(QStringLiteral("Only the code inside methods")), 60000);
        changed = shown;
        view->setPlainText(changed.replace(QStringLiteral("public int gold = 250;"), QStringLiteral("public int gold = 9;")));
        apply->click();
        QTRY_VERIFY_WITH_TIMEOUT(status->text().startsWith(QStringLiteral("Applied")), 60000);
        QVERIFY2(status->text().contains(QStringLiteral("gold was set in 2 Game.PlayerStats object(s)")), qPrintable(status->text()));
        QCOMPARE(process.read<std::int32_t>(player + 0x14).value_or(0), 9);
        changed = shown;
        view->setPlainText(changed.replace(QStringLiteral("public int gold = 250;"), QStringLiteral("public int gold = Count();")));
        apply->click();
        QTRY_VERIFY_WITH_TIMEOUT(status->text().contains(QStringLiteral("written out")), 60000);
        revoke->click();
        QCOMPARE(process.read<std::int32_t>(player + 0x14).value_or(0), 300);  // its own value again
        changed = shown;
        view->setPlainText(changed.replace(QStringLiteral("health -= amount;"), QStringLiteral("health -= amount * 2f;")));
        apply->click();
        QTRY_VERIFY_WITH_TIMEOUT(status->text().startsWith(QStringLiteral("Applied")), 60000);
        QVERIFY(status->text().contains(QStringLiteral("TakeDamage")));
        QVERIFY(revoke->isEnabled());

        // Save as mod: this "game" has no BepInEx, which is said; made against stand-ins for
        // BepInEx 5 and Harmony, the plugin comes out (an object's value can't go in it).
        auto* saveMod = decompiled->findChild<QPushButton*>(QStringLiteral("csharpSaveModButton"));
        QVERIFY(saveMod && saveMod->isEnabled());
        saveMod->click();
        QVERIFY2(status->text().contains(QStringLiteral("install BepInEx 5")), qPrintable(status->text()));
        {
            auto client = mmod::app::MonoLink::instance().client(static_cast<std::uint32_t>(game.processId()));
            QString modded = changed;
            modded.replace(QStringLiteral("public int gold = 250;"), QStringLiteral("public int gold = 9;"));
            QStringList skipped;
            QString problem;
            const auto folder = mmod::app::CSharpEdits::instance().saveAsMod(
                *client, QStringLiteral("Game.PlayerStats"), {}, shown, modded,
                QCoreApplication::applicationDirPath() + QStringLiteral("/bepinex_stub/core"), QStringLiteral("PlayerStats edits (MMOD)"),
                &skipped, &problem);
            QVERIFY2(folder, qPrintable(problem));
            const QStringList dlls = QDir(*folder).entryList({QStringLiteral("*.dll")}, QDir::Files);
            QCOMPARE(dlls.size(), 1);
            QVERIFY(dlls[0].startsWith(QStringLiteral("MMODMod_PlayerStats_")));
            QFile dll(QDir(*folder).filePath(dlls[0]));
            QVERIFY(dll.open(QIODevice::ReadOnly));
            const QByteArray bytes = dll.readAll();
            QVERIFY(bytes.contains("HarmonyLib") && bytes.contains("BepInPlugin") && bytes.contains("__Edited_"));
            dll.close();
            QCOMPARE(skipped, QStringList{QStringLiteral("gold")});
            QDir(*folder).removeRecursively();
        }

        auto client = mmod::app::MonoLink::instance().client(static_cast<std::uint32_t>(game.processId()));
        QVERIFY(client);
        const auto stats = client->find("Game.PlayerStats");
        QVERIFY(stats);
        std::uint32_t healthAt = 0;
        for (const auto& f : stats->fields) {
            if (f.name == "health") healthAt = f.offset;
        }
        QVERIFY(healthAt != 0);
        const std::string on = "object:" + QString::number(player, 16).toStdString();
        auto health = [&] {
            float h = 0;
            process.read(player + healthAt, &h, sizeof h);
            return h;
        };
        std::string why;
        QVERIFY2(client->call_on(process, on, "Game.PlayerStats:TakeDamage", {"5"}, &why), why.c_str());
        QCOMPARE(health(), 777.0f);
        revoke->click();
        QVERIFY(status->text().startsWith(QStringLiteral("Revoked")));
        QVERIFY(!revoke->isEnabled());
        QVERIFY2(client->call_on(process, on, "Game.PlayerStats:TakeDamage", {"5"}, &why), why.c_str());
        QCOMPARE(health(), 772.0f);
        // Edited again, then detached: the game's own code comes back.
        view->setPlainText(changed);
        apply->click();
        QTRY_VERIFY_WITH_TIMEOUT(status->text().startsWith(QStringLiteral("Applied")), 60000);
        QCOMPARE(mmod::app::CSharpEdits::instance().edits(static_cast<std::uint32_t>(game.processId())).size(), 1);
    }

    // Objects of a class.
    QVERIFY(panel->showClass(QStringLiteral("Game.PlayerStats")));
    QCOMPARE(panel->findObjects(), 2);

    // Detach: the helper leaves. Restart the game, attach and connect: the entry is found again.
    window.findChild<QAction*>(QStringLiteral("detachAction"))->trigger();
    QVERIFY(!mmod::helper_loaded(process));
    QVERIFY(mmod::app::CSharpEdits::instance().edits(static_cast<std::uint32_t>(game.processId())).isEmpty());
    QVERIFY(window.findChild<QPlainTextEdit*>(QStringLiteral("logView"))->toPlainText().contains(
        QStringLiteral("Put back the game's own code and values of 1 C# edit(s).")));
    QTest::qWait(700);  // the Unity tab's refresh timer must not touch the closed game
    game.kill();
    game.waitForFinished(5000);
    QProcess again;
    player = startGame(again);
    QVERIFY(player != 0);
    attach(again.processId());
    // Until it's found again in this run of the game, the entry isn't read (or written).
    QTest::qWait(300);
    QCOMPARE(model->index(0, mmod::app::AddressListModel::ValueColumn).data().toString(), QStringLiteral("??"));
    QVERIFY(window.findChild<QPlainTextEdit*>(QStringLiteral("logView"))->toPlainText().contains(QStringLiteral("when you press Connect")));
    QVERIFY2(panel->connectToGame(&error), qPrintable(error));
    auto* log = window.findChild<QPlainTextEdit*>(QStringLiteral("logView"));
    QVERIFY2(log->toPlainText().contains(QStringLiteral("Found 1 address list entry(s) again by their Mono path")),
             qPrintable(log->toPlainText().right(500)));
    QTRY_COMPARE(model->index(0, mmod::app::AddressListModel::ValueColumn).data().toString(), QStringLiteral("250"));
    window.findChild<QAction*>(QStringLiteral("detachAction"))->trigger();
    again.kill();
    again.waitForFinished(5000);
    window.newProject();
}

// The Decompile tab: the game's hunger code as C, and the practice program opened from disk, with
// its functions listed and calls through imports named.
void MemoryPanelTest::decompileTab() {
    mmod::app::MainWindow window;
    window.resize(1440, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.findChild<QAction*>(QStringLiteral("refreshProcessesAction"))->trigger();
    window.findChild<QLineEdit*>(QStringLiteral("searchBox"))->setText(QStringLiteral("MMOD-TestTarget"));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    for (int r = 0; r < processes->model()->rowCount(); ++r) {
        if (processes->model()->index(r, 1).data().toString() == QString::number(pid_)) processes->selectRow(r);
    }
    window.findChild<QAction*>(QStringLiteral("attachAction"))->trigger();
    auto* panel = window.findChild<mmod::app::DecompilePanel*>(QStringLiteral("decompilePanel"));
    QVERIFY(panel);

    // Only the engine tabs that apply (the practice program has a fake Unreal Engine, no Unity),
    // and the engine in the status bar; each tab says what it's for.
    {
        auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("mainTabs"));
        auto* unreal = window.findChild<QWidget*>(QStringLiteral("unrealPanel"));
        auto* unity = window.findChild<QWidget*>(QStringLiteral("unityPanel"));
        QTRY_VERIFY_WITH_TIMEOUT(tabs->isTabVisible(tabs->indexOf(unreal)), 10000);
        QVERIFY(!tabs->isTabVisible(tabs->indexOf(unity)));
        QTRY_VERIFY(window.statusBar()->findChildren<QLabel*>().size() > 0);
        bool engineShown = false;
        for (auto* label : window.statusBar()->findChildren<QLabel*>()) engineShown |= label->text().contains(QStringLiteral("Unreal Engine 5"));
        QVERIFY(engineShown);
        QVERIFY(!tabs->tabToolTip(tabs->indexOf(panel)).isEmpty());
        // Help > Getting started, and the practice program.
        window.findChild<QAction*>(QStringLiteral("gettingStartedAction"))->trigger();
        auto* guide = window.findChild<QDialog*>(QStringLiteral("gettingStartedDialog"));
        QVERIFY(guide);
        QVERIFY(window.findChild<QTextBrowser*>(QStringLiteral("gettingStartedText"))->toPlainText().contains(QStringLiteral("First Scan")));
        guide->close();
        QString why;
        QVERIFY2(window.openPracticeProgram(&why), qPrintable(why));
        const auto started = QRegularExpression(QStringLiteral(R"(Started the practice program \(PID (\d+)\))"))
                                 .match(window.findChild<QPlainTextEdit*>(QStringLiteral("logView"))->toPlainText());
        QVERIFY(started.hasMatch());
        if (HANDLE practice = OpenProcess(PROCESS_TERMINATE, FALSE, started.captured(1).toULong())) {
            TerminateProcess(practice, 0);
            CloseHandle(practice);
        }
    }

    // From the Memory tab's "Decompile this function" (the hunger instruction is inside it).
    auto* memory = window.findChild<mmod::app::MemoryPanel*>(QStringLiteral("memoryPanel"));
    emit memory->decompileRequested(hungerCode_);
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("mainTabs"));
    QCOMPARE(tabs->currentWidget(), static_cast<QWidget*>(panel));
    QVERIFY2(panel->code().contains(QStringLiteral("+ -1;")), qPrintable(panel->code()));
    QVERIFY(window.findChild<QLabel*>(QStringLiteral("decompileWhatLabel"))->text().contains(QStringLiteral("MMOD-TestTarget.exe+")));
    QString error;
    QVERIFY(!panel->decompileText(QStringLiteral("nonsense"), &error));
    QVERIFY(!error.isEmpty());

    // Your name and note for it: shown, saved with the project, and back after reopening it.
    QVERIFY2(panel->decompileAt(hungerCode_, &error), qPrintable(error));
    QVERIFY2(panel->renameShown(QStringLiteral("DrainHunger"), QStringLiteral("takes 1 off hunger"), &error), qPrintable(error));
    QVERIFY2(panel->code().startsWith(QStringLiteral("// Note: takes 1 off hunger")), qPrintable(panel->code()));
    QVERIFY(panel->code().contains(QStringLiteral("DrainHunger(")));
    // Your types and a signature: the parameter reads as a struct (saved with the project too).
    QVERIFY(!panel->setTypes(QStringLiteral("struct Broken { NoSuchType x; };"), &error));
    QVERIFY2(error.contains(QStringLiteral("struct Broken")), qPrintable(error));
    QVERIFY2(panel->setTypes(QStringLiteral("struct Hunger {\n    int value;  // 0x0\n};"), &error), qPrintable(error));
    QVERIFY(!panel->setShownSignature(QStringLiteral("void DrainHunger(NoSuchType *h)"), &error));
    QVERIFY2(panel->setShownSignature(QStringLiteral("void DrainHunger(Hunger *hunger)"), &error), qPrintable(error));
    QVERIFY2(panel->code().contains(QStringLiteral("hunger->value")), qPrintable(panel->code()));
    QCOMPARE(panel->shownSignature(), QStringLiteral("void DrainHunger(Hunger *hunger)"));
    const QString project = QDir::temp().filePath(QStringLiteral("mmod-names-%1.mmod").arg(QCoreApplication::applicationPid()));
    QVERIFY2(window.saveProject(project, &error), qPrintable(error));
    window.newProject();
    QVERIFY(panel->decompileAt(hungerCode_, &error));
    QVERIFY(!panel->code().contains(QStringLiteral("DrainHunger(")));
    QVERIFY2(window.openProject(project, &error), qPrintable(error));
    QFile::remove(project);

    // Who calls it: the hunger thread, which also sleeps (Sleep, through the import table).
    QVERIFY2(panel->decompileAt(hungerCode_, &error), qPrintable(error));
    QVERIFY(panel->code().contains(QStringLiteral("DrainHunger(")));
    QVERIFY2(panel->code().contains(QStringLiteral("hunger->value")), qPrintable(panel->code()));
    QVERIFY2(panel->showCallers(&error) >= 1, qPrintable(error));
    QVERIFY2(panel->openResult(0, &error), qPrintable(error));
    QVERIFY2(panel->code().contains(QStringLiteral("Sleep")), qPrintable(panel->code()));
    QVERIFY2(panel->code().contains(QStringLiteral("DrainHunger(")), qPrintable(panel->code()));  // the call, by your name
    // The window title, and the code that uses it.
    QVERIFY2(panel->showStrings(QStringLiteral("MMOD test target"), &error) >= 1, qPrintable(error));
    auto* results = window.findChild<QTreeWidget*>(QStringLiteral("decompileResults"));
    int title = -1;
    for (int i = 0; i < results->topLevelItemCount(); ++i) {
        if (results->topLevelItem(i)->text(1) == QStringLiteral("text16")) title = i;
    }
    QVERIFY(title >= 0);
    QVERIFY2(panel->openResult(title, &error), qPrintable(error));
    QVERIFY(results->topLevelItemCount() >= 1);
    QCOMPARE(results->topLevelItem(0)->text(1), QStringLiteral("address"));
    QVERIFY2(panel->openResult(0, &error), qPrintable(error));  // the function that sets the title
    QVERIFY2(panel->code().contains(QStringLiteral("SetConsoleTitleW")), qPrintable(panel->code().left(1500)));
    // What it calls, in the game: SetConsoleTitleW through its import slot.
    QVERIFY2(panel->showCalls(&error) >= 1, qPrintable(error));
    QVERIFY(!results->findItems(QStringLiteral("SetConsoleTitleW"), Qt::MatchContains).isEmpty());

    // The practice program from disk.
    QVERIFY2(panel->openFile(QStringLiteral(MMOD_TEST_TARGET_PATH), &error), qPrintable(error));
    auto* list = window.findChild<QTreeWidget*>(QStringLiteral("decompileFunctionList"));
    QVERIFY(list->topLevelItemCount() > 20);
    const auto entries = list->findItems(QStringLiteral("(entry point)"), Qt::MatchExactly);
    QCOMPARE(entries.size(), 1);
    // Whole-program analysis: callers are counted, and a function shows who calls it.
    const auto called = list->findItems(QStringLiteral("*"), Qt::MatchWildcard);
    QVERIFY(std::any_of(called.begin(), called.end(), [](QTreeWidgetItem* i) { return i->text(2).toInt() > 0; }));
    // Somewhere it calls Sleep (the hunger timer): a call through an import reads by name.
    bool sawSleep = false;
    for (int i = 0; i < list->topLevelItemCount() && !sawSleep; ++i) {
        if (panel->decompileInFile(list->topLevelItem(i)->data(0, Qt::UserRole).toULongLong())) {
            sawSleep = panel->code().contains(QStringLiteral("(*Sleep)(")) || panel->code().contains(QStringLiteral("Sleep("));
        }
    }
    QVERIFY2(sawSleep, "no decompiled function of the practice program calls Sleep by name");
    // Your name for the hunger function applies in the file too (same module, same offset).
    const mmod::ModuleMap targetModules(mmod::Process::open(pid_).modules());
    const auto* exe = targetModules.find(hungerCode_);
    QVERIFY(exe);
    const auto fileImage = mmod::PeImage::from_file(QStringLiteral(MMOD_TEST_TARGET_PATH).toStdWString());
    QVERIFY(fileImage);
    QVERIFY2(panel->decompileInFile(fileImage->image_base() + (hungerCode_ - exe->base), &error), qPrintable(error));
    QVERIFY2(panel->code().contains(QStringLiteral("DrainHunger(")), qPrintable(panel->code()));
    QVERIFY(panel->code().contains(QStringLiteral("// Called by: ")));
    QVERIFY2(panel->code().contains(QStringLiteral("hunger->value")), qPrintable(panel->code()));  // your types here too
    const QString hungerStart = window.findChild<QLineEdit*>(QStringLiteral("decompileTargetEdit"))->text();

    // Going round the program: its callers, back, forward, and by a name in the code.
    QVERIFY2(panel->showCallers(&error) >= 1, qPrintable(error));
    QVERIFY2(panel->openResult(0, &error), qPrintable(error));  // the function calling it
    const QString caller = panel->code();
    QVERIFY(!caller.contains(QStringLiteral("void DrainHunger(")));
    QVERIFY2(panel->showCalls(&error) >= 1, qPrintable(error));
    QVERIFY(panel->canGoBack());
    QVERIFY(panel->goBack());
    QVERIFY(panel->code().contains(QStringLiteral("DrainHunger(")));
    QVERIFY(panel->canGoForward());
    QVERIFY(panel->goForward());
    QCOMPARE(panel->code(), caller);
    QVERIFY2(panel->openName(QStringLiteral("DrainHunger"), &error), qPrintable(error));
    QVERIFY(panel->code().contains(QStringLiteral("DrainHunger(")));
    QVERIFY(!panel->openName(QStringLiteral("NoSuchFunctionAnywhere"), &error));

    // Searching the decompiled code, and writing it out as C (of that one function: all of them
    // would take a while).
    QVERIFY2(panel->startSearch(QStringLiteral("DrainHunger"), hungerStart, &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(!panel->busy(), 60000);
    auto* found = window.findChild<QTreeWidget*>(QStringLiteral("decompileResults"));
    QVERIFY(found->topLevelItemCount() >= 1);
    QVERIFY(found->topLevelItem(0)->text(1).startsWith(QStringLiteral("line ")));
    QVERIFY2(panel->openResult(0, &error), qPrintable(error));
    QTemporaryDir exportDir;
    QVERIFY(exportDir.isValid());
    QVERIFY2(panel->startExport(exportDir.filePath(QStringLiteral("C")), hungerStart, &error), qPrintable(error));
    QTRY_VERIFY_WITH_TIMEOUT(!panel->busy(), 60000);
    QVERIFY(QFileInfo::exists(exportDir.filePath(QStringLiteral("C/functions/DrainHunger.c"))));
    QVERIFY(QFileInfo::exists(exportDir.filePath(QStringLiteral("C/index.tsv"))));
    QVERIFY(!panel->startExport(exportDir.filePath(QStringLiteral("C")), {}, &error));
    QVERIFY(error.contains(QStringLiteral("already has files")));

    // Strings in the file, and who uses one.
    QVERIFY(panel->decompileInFile(entries[0]->data(0, Qt::UserRole).toULongLong()));
    QVERIFY2(panel->code().contains(QStringLiteral("found by its entry point")), qPrintable(panel->code().left(500)));
    QVERIFY2(panel->showStrings(QStringLiteral("MMOD test target"), &error) >= 1, qPrintable(error));
    window.findChild<QLineEdit*>(QStringLiteral("decompileFilterEdit"))->setText(QStringLiteral("entry"));
    QCOMPARE(list->topLevelItemCount(), 1);
    QVERIFY(!panel->decompileInFile(0x10, &error));
    QVERIFY(error.contains(QStringLiteral("isn't inside")));
    panel->closeFile();
    // What was shown came from the file: Rename has nothing to name now (and doesn't crash).
    QVERIFY(!panel->renameShown(QStringLiteral("X"), {}, &error));
    QVERIFY(!window.findChild<QWidget*>(QStringLiteral("decompileFunctionList"))->isVisible());
    window.newProject();
}

// Not a check: pictures of every tab with the practice program attached (Unity connected, the
// hunger code decompiled, a scan done), for looking at the layout. Runs only when MMOD_SCREENSHOTS
// names a folder to save them in.
void MemoryPanelTest::screenshots() {
    const QString folder = qEnvironmentVariable("MMOD_SCREENSHOTS");
    if (folder.isEmpty()) QSKIP("Set MMOD_SCREENSHOTS to a folder to save pictures of every tab");
    QDir().mkpath(folder);
    // The offscreen platform has no system font; use Windows' (as MMOD looks on a real desktop).
    const QFont previousFont = QApplication::font();
    QApplication::setFont(QFont(QStringLiteral("Segoe UI"), 9));
    auto restoreFont = qScopeGuard([&] { QApplication::setFont(previousFont); });
    QProcess game;
    game.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {QStringLiteral("--mono")});
    QVERIFY(game.waitForStarted(5000));
    QString output;
    for (int i = 0; i < 50 && !output.contains(QStringLiteral("[q] quit")); ++i) {
        game.waitForReadyRead(100);
        output += QString::fromLocal8Bit(game.readAllStandardOutput());
    }
    const auto code = QRegularExpression(QStringLiteral(R"(drained 50x/s by code at 0x([0-9A-Fa-f]+))")).match(output);
    QVERIFY(code.hasMatch());

    mmod::app::MainWindow window;
    window.resize(1440, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("mainTabs"));
    auto shoot = [&](const QString& name) {
        QTest::qWait(400);
        window.grab().save(QDir(folder).filePath(name + QStringLiteral(".png")));
    };
    tabs->setCurrentIndex(0);
    shoot(QStringLiteral("00-start"));
    window.showGettingStarted();
    if (auto* guide = window.findChild<QDialog*>(QStringLiteral("gettingStartedDialog"))) {
        QTest::qWait(400);
        guide->grab().save(QDir(folder).filePath(QStringLiteral("00-getting-started.png")));
        guide->close();
    }
    window.findChild<QAction*>(QStringLiteral("refreshProcessesAction"))->trigger();
    window.findChild<QLineEdit*>(QStringLiteral("searchBox"))->setText(QStringLiteral("MMOD-TestTarget"));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    for (int r = 0; r < processes->model()->rowCount(); ++r) {
        if (processes->model()->index(r, 1).data().toString() == QString::number(game.processId())) processes->selectRow(r);
    }
    shoot(QStringLiteral("01-processes"));
    window.findChild<QAction*>(QStringLiteral("attachAction"))->trigger();
    QString error;
    auto* unity = window.findChild<mmod::app::UnityPanel*>(QStringLiteral("unityPanel"));
    QVERIFY2(unity->connectToGame(&error), qPrintable(error));
    QVERIFY(unity->showClass(QStringLiteral("Game.GameManager")));
    auto* decompile = window.findChild<mmod::app::DecompilePanel*>(QStringLiteral("decompilePanel"));
    QVERIFY(decompile->decompileAt(code.captured(1).toULongLong(nullptr, 16), &error));
    decompile->showCallers(&error);
    for (int i = 0; i < tabs->count(); ++i) {
        tabs->setCurrentIndex(i);
        shoot(QStringLiteral("%1-%2").arg(i + 2, 2, 10, QLatin1Char('0')).arg(tabs->tabText(i).remove('&').toLower()));
    }
    window.findChild<QAction*>(QStringLiteral("detachAction"))->trigger();
    game.kill();
    game.waitForFinished(5000);
    window.newProject();
}

// The speedhack from the toolbar (and Lua): the practice program's clocks run at 2x; detaching
// while they're ahead of real time leaves the helper in at normal speed, and once they're behind
// the helper leaves the game.
void MemoryPanelTest::gameClockSpeed() {
    QProcess game;
    game.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {});
    QVERIFY(game.waitForStarted(5000));
    const QRegularExpression line(QStringLiteral(R"(clocks\s+\(4 doubles\) at 0x([0-9A-Fa-f]+))"));
    QString output;
    for (int i = 0; i < 50 && !line.match(output).hasMatch(); ++i) {
        game.waitForReadyRead(100);
        output += QString::fromLocal8Bit(game.readAllStandardOutput());
    }
    QVERIFY2(line.match(output).hasMatch(), qPrintable(output));
    const auto clocks = static_cast<mmod::Address>(line.match(output).captured(1).toULongLong(nullptr, 16));
    const auto pid = static_cast<std::uint32_t>(game.processId());
    auto process = mmod::Process::open(pid);
    auto rate = [&](int ms) {
        double a = 0;
        double b = 0;
        process.read(clocks, &a, sizeof a);  // QueryPerformanceCounter's
        QElapsedTimer timer;
        timer.start();
        QTest::qWait(ms);
        process.read(clocks, &b, sizeof b);
        return (b - a) / (static_cast<double>(timer.elapsed()) / 1000.0);
    };

    mmod::app::MainWindow window;
    window.resize(1440, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto attach = [&] {
        window.findChild<QAction*>(QStringLiteral("refreshProcessesAction"))->trigger();
        window.findChild<QLineEdit*>(QStringLiteral("searchBox"))->setText(QStringLiteral("MMOD-TestTarget"));
        auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
        for (int r = 0; r < processes->model()->rowCount(); ++r) {
            if (processes->model()->index(r, 1).data().toString() == QString::number(pid)) processes->selectRow(r);
        }
        window.findChild<QAction*>(QStringLiteral("attachAction"))->trigger();
    };
    auto* log = window.findChild<QPlainTextEdit*>(QStringLiteral("logView"));
    auto* spin = window.findChild<QDoubleSpinBox*>(QStringLiteral("gameSpeedSpin"));
    auto* method = window.findChild<QComboBox*>(QStringLiteral("gameSpeedMethod"));
    QVERIFY(spin && method);
    attach();
    // The fake Unreal engine makes it an Unreal game: both methods are offered.
    QTRY_VERIFY_WITH_TIMEOUT(method->isVisible(), 10000);
    method->setCurrentIndex(1);  // Game clock

    QString error;
    QVERIFY2(window.setGameSpeed(2.0, true, &error), qPrintable(error));
    QVERIFY(window.gameClock()->active());
    QTRY_COMPARE(spin->value(), 2.0);
    const double fast = rate(700);
    QVERIFY2(fast > 1.6 && fast < 2.4, qPrintable(QString::number(fast)));
    // Lua shares it.
    auto* scripts = window.findChild<mmod::app::ScriptsPanel*>(QStringLiteral("scriptsPanel"));
    QVERIFY(scripts->runConsole(QStringLiteral("setSpeed(3)")));
    QVERIFY(scripts->runConsole(QStringLiteral("assert(getSpeed() == 3)")));
    QCOMPARE(window.gameClock()->speed(), 3.0);

    // Detach while the clocks are ahead: they go back to 1x, the helper stays.
    window.findChild<QAction*>(QStringLiteral("detachAction"))->trigger();
    QVERIFY2(log->toPlainText().contains(QStringLiteral("stays in the game")), qPrintable(log->toPlainText().right(400)));
    QVERIFY(mmod::helper_loaded(process));
    const double normal = rate(500);
    QVERIFY2(normal > 0.8 && normal < 1.2, qPrintable(QString::number(normal)));

    // Attaching again picks the helper up; running slow makes the clocks fall behind, and then
    // the helper leaves on detach.
    attach();
    QVERIFY(window.gameClock()->active());
    QVERIFY2(window.setGameSpeed(0.1, true, &error), qPrintable(error));
    QTest::qWait(3000);
    QVERIFY(window.setGameSpeed(1.0, true, &error));
    window.findChild<QAction*>(QStringLiteral("detachAction"))->trigger();
    QVERIFY2(log->toPlainText().contains(QStringLiteral("helper has left the game")), qPrintable(log->toPlainText().right(400)));
    QVERIFY(!mmod::helper_loaded(process));
    QVERIFY(game.state() == QProcess::Running);
    game.kill();
    game.waitForFinished(5000);
}

// Optional: the same flow on a real Unreal game. Set MMOD_LIVE_GAME to its process name (e.g.
// MyGame-Win64-Shipping) and MMOD_LIVE_VALUE to an Unreal path that the game keeps changing.
void MemoryPanelTest::liveGame() {
    const QString game = qEnvironmentVariable("MMOD_LIVE_GAME");
    if (game.isEmpty()) QSKIP("Set MMOD_LIVE_GAME to a running Unreal game's process name");
    const QString value = qEnvironmentVariable("MMOD_LIVE_VALUE", QStringLiteral("player.PlayerInventory.CurrentHunger"));

    mmod::app::MainWindow window;
    window.resize(1600, 950);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto* search = window.findChild<QLineEdit*>(QStringLiteral("searchBox"));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    auto* attach = window.findChild<QAction*>(QStringLiteral("attachAction"));
    auto* memory = window.findChild<mmod::app::MemoryPanel*>(QStringLiteral("memoryPanel"));
    auto* hex = window.findChild<mmod::app::HexView*>(QStringLiteral("memoryHexView"));
    auto* region = window.findChild<QLabel*>(QStringLiteral("memoryRegionLabel"));
    auto* code = window.findChild<QTableWidget*>(QStringLiteral("memoryCodeTable"));
    search->setText(game);
    QVERIFY2(processes->model()->rowCount() >= 1, "game not running");
    processes->selectRow(0);
    attach->trigger();
    const auto pid = processes->model()->index(0, 1).data().toUInt();

    // The address box takes the Unreal path once the game is recognised.
    QTRY_VERIFY_WITH_TIMEOUT(memory->goTo(value), 60000);
    const mmod::Address at = hex->selectedAddress();
    qInfo().noquote() << value << "at" << QString::number(at, 16) << "|" << region->text();
    QVERIFY(region->text().contains(QStringLiteral("read/write")));
    QVERIFY(code->rowCount() > 0);
    window.showMemory(at);
    screenshot(&window, QStringLiteral("live-1-memory"));

    // What writes to it: wait for the game to change it.
    auto* dialog = window.startAccessWatch(at, 8, mmod::WatchKind::Writes);
    QVERIFY(dialog);
    QVERIFY2(dialog->started(), qPrintable(dialog->startError()));
    auto* hits = dialog->findChild<QTableWidget*>(QStringLiteral("accessWatchTable"));
    auto* registers = dialog->findChild<QPlainTextEdit*>(QStringLiteral("accessWatchRegisters"));
    QTRY_VERIFY_WITH_TIMEOUT(hits->rowCount() >= 1, 20000);
    QTest::qWait(500);
    for (const auto& hit : dialog->hits()) {
        qInfo().noquote() << "writer" << QString::number(hit.instruction, 16) << hit.count << QString::fromStdString(hit.text)
                          << "callers" << hit.callers.size();
    }
    qInfo().noquote() << registers->toPlainText();
    QVERIFY(registers->toPlainText().contains(QStringLiteral("Called from")));
    screenshot(dialog, QStringLiteral("live-2-what-writes"));
    const auto writer = dialog->hits().front().instruction;
    dialog->close();

    // A writer in shared runtime code can't be disabled (Blueprint games write through memcpy).
    // Game code is never patched by this test.
    auto process = mmod::Process::open(pid);
    const mmod::ModuleMap modules(process.modules());
    const auto* writerModule = modules.find(writer);
    if (writerModule && mmod::is_shared_system_module(*writerModule)) {
        QString error;
        QVERIFY(!memory->disableInstruction(writer, &error));
        qInfo().noquote() << "disable refused:" << error;
        QVERIFY(error.contains(QStringLiteral("shared code")));
    }
    memory->showCode(writer);
    screenshot(&window, QStringLiteral("live-3-writer-code"));

    // The game is still running.
    QVERIFY(process.is_running());
}

void MemoryPanelTest::cleanupTestCase() {
    if (target_.state() != QProcess::NotRunning) {
        target_.kill();
        target_.waitForFinished(5000);
    }
}

void MemoryPanelTest::screenshot(QWidget* widget, const QString& name) {
    const QString dir = qEnvironmentVariable("MMOD_SCREENSHOT_DIR");
    if (dir.isEmpty()) return;
    QDir().mkpath(dir);
    QTest::qWait(300);
    QVERIFY(widget->grab().save(QDir(dir).filePath(name + QStringLiteral(".png"))));
}

QTEST_MAIN(MemoryPanelTest)
#include "test_memory_panel.moc"
