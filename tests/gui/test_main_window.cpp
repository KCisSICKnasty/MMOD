// GUI test: drives a real MMOD main window the way a person would, against MMOD-TestTarget.exe.
// Set MMOD_SCREENSHOT_DIR to save screenshots of each step.

#include <atomic>
#include <QListWidget>
#include <QJsonObject>
#include <QAbstractItemModel>
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QSlider>
#include <QMessageBox>
#include <QApplication>
#include <QTimer>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QDateTime>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QTableView>
#include <QTableWidget>
#include <QListView>
#include <QMenu>
#include <QSignalSpy>
#include <QtTest>

#include <cmath>
#include <cstdint>

#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QFileInfo>
#include <QSpinBox>
#include <QSettings>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QBuffer>
#include <QImage>

#include <mmod/core/process.hpp>
#include <mmod/core/scanner.hpp>
#include <mmod/core/trainer.hpp>
#include <mmod/core/unreal_path.hpp>

#include "address_list.hpp"
#include "dump_dialog.hpp"
#include "mods_dialog.hpp"
#include <mmod/core/unreal_usmap.hpp>
#include "game_dump.hpp"
#include "put_back_dialog.hpp"
#include "export_trainer.hpp"
#include "format.hpp"
#include "godot_panel.hpp"
#include "inject_dll_dialog.hpp"
#include "map_dialog.hpp"
#include "cheat_table.hpp"
#include "debugger_dialog.hpp"
#include "value_graph.hpp"
#include "scan_panel.hpp"
#include "update_check.hpp"
#include "updater.hpp"
#include "player_prefs.hpp"
#include "save_container.hpp"
#include "save_editor.hpp"
#include "teleport_dialog.hpp"
#include "save_backups.hpp"
#include "unreal_call_dialog.hpp"
#include "main_window.hpp"
#include "pointer_scan_dialog.hpp"
#include "theme.hpp"
#include "unreal_panel.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

class MainWindowTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void attachScanAndDetectExit();
    void processListKeepsUp();
    void addressText();
    void hoveredItemsReadable();
    void liveGame();
    void exportTrainer();
    void godotTab();
    void injectDll();
    void cheatTable();
    void debuggerWindow();
    void valueGraph();
    void groupScan();
    void allTypesScan();
    void findValueGuide();
    void saveBackups();
    void dumpGameFiles();
    void putBackFiles();
    void modsDialog();
    void unrealTools();
    void updateCheck();
    void updater();
    void saveEditor();
    void saveEditorValues();
    void rpgMakerSaves();
    void rpgMakerFiles();
    void renPyFiles();
    void gameMakerFiles();
    void playerPrefs();
    void shareEntries();
    void teleportWindow();
    void overheadMap();
    void cleanupTestCase();

private:
    void screenshot(QWidget* widget, const QString& name);

    QProcess target_;
    std::uint32_t pid_ = 0;
    mmod::Address healthAt_ = 0;
    mmod::Address unrealHealthAt_ = 0;
};

namespace {

// Row of `address` in the scan results table, or -1.
int resultRow(QTableWidget* table, mmod::Address address) {
    for (int r = 0; r < table->rowCount(); ++r) {
        if (table->item(r, 0)->data(Qt::UserRole + 1).toULongLong() == address) return r;
    }
    return -1;
}

QTreeWidgetItem* childNamed(QTreeWidgetItem* parent, const QString& name) {
    for (int i = 0; i < parent->childCount(); ++i) {
        if (parent->child(i)->text(0) == name) return parent->child(i);
    }
    return nullptr;
}

void selectScanType(QComboBox* combo, mmod::ScanType type) {
    const int index = combo->findData(static_cast<int>(type));
    QVERIFY2(index >= 0, "scan type not offered");
    combo->setCurrentIndex(index);
}

}  // namespace

void MainWindowTest::initTestCase() {
    // Keep the test's saved window layout separate from the real app's.
    QCoreApplication::setOrganizationName(QStringLiteral("MMOD-Tests"));
    QCoreApplication::setApplicationName(QStringLiteral("MMOD-GuiTests"));
    // The window serves agents on a pipe; use our own so we never touch the user's.
    qputenv("MMOD_PIPE", QStringLiteral("mmod-guitest-%1").arg(QCoreApplication::applicationPid()).toUtf8());

    target_.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {});
    QVERIFY2(target_.waitForStarted(5000), "MMOD-TestTarget.exe did not start");
    pid_ = static_cast<std::uint32_t>(target_.processId());

    // The target prints e.g. "health  (int32)   100   at 0x000001F2A3B4C5D0".
    const QRegularExpression healthLine(QStringLiteral(R"(health\s+\(int32\)\s+(\d+)\s+at 0x([0-9A-Fa-f]+))"));
    QString output;
    for (int i = 0; i < 50 && !healthLine.match(output).hasMatch(); ++i) {
        target_.waitForReadyRead(100);
        output += QString::fromLocal8Bit(target_.readAllStandardOutput());
    }
    const auto match = healthLine.match(output);
    QVERIFY2(match.hasMatch(), qPrintable("Target output was:\n" + output));
    QCOMPARE(match.captured(1), QStringLiteral("100"));
    healthAt_ = static_cast<mmod::Address>(match.captured(2).toULongLong(nullptr, 16));

    // "unreal health (float) 87.50  at 0x..." (the fake Unreal player's Health field)
    const QRegularExpression unrealLine(QStringLiteral(R"(unreal health \(float\)\s+[\d.]+\s+at 0x([0-9A-Fa-f]+))"));
    const auto unrealMatch = unrealLine.match(output);
    QVERIFY2(unrealMatch.hasMatch(), qPrintable("Target output was:\n" + output));
    unrealHealthAt_ = static_cast<mmod::Address>(unrealMatch.captured(1).toULongLong(nullptr, 16));
}

// A game started after MMOD shows up in Processes by itself (no Refresh), and goes when it exits;
// the selection stays where it was meanwhile.
void MainWindowTest::processListKeepsUp() {
    mmod::app::MainWindow window;
    window.resize(1200, 800);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    QVERIFY(processes);
    auto rowOf = [&](qint64 pid) {
        for (int r = 0; r < processes->model()->rowCount(); ++r) {
            if (processes->model()->index(r, 1).data().toString() == QString::number(pid)) return r;
        }
        return -1;
    };
    // Something selected: it stays selected through the updates.
    QVERIFY(processes->model()->rowCount() > 0);
    processes->selectRow(0);
    const QString selected = processes->model()->index(0, 1).data().toString();

    QProcess late;
    late.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {});
    QVERIFY(late.waitForStarted(5000));
    QTRY_VERIFY_WITH_TIMEOUT(rowOf(late.processId()) >= 0, 5000);
    const auto rows = processes->selectionModel()->selectedRows(1);
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.front().data().toString(), selected);

    late.kill();
    late.waitForFinished(5000);
    QTRY_VERIFY_WITH_TIMEOUT(rowOf(late.processId()) < 0, 5000);
}

void MainWindowTest::attachScanAndDetectExit() {
    mmod::app::MainWindow window;
    window.resize(1440, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    auto* search = window.findChild<QLineEdit*>(QStringLiteral("searchBox"));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    auto* hideSystem = window.findChild<QCheckBox*>(QStringLiteral("hideSystemCheck"));
    auto* modules = window.findChild<QTableView*>(QStringLiteral("moduleView"));
    auto* attach = window.findChild<QAction*>(QStringLiteral("attachAction"));
    auto* detach = window.findChild<QAction*>(QStringLiteral("detachAction"));
    auto* name = window.findChild<QLabel*>(QStringLiteral("overviewName"));
    auto* memory = window.findChild<QLabel*>(QStringLiteral("overviewMemory"));
    auto* status = window.findChild<QLabel*>(QStringLiteral("statusLabel"));
    auto* log = window.findChild<QPlainTextEdit*>(QStringLiteral("logView"));
    auto* hint = window.findChild<QLabel*>(QStringLiteral("attachHint"));
    auto* valueEdit = window.findChild<QLineEdit*>(QStringLiteral("scanValueEdit"));
    auto* scanType = window.findChild<QComboBox*>(QStringLiteral("scanTypeCombo"));
    auto* valueType = window.findChild<QComboBox*>(QStringLiteral("valueTypeCombo"));
    auto* firstScan = window.findChild<QPushButton*>(QStringLiteral("firstScanButton"));
    auto* nextScan = window.findChild<QPushButton*>(QStringLiteral("nextScanButton"));
    auto* results = window.findChild<QTableWidget*>(QStringLiteral("scanResultsTable"));
    auto* count = window.findChild<QLabel*>(QStringLiteral("scanCountLabel"));
    auto* stats = window.findChild<QLabel*>(QStringLiteral("scanStatsLabel"));
    auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("mainTabs"));
    QVERIFY(tabs);
    QCOMPARE(tabs->currentIndex(), 0);  // starts on Processes
    QVERIFY(search && processes && hideSystem && modules && attach && detach && name && memory &&
            status && log && hint && valueEdit && scanType && valueType && firstScan && nextScan &&
            results && count && stats);

    // ---- Before attaching ----
    QVERIFY(!hint->isHidden());
    QVERIFY(!attach->isEnabled());
    QVERIFY(!detach->isEnabled());
    QVERIFY(!firstScan->isEnabled());
    QCOMPARE(window.windowTitle(), QStringLiteral("MMOD"));

    // Hiding Windows components and services shortens the list, but keeps the test target.
    QVERIFY(hideSystem->isChecked());
    const int shown = processes->model()->rowCount();
    hideSystem->setChecked(false);
    const int all = processes->model()->rowCount();
    QVERIFY2(all > shown, qPrintable(QStringLiteral("%1 shown vs %2 total").arg(shown).arg(all)));
    hideSystem->setChecked(true);
    screenshot(&window, QStringLiteral("1-started"));

    // ---- Search and attach ----
    search->setText(QStringLiteral("MMOD-TestTarget"));
    int row = -1;
    for (int r = 0; r < processes->model()->rowCount(); ++r) {
        QVERIFY(processes->model()->index(r, 0).data().toString().contains(
            QStringLiteral("MMOD-TestTarget"), Qt::CaseInsensitive));
        if (processes->model()->index(r, 1).data().toString() == QString::number(pid_)) row = r;
    }
    QVERIFY2(row >= 0, "The test target is missing from the filtered process list");
    processes->selectRow(row);
    QVERIFY(attach->isEnabled());
    attach->trigger();

    QVERIFY(window.windowTitle().contains(QStringLiteral("MMOD-TestTarget.exe")));
    QVERIFY(window.windowTitle().contains(QString::number(pid_)));
    QCOMPARE(tabs->currentWidget()->objectName(), QStringLiteral("scanPanel"));  // attaching opens the scanner
    // ...and once the target is recognised as an Unreal game, the Unreal tab.
    QTRY_COMPARE_WITH_TIMEOUT(tabs->currentWidget()->objectName(), QStringLiteral("unrealPanel"), 20000);
    QVERIFY(detach->isEnabled());
    QVERIFY(hint->isHidden());
    QCOMPARE(name->text(), QStringLiteral("MMOD-TestTarget.exe"));
    QVERIFY(memory->text().contains(QStringLiteral("committed")));
    QVERIFY(status->text().contains(QStringLiteral("Attached")));
    QVERIFY(log->toPlainText().contains(QStringLiteral("Attached to MMOD-TestTarget.exe")));

    // The search box also filters modules, which are sorted A to Z.
    search->clear();
    const int moduleCount = modules->model()->rowCount();
    QVERIFY(moduleCount > 2);
    for (int r = 1; r < moduleCount; ++r) {
        const QString previous = modules->model()->index(r - 1, 0).data().toString();
        const QString current = modules->model()->index(r, 0).data().toString();
        QVERIFY2(previous.compare(current, Qt::CaseInsensitive) <= 0,
                 qPrintable(previous + " should come before " + current));
    }
    search->setText(QStringLiteral("kernel32"));
    QCOMPARE(modules->model()->rowCount(), 1);
    search->clear();

    // ---- Scan for health = 100 ----
    QVERIFY(firstScan->isEnabled());
    QVERIFY(!nextScan->isEnabled());
    QCOMPARE(valueType->currentText(), QStringLiteral("4 Bytes"));
    valueEdit->setText(QStringLiteral("100"));
    selectScanType(scanType, mmod::ScanType::Exact);
    firstScan->click();
    QTRY_VERIFY_WITH_TIMEOUT(nextScan->isEnabled(), 20000);  // enabled once the scan is done
    QVERIFY2(resultRow(results, healthAt_) >= 0, qPrintable(stats->text()));
    QVERIFY(count->text().startsWith(QStringLiteral("Found:")));
    QCOMPARE(firstScan->text(), QStringLiteral("New Scan"));
    QVERIFY(!valueType->isEnabled());  // fixed for the scan session
    const int firstCount = results->rowCount();
    screenshot(&window, QStringLiteral("2-first-scan"));

    // The game "takes damage": 100 -> 93. Decreased value keeps health.
    auto process = mmod::Process::open(pid_);
    QVERIFY(process.write<std::int32_t>(healthAt_, 93));
    selectScanType(scanType, mmod::ScanType::Decreased);
    QVERIFY(!valueEdit->isEnabled());  // no value needed
    nextScan->click();
    QTRY_VERIFY_WITH_TIMEOUT(nextScan->isEnabled(), 20000);
    QVERIFY(resultRow(results, healthAt_) >= 0);
    QVERIFY(results->rowCount() <= firstCount);

    // Exact 93 narrows it further.
    selectScanType(scanType, mmod::ScanType::Exact);
    valueEdit->setText(QStringLiteral("93"));
    nextScan->click();
    QTRY_VERIFY_WITH_TIMEOUT(nextScan->isEnabled(), 20000);
    row = resultRow(results, healthAt_);
    QVERIFY(row >= 0);
    QCOMPARE(results->item(row, 1)->text(), QStringLiteral("93"));

    // Live values: change it in the game and the Value column follows; Previous stays.
    QVERIFY(process.write<std::int32_t>(healthAt_, 50));
    QTRY_COMPARE_WITH_TIMEOUT(results->item(row, 1)->text(), QStringLiteral("50"), 3000);
    QCOMPARE(results->item(row, 2)->text(), QStringLiteral("93"));
    tabs->setCurrentWidget(window.findChild<QWidget*>(QStringLiteral("scanPanel")));
    screenshot(&window, QStringLiteral("3-narrowed"));

    // ---- Address list ----
    using Model = mmod::app::AddressListModel;
    auto* addressView = window.findChild<QTableView*>(QStringLiteral("addressListView"));
    QVERIFY(addressView);
    auto* addresses = qobject_cast<Model*>(addressView->model());
    auto* addToList = window.findChild<QPushButton*>(QStringLiteral("addToListButton"));
    QVERIFY(addresses && addToList);
    auto cellText = [&](int r, int column) { return addresses->index(r, column).data().toString(); };

    results->clearSelection();
    QVERIFY(!addToList->isEnabled());
    results->selectRow(row);
    QVERIFY(addToList->isEnabled());
    addToList->click();
    QCOMPARE(addresses->rowCount(), 1);
    QCOMPARE(cellText(0, Model::AddressColumn), mmod::app::formatAddress(healthAt_));  // heap: absolute
    QCOMPARE(cellText(0, Model::TypeColumn), QStringLiteral("4 Bytes"));
    QTRY_COMPARE_WITH_TIMEOUT(cellText(0, Model::ValueColumn), QStringLiteral("50"), 2000);
    QVERIFY(window.windowTitle().endsWith(QLatin1Char('*')));  // unsaved changes

    // Label it and change the value from the list.
    QVERIFY(addresses->setData(addresses->index(0, Model::DescriptionColumn), QStringLiteral("Health"), Qt::EditRole));
    QVERIFY(addresses->setData(addresses->index(0, Model::ValueColumn), QStringLiteral("77"), Qt::EditRole));
    QCOMPARE(process.read<std::int32_t>(healthAt_).value_or(-1), 77);

    // Freeze: the game "takes damage" but the value snaps back to 77.
    QVERIFY(addresses->setData(addresses->index(0, Model::FreezeColumn), Qt::Checked, Qt::CheckStateRole));
    QVERIFY(process.write<std::int32_t>(healthAt_, 5));
    QTRY_COMPARE_WITH_TIMEOUT(process.read<std::int32_t>(healthAt_).value_or(-1), 77, 2000);

    // A module-relative address: offset 0 of the target's EXE is the "MZ" header.
    mmod::app::AddressEntry header;
    header.description = QStringLiteral("EXE header");
    header.module = QStringLiteral("MMOD-TestTarget.exe");
    header.offset = 0;
    header.type = mmod::ValueType::Bytes;
    header.length = 2;
    addresses->addEntry(header);
    QCOMPARE(cellText(1, Model::AddressColumn), QStringLiteral("MMOD-TestTarget.exe+0x0"));
    QTRY_COMPARE_WITH_TIMEOUT(cellText(1, Model::ValueColumn), QStringLiteral("4D 5A"), 2000);
    QCOMPARE(cellText(1, Model::TypeColumn), QStringLiteral("Bytes[2]"));

    // A true/false value: a tick box in the Value column switches it (here a byte of stamina,
    // put back after).
    const mmod::Address flagAt = healthAt_ + 4;
    const std::uint8_t flagBefore = process.read<std::uint8_t>(flagAt).value_or(0);
    mmod::app::AddressEntry flag;
    flag.description = QStringLiteral("Flag");
    flag.offset = flagAt;
    flag.type = mmod::ValueType::Bool;
    flag.length = 1;
    addresses->addEntry(flag);
    QCOMPARE(cellText(2, Model::TypeColumn), QStringLiteral("True/false"));
    QVERIFY(addresses->flags(addresses->index(2, Model::ValueColumn)) & Qt::ItemIsUserCheckable);
    QVERIFY(addresses->setData(addresses->index(2, Model::ValueColumn), Qt::Checked, Qt::CheckStateRole));
    QCOMPARE(process.read<std::uint8_t>(flagAt).value_or(0), std::uint8_t{1});
    QTRY_COMPARE_WITH_TIMEOUT(cellText(2, Model::ValueColumn), QStringLiteral("true"), 2000);
    QCOMPARE(addresses->index(2, Model::ValueColumn).data(Qt::CheckStateRole).toInt(), int(Qt::Checked));
    QVERIFY(addresses->setData(addresses->index(2, Model::ValueColumn), Qt::Unchecked, Qt::CheckStateRole));
    QCOMPARE(process.read<std::uint8_t>(flagAt).value_or(1), std::uint8_t{0});
    QTRY_COMPARE_WITH_TIMEOUT(cellText(2, Model::ValueColumn), QStringLiteral("false"), 2000);
    QVERIFY(process.write(flagAt, flagBefore));
    QVERIFY(addresses->removeRows(2, 1));
    screenshot(&window, QStringLiteral("4-address-list"));

    // ---- Project files: save, clear, reopen ----
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString projectFile = dir.filePath(QStringLiteral("test.mmod"));
    QVERIFY(window.saveProject(projectFile));
    QVERIFY(!window.windowTitle().endsWith(QLatin1Char('*')));
    QVERIFY(window.windowTitle().contains(QStringLiteral("test.mmod")));
    {
        QFile saved(projectFile);
        QVERIFY(saved.open(QIODevice::ReadOnly));
        const QByteArray json = saved.readAll();
        QVERIFY(json.contains("\"Health\""));
        QVERIFY(json.contains("MMOD-TestTarget.exe+0x0"));
        QVERIFY(json.contains("\"process\": \"MMOD-TestTarget.exe\""));
    }
    window.newProject();
    QCOMPARE(addresses->rowCount(), 0);
    QVERIFY(window.openProject(projectFile));
    QCOMPARE(addresses->rowCount(), 2);
    QCOMPARE(cellText(0, Model::DescriptionColumn), QStringLiteral("Health"));
    QCOMPARE(addresses->index(0, Model::FreezeColumn).data(Qt::CheckStateRole).toInt(), int(Qt::Checked));
    QVERIFY(process.write<std::int32_t>(healthAt_, 3));  // still frozen after reopening
    QTRY_COMPARE_WITH_TIMEOUT(process.read<std::int32_t>(healthAt_).value_or(-1), 77, 2000);
    QVERIFY(!window.openProject(dir.filePath(QStringLiteral("missing.mmod"))));
    QCOMPARE(addresses->rowCount(), 2);  // a failed open leaves the list alone

    // Unfreeze: the game can change it again.
    QVERIFY(addresses->setData(addresses->index(0, Model::FreezeColumn), Qt::Unchecked, Qt::CheckStateRole));
    QVERIFY(process.write<std::int32_t>(healthAt_, 12));
    QTest::qWait(300);
    QCOMPARE(process.read<std::int32_t>(healthAt_).value_or(-1), 12);

    // ---- Unreal browser (against the fake Unreal Engine inside the target) ----
    auto* unrealStatus = window.findChild<QLabel*>(QStringLiteral("unrealStatusLabel"));
    auto* playerButton = window.findChild<QPushButton*>(QStringLiteral("unrealPlayerButton"));
    auto* tree = window.findChild<QTreeWidget*>(QStringLiteral("unrealTree"));
    auto* unrealAdd = window.findChild<QPushButton*>(QStringLiteral("unrealAddButton"));
    auto* unrealSearch = window.findChild<QLineEdit*>(QStringLiteral("unrealSearchEdit"));
    auto* unrealFind = window.findChild<QPushButton*>(QStringLiteral("unrealSearchButton"));
    auto* unrealResults = window.findChild<QTableWidget*>(QStringLiteral("unrealSearchResults"));
    QVERIFY(unrealStatus && playerButton && tree && unrealAdd && unrealSearch && unrealFind && unrealResults);
    QTRY_VERIFY_WITH_TIMEOUT(playerButton->isEnabled(), 20000);
    QVERIFY2(unrealStatus->text().contains(QStringLiteral("World: TestMap")), qPrintable(unrealStatus->text()));

    playerButton->click();
    QCOMPARE(tree->topLevelItemCount(), 1);
    QTreeWidgetItem* pawn = tree->topLevelItem(0);
    QCOMPARE(pawn->text(0), QStringLiteral("BP_TestCharacter_C_0"));
    QCOMPARE(pawn->text(2), QStringLiteral("BP_TestCharacter_C"));
    QTreeWidgetItem* healthItem = childNamed(pawn, QStringLiteral("Health"));
    QVERIFY(healthItem);
    QCOMPARE(healthItem->text(2), QStringLiteral("Float"));
    QCOMPARE(healthItem->text(3), QStringLiteral("0x400"));
    QTRY_COMPARE_WITH_TIMEOUT(healthItem->text(1), QStringLiteral("87.5"), 2000);
    QVERIFY(childNamed(pawn, QStringLiteral("RootComponent")));  // inherited from Actor
    QTreeWidgetItem* statsItem = childNamed(pawn, QStringLiteral("Stats"));
    QVERIFY(statsItem);
    statsItem->setExpanded(true);
    QTreeWidgetItem* level = childNamed(statsItem, QStringLiteral("Level"));
    QVERIFY(level);
    QTRY_COMPARE_WITH_TIMEOUT(level->text(1), QStringLiteral("7"), 2000);

    // The game speed box appears for Unreal games, and works both ways.
    auto* speedSpin = window.findChild<QDoubleSpinBox*>(QStringLiteral("gameSpeedSpin"));
    auto* speedBox = window.findChild<QWidget*>(QStringLiteral("gameSpeedBox"));
    QVERIFY(speedSpin && speedBox);
    QTRY_VERIFY_WITH_TIMEOUT(!speedBox->isHidden(), 3000);
    QCOMPARE(speedSpin->value(), 1.0);
    {
        auto reader = window.findChild<mmod::app::UnrealPanel*>(QStringLiteral("unrealPanel"))->reader();
        const mmod::ModuleMap speedModules(process.modules());
        speedSpin->setValue(2.0);  // as if typed
        QCOMPARE(mmod::unreal::game_speed(*reader, process, speedModules).value_or(0), 2.0f);
        QVERIFY(mmod::unreal::set_game_speed(*reader, process, speedModules, 0.5f));  // changed elsewhere
        QTRY_COMPARE_WITH_TIMEOUT(speedSpin->value(), 0.5, 3000);
        window.findChild<QPushButton*>(QStringLiteral("gameSpeedNormalButton"))->click();
        QCOMPARE(mmod::unreal::game_speed(*reader, process, speedModules).value_or(0), 1.0f);

        // "Your character": only the player's own speed.
        auto* method = window.findChild<QComboBox*>(QStringLiteral("gameSpeedMethod"));
        QVERIFY(method);
        method->setCurrentIndex(2);
        speedSpin->setValue(2.0);
        QCOMPARE(mmod::unreal::character_speed(*reader, process, speedModules).value_or(0), 2.0f);
        QCOMPARE(mmod::unreal::game_speed(*reader, process, speedModules).value_or(0), 1.0f);
        window.findChild<QPushButton*>(QStringLiteral("gameSpeedNormalButton"))->click();
        QCOMPARE(mmod::unreal::character_speed(*reader, process, speedModules).value_or(0), 1.0f);
        method->setCurrentIndex(0);
    }

    // Values can be changed right in the tree (inside a struct, too).
    auto* unrealPanel = window.findChild<mmod::app::UnrealPanel*>(QStringLiteral("unrealPanel"));
    QVERIFY(unrealPanel && unrealPanel->isEditable(level) && unrealPanel->isEditable(healthItem));
    QVERIFY(!unrealPanel->isEditable(statsItem));  // a struct, not a number
    QString editError;
    QVERIFY2(unrealPanel->setValue(level, QStringLiteral("9"), &editError), qPrintable(editError));
    QCOMPARE(level->text(1), QStringLiteral("9"));
    QVERIFY(unrealPanel->setValue(healthItem, QStringLiteral("50.25"), &editError));
    QCOMPARE(process.read<float>(unrealHealthAt_).value_or(0), 50.25f);
    QVERIFY(!unrealPanel->setValue(level, QStringLiteral("lots"), &editError));
    QVERIFY(!editError.isEmpty());
    QVERIFY(unrealPanel->setValue(level, QStringLiteral("7"), &editError));
    QVERIFY(unrealPanel->setValue(healthItem, QStringLiteral("87.5"), &editError));
    QCOMPARE(healthItem->text(1), QStringLiteral("87.5"));

    // Maps expand into their entries (named by key, skipping freed slots); text shows as text.
    QTreeWidgetItem* speeds = childNamed(pawn, QStringLiteral("Speeds"));
    QVERIFY(speeds);
    QTRY_COMPARE_WITH_TIMEOUT(speeds->text(1), QStringLiteral("3 items"), 2000);
    speeds->setExpanded(true);
    QCOMPARE(speeds->childCount(), 3);
    QCOMPARE(speeds->child(0)->text(0), QStringLiteral("[Walking]"));  // enum keys by name
    QCOMPARE(speeds->child(2)->text(0), QStringLiteral("[Crawling]"));
    QTRY_COMPARE_WITH_TIMEOUT(speeds->child(1)->text(1), QStringLiteral("600"), 2000);
    QVERIFY(unrealPanel->isEditable(speeds->child(2)));  // a map value can be changed too
    QTRY_COMPARE_WITH_TIMEOUT(childNamed(pawn, QStringLiteral("Title"))->text(1), QString::fromUtf8("\"Wanderer \xC3\x9C\""), 2000);
    QCOMPARE(childNamed(pawn, QStringLiteral("PlayerName"))->text(1), QStringLiteral("\"Tester\""));
    // Save .usmap: the game's mappings file.
    QVERIFY(window.findChild<QPushButton*>(QStringLiteral("unrealSaveUsmap"))->isEnabled());
    {
        QTemporaryDir usmapDir;
        const QString usmapPath = usmapDir.filePath(QStringLiteral("Test.usmap"));
        QString usmapError;
        const QString saved = unrealPanel->saveUsmap(usmapPath, &usmapError);
        QVERIFY2(saved.contains(QStringLiteral("classes and structs")), qPrintable(usmapError));
        QFile usmapFile(usmapPath);
        QVERIFY(usmapFile.open(QIODevice::ReadOnly));
        const QByteArray bytes = usmapFile.readAll();
        mmod::unreal::UsmapContents contents;
        std::string readError;
        QVERIFY2(mmod::unreal::read_usmap(std::vector<std::uint8_t>(bytes.begin(), bytes.end()), &contents, &readError),
                 readError.c_str());
        QVERIFY(std::any_of(contents.structs.begin(), contents.structs.end(), [](const auto& c) { return c.name == "BP_TestCharacter_C"; }));
    }
    tabs->setCurrentWidget(window.findChild<QWidget*>(QStringLiteral("unrealPanel")));
    screenshot(&window, QStringLiteral("6-unreal-browser"));

    // A string field goes into the address list as UTF-16 text at the string's characters.
    tree->setCurrentItem(childNamed(pawn, QStringLiteral("PlayerName")));
    QVERIFY(unrealAdd->isEnabled());
    unrealAdd->click();
    {
        const int nameRow = addresses->rowCount() - 1;
        QCOMPARE(addresses->entry(nameRow).type, mmod::ValueType::Text16);
        QTRY_COMPARE_WITH_TIMEOUT(cellText(nameRow, Model::ValueColumn), QStringLiteral("Tester"), 2000);
        QVERIFY(addresses->removeRows(nameRow, 1));
    }

    // Add Health: it becomes a pointer from GWorld, not a fixed address.
    tree->setCurrentItem(statsItem);
    QVERIFY(!unrealAdd->isEnabled());  // a struct isn't a single value
    tree->setCurrentItem(healthItem);
    QVERIFY(unrealAdd->isEnabled());
    unrealAdd->click();
    const int healthRow = addresses->rowCount() - 1;
    const QString pointerText = cellText(healthRow, Model::AddressColumn);
    QVERIFY2(pointerText.startsWith(QStringLiteral("MMOD-TestTarget.exe+0x")) && pointerText.contains(QChar(0x2192)),
             qPrintable(pointerText));
    QVERIFY(addresses->entry(healthRow).isPointer());
    QCOMPARE(cellText(healthRow, Model::DescriptionColumn), QStringLiteral("BP_TestCharacter_C_0.Health"));
    QCOMPARE(cellText(healthRow, Model::TypeColumn), QStringLiteral("Float"));
    QTRY_COMPARE_WITH_TIMEOUT(cellText(healthRow, Model::ValueColumn), QStringLiteral("87.5"), 2000);

    // Writing and freezing go through the pointer chain.
    QVERIFY(addresses->setData(addresses->index(healthRow, Model::ValueColumn), QStringLiteral("250"), Qt::EditRole));
    QCOMPARE(process.read<float>(unrealHealthAt_).value_or(-1.0f), 250.0f);
    QVERIFY(addresses->setData(addresses->index(healthRow, Model::FreezeColumn), Qt::Checked, Qt::CheckStateRole));
    QVERIFY(process.write<float>(unrealHealthAt_, 1.0f));
    QTRY_COMPARE_WITH_TIMEOUT(process.read<float>(unrealHealthAt_).value_or(-1.0f), 250.0f, 2000);
    QVERIFY(addresses->setData(addresses->index(healthRow, Model::FreezeColumn), Qt::Unchecked, Qt::CheckStateRole));

    // A field inside a struct.
    tree->setCurrentItem(level);
    unrealAdd->click();
    QCOMPARE(cellText(addresses->rowCount() - 1, Model::DescriptionColumn), QStringLiteral("BP_TestCharacter_C_0.Stats.Level"));
    QTRY_COMPARE_WITH_TIMEOUT(cellText(addresses->rowCount() - 1, Model::ValueColumn), QStringLiteral("7"), 2000);

    // Search by name.
    unrealSearch->setText(QStringLiteral("testchar"));
    unrealFind->click();
    QTRY_VERIFY_WITH_TIMEOUT(!unrealResults->isHidden() && unrealResults->rowCount() == 2, 10000);

    // ---- Pointer scanner: the target keeps its player in a static pointer -> health at +0 ----
    auto* dialog = window.showPointerScanner(healthAt_, mmod::ValueType::Int32, 4);
    QVERIFY(dialog);
    auto* depth = dialog->findChild<QSpinBox*>(QStringLiteral("pointerDepthSpin"));
    auto* scanPointers = dialog->findChild<QPushButton*>(QStringLiteral("pointerScanButton"));
    auto* rescanPointers = dialog->findChild<QPushButton*>(QStringLiteral("pointerRescanButton"));
    auto* pointerResults = dialog->findChild<QTableWidget*>(QStringLiteral("pointerResultsTable"));
    auto* pointerAdd = dialog->findChild<QPushButton*>(QStringLiteral("pointerAddButton"));
    auto* pointerStatus = dialog->findChild<QLabel*>(QStringLiteral("pointerStatusLabel"));
    QVERIFY(depth && scanPointers && rescanPointers && pointerResults && pointerAdd && pointerStatus);
    QVERIFY(!rescanPointers->isEnabled());
    depth->setValue(2);
    scanPointers->click();
    QTRY_VERIFY_WITH_TIMEOUT(rescanPointers->isEnabled(), 60000);
    QVERIFY2(pointerResults->rowCount() >= 1, qPrintable(pointerStatus->text()));
    int simple = -1;  // MMOD-TestTarget.exe+X -> 0
    for (int r = 0; r < pointerResults->rowCount(); ++r) {
        if (pointerResults->item(r, 0)->text().startsWith(QStringLiteral("MMOD-TestTarget.exe+")) &&
            pointerResults->item(r, 1) && pointerResults->item(r, 1)->text() == QStringLiteral("0") &&
            (pointerResults->columnCount() < 3 || !pointerResults->item(r, 2))) {
            simple = r;
        }
    }
    QVERIFY2(simple >= 0, "expected the chain MMOD-TestTarget.exe+X -> 0");
    screenshot(dialog, QStringLiteral("7-pointer-scanner"));
    // Added to survive game updates: found by the game's code too.
    auto* survive = dialog->findChild<QCheckBox*>(QStringLiteral("pointerSurviveCheck"));
    QVERIFY(survive);
    survive->setChecked(true);
    pointerResults->selectRow(simple);
    pointerAdd->click();
    const int pointerRow = addresses->rowCount() - 1;
    QCOMPARE(cellText(pointerRow, Model::DescriptionColumn), QStringLiteral("Pointer"));
    QVERIFY(!addresses->entry(pointerRow).signature.isEmpty());
    QVERIFY(cellText(pointerRow, Model::AddressColumn).contains(QStringLiteral("survives updates")));
    QTRY_COMPARE_WITH_TIMEOUT(cellText(pointerRow, Model::ValueColumn), QStringLiteral("12"), 2000);
    rescanPointers->click();
    QTRY_VERIFY_WITH_TIMEOUT(rescanPointers->isEnabled(), 30000);
    QVERIFY(pointerResults->rowCount() >= 1);
    QVERIFY(pointerStatus->text().contains(QStringLiteral("still lead")));

    // Results save to a file and load back (to rescan after restarting the game).
    {
        QTemporaryDir ptrDir;
        const QString file = ptrDir.filePath(QStringLiteral("health.mmodptr"));
        const auto saved = dialog->resultCount();
        QString ptrError;
        QVERIFY2(dialog->saveResults(file, &ptrError), qPrintable(ptrError));
        QVERIFY(dialog->loadResults(file, &ptrError));
        QCOMPARE(dialog->resultCount(), saved);
        QVERIFY(pointerStatus->text().contains(QStringLiteral("Loaded")));
        rescanPointers->click();
        QTRY_VERIFY_WITH_TIMEOUT(rescanPointers->isEnabled(), 30000);
        QVERIFY(pointerStatus->text().contains(QStringLiteral("still lead")));
    }
    dialog->close();
    const int expectedRows = addresses->rowCount();

    // ---- Themes: each applies cleanly (and gets a screenshot when asked) ----
    for (const auto& theme : mmod::app::themes()) {
        mmod::app::applyTheme(theme.id);
        QTest::qWait(50);
        screenshot(&window, QStringLiteral("theme-") + theme.id);
    }
    mmod::app::applyTheme(mmod::app::defaultThemeId());

    // Bad input shows a message instead of scanning.
    valueEdit->setText(QStringLiteral("lots"));
    nextScan->click();
    QTRY_VERIFY_WITH_TIMEOUT(nextScan->isEnabled(), 20000);
    QVERIFY(stats->text().contains(QStringLiteral("not a whole number")));
    QVERIFY(resultRow(results, healthAt_) >= 0);  // results kept

    // New Scan clears the results and unlocks the value type.
    firstScan->click();
    QCOMPARE(results->rowCount(), 0);
    QCOMPARE(firstScan->text(), QStringLiteral("First Scan"));
    QVERIFY(valueType->isEnabled());

    // ---- When the target exits, MMOD notices within about a second ----
    target_.kill();
    QVERIFY(target_.waitForFinished(5000));
    QTRY_VERIFY_WITH_TIMEOUT(!window.windowTitle().contains(QStringLiteral("MMOD-TestTarget.exe")), 5000);
    QCOMPARE(name->text(), QStringLiteral("—"));
    QCOMPARE(addresses->rowCount(), expectedRows);  // the list stays; values show as not attached
    QCOMPARE(tree->topLevelItemCount(), 0);           // the Unreal browser is cleared
    QVERIFY(!playerButton->isEnabled());
    QCOMPARE(cellText(0, Model::ValueColumn), QStringLiteral("—"));
    QCOMPARE(modules->model()->rowCount(), 0);
    QVERIFY(!detach->isEnabled());
    QVERIFY(!firstScan->isEnabled());
    QVERIFY(!hint->isHidden());
    QVERIFY(log->toPlainText().contains(QStringLiteral("has exited")));
    screenshot(&window, QStringLiteral("5-target-exited"));
}

void MainWindowTest::addressText() {
    using mmod::app::parseAddressText;
    QString module;
    quint64 offset = 0;
    QVERIFY(parseAddressText(QStringLiteral("Game.exe+1A2B0"), &module, &offset));
    QCOMPARE(module, QStringLiteral("Game.exe"));
    QCOMPARE(offset, quint64(0x1A2B0));
    QVERIFY(parseAddressText(QStringLiteral(" Game-Win64-Shipping.exe + 0x10 "), &module, &offset));
    QCOMPARE(module, QStringLiteral("Game-Win64-Shipping.exe"));
    QCOMPARE(offset, quint64(0x10));
    QVERIFY(parseAddressText(QStringLiteral("0x000001F2A3B4C5D0"), &module, &offset));
    QVERIFY(module.isEmpty());
    QCOMPARE(offset, quint64(0x1F2A3B4C5D0));
    QVERIFY(parseAddressText(QStringLiteral("1f2a"), &module, &offset));
    QCOMPARE(offset, quint64(0x1F2A));
    QVERIFY(!parseAddressText(QStringLiteral("+10"), &module, &offset));
    QVERIFY(!parseAddressText(QStringLiteral("Game.exe+"), &module, &offset));
    QVERIFY(!parseAddressText(QStringLiteral("health"), &module, &offset));
    QVERIFY(!parseAddressText(QString(), &module, &offset));

    // Pointer chains: "→" or "->", hex offsets, negative allowed.
    QList<qint64> offsets;
    QVERIFY(parseAddressText(QStringLiteral("MyGame-Win64-Shipping.exe+0x7F3E2A0 → 1D8 -> 0x38 → 0 → -10"),
                             &module, &offset, &offsets));
    QCOMPARE(module, QStringLiteral("MyGame-Win64-Shipping.exe"));
    QCOMPARE(offset, quint64(0x7F3E2A0));
    QCOMPARE(offsets, (QList<qint64>{0x1D8, 0x38, 0, -0x10}));
    QVERIFY(!parseAddressText(QStringLiteral("Game.exe+10 → 8"), &module, &offset));  // chain needs `offsets`
    QVERIFY(!parseAddressText(QStringLiteral("Game.exe+10 → zz"), &module, &offset, &offsets));
    mmod::app::AddressEntry chain;
    chain.module = QStringLiteral("Game.exe");
    chain.offset = 0x10;
    chain.offsets = {0x1D8, -0x10};
    QCOMPARE(mmod::app::addressText(chain), QStringLiteral("Game.exe+0x10 → 1D8 → -10"));

    mmod::app::AddressEntry e;
    e.module = QStringLiteral("Game.exe");
    e.offset = 0x1A2B0;
    QCOMPARE(mmod::app::addressText(e), QStringLiteral("Game.exe+0x1A2B0"));
    e.module.clear();
    QCOMPARE(mmod::app::addressText(e), QStringLiteral("0x000000000001A2B0"));
}

// Read-only check against a real Unreal game, e.g. MMOD_LIVE_GAME=MyGame-Win64-Shipping.exe.
// Skipped unless that variable is set. Optionally MMOD_LIVE_FIELD names a player field to open.
// The Godot tab on the practice program's fake Godot game: the tree, script variables, changing
// one, and adding one to the address list.
// Tools > Inject a DLL: the warning dialog describes the file, Inject stays off until the user
// says they trust it, and then the DLL is loaded into the game (the practice program).
void MainWindowTest::injectDll() {
    QProcess game;
    game.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {});
    QVERIFY(game.waitForStarted(5000));
    QTest::qWait(300);
    mmod::app::MainWindow window;
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto* search = window.findChild<QLineEdit*>(QStringLiteral("searchBox"));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    search->setText(QStringLiteral("MMOD-TestTarget"));
    int row = -1;
    QTRY_VERIFY_WITH_TIMEOUT(
        [&] {
            for (int r = 0; r < processes->model()->rowCount(); ++r) {
                if (processes->model()->index(r, 1).data().toString() == QString::number(game.processId())) row = r;
            }
            return row >= 0;
        }(),
        5000);
    processes->selectRow(row);
    window.findChild<QAction*>(QStringLiteral("attachAction"))->trigger();
    QVERIFY(window.windowTitle().contains(QString::number(game.processId())));
    QVERIFY(window.findChild<QAction*>(QStringLiteral("injectDllAction")));

    const QString path = QStringLiteral(MMOD_TEST_DLL_PATH);
    auto* dialog = window.injectDll(path);
    QVERIFY(dialog);
    QVERIFY(dialog->usable());
    QVERIFY(dialog->findChild<QLabel*>(QStringLiteral("injectDllWarning"))->text().contains(QStringLiteral("can't tell")));
    QVERIFY(dialog->findChild<QLabel*>(QStringLiteral("injectDllKind"))->text().contains(QStringLiteral("same as the game")));
    QVERIFY(dialog->findChild<QLabel*>(QStringLiteral("injectDllSignature"))->text().startsWith(QStringLiteral("Not signed")));
    QCOMPARE(dialog->findChild<QLabel*>(QStringLiteral("injectDllHash"))->text().size(), 64);
    auto* trust = dialog->findChild<QCheckBox*>(QStringLiteral("injectDllTrust"));
    auto* inject = dialog->findChild<QPushButton*>(QStringLiteral("injectDllButton"));
    QVERIFY(trust && inject);
    QVERIFY(!inject->isEnabled());
    trust->setChecked(true);
    QVERIFY(inject->isEnabled());
    screenshot(dialog, QStringLiteral("inject-dll"));

    // The result comes up in a message box: read it and close it.
    QString shown;
    QTimer closer;
    connect(&closer, &QTimer::timeout, this, [&shown] {
        if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
            shown = box->text();
            box->accept();
        }
    });
    closer.start(50);
    inject->click();
    QTRY_VERIFY_WITH_TIMEOUT(!shown.isEmpty(), 15000);
    QVERIFY2(shown.contains(QStringLiteral("is loaded in the game")), qPrintable(shown));
    auto process = mmod::Process::open(static_cast<std::uint32_t>(game.processId()));
    bool loaded = false;
    for (const auto& m : process.modules()) loaded = loaded || QFileInfo(QString::fromStdWString(m.path)) == QFileInfo(path);
    QVERIFY(loaded);

    // Not a DLL: explained, and Inject can't be turned on.
    auto* exe = window.injectDll(QStringLiteral(MMOD_TEST_TARGET_PATH));
    QVERIFY(exe && !exe->usable());
    QVERIFY(exe->findChild<QLabel*>(QStringLiteral("injectDllProblem")));
    QVERIFY(!exe->findChild<QCheckBox*>(QStringLiteral("injectDllTrust"))->isEnabled());
    exe->reject();
    game.kill();
    game.waitForFinished(3000);
}

// Cheat Engine tables (.CT): values, pointers (both ways of writing them), groups and Auto
// Assembler scripts come over; Lua, custom types and calculations are reported, never run.
void MainWindowTest::cheatTable() {
    using mmod::app::parseCheatEngineAddress;
    QString module;
    quint64 offset = 0;
    QList<qint64> chain;
    QVERIFY(parseCheatEngineAddress(QStringLiteral("\"Game-Win64-Shipping.exe\"+1A2B0"), {QStringLiteral("38"), QStringLiteral("1D8")},
                                    &module, &offset, &chain));
    QCOMPARE(module, QStringLiteral("Game-Win64-Shipping.exe"));
    QCOMPARE(offset, quint64(0x1A2B0));
    QCOMPARE(chain, (QList<qint64>{0x1D8, 0x38}));  // Cheat Engine lists the last offset first
    QVERIFY(parseCheatEngineAddress(QStringLiteral("[[Game.exe+10]+1D8]+38"), {}, &module, &offset, &chain));
    QCOMPARE(module, QStringLiteral("Game.exe"));
    QCOMPARE(offset, quint64(0x10));
    QCOMPARE(chain, (QList<qint64>{0x1D8, 0x38}));
    QVERIFY(parseCheatEngineAddress(QStringLiteral("pPlayer+10"), {}, &module, &offset, &chain));
    QCOMPARE(module, QStringLiteral("pPlayer"));
    QCOMPARE(offset, quint64(0x10));
    QVERIFY(chain.isEmpty());
    QVERIFY(parseCheatEngineAddress(QStringLiteral("1F2A3B40"), {}, &module, &offset, &chain));
    QVERIFY(module.isEmpty());
    QCOMPARE(offset, quint64(0x1F2A3B40));
    QVERIFY(!parseCheatEngineAddress(QStringLiteral("Game.exe+10*4"), {}, &module, &offset, &chain));
    QVERIFY(!parseCheatEngineAddress(QStringLiteral("Game.exe+10"), {QStringLiteral("pOffset")}, &module, &offset, &chain));

    const QByteArray xml = R"(<?xml version="1.0" encoding="utf-8"?>
<CheatTable CheatEngineTableVersion="45">
  <CheatEntries>
    <CheatEntry>
      <ID>1</ID>
      <Description>"Infinite health"</Description>
      <VariableType>Auto Assembler Script</VariableType>
      <AssemblerScript>[ENABLE]
alloc(newmem,64)
registersymbol(pPlayer)
[DISABLE]
unregistersymbol(pPlayer)
dealloc(newmem)
</AssemblerScript>
      <CheatEntries>
        <CheatEntry>
          <ID>2</ID>
          <Description>"Health"</Description>
          <VariableType>Float</VariableType>
          <Address>pPlayer+10</Address>
          <Hotkeys><Hotkey><Action>Set Value</Action><Keys><Key>112</Key></Keys><Value>100</Value></Hotkey></Hotkeys>
        </CheatEntry>
      </CheatEntries>
    </CheatEntry>
    <CheatEntry>
      <ID>8</ID>
      <Description>"Infinite health"</Description>
      <VariableType>Auto Assembler Script</VariableType>
      <AssemblerScript>[ENABLE]
[DISABLE]
</AssemblerScript>
    </CheatEntry>
    <CheatEntry>
      <ID>3</ID>
      <Description>"Player"</Description>
      <GroupHeader>1</GroupHeader>
      <CheatEntries>
        <CheatEntry>
          <ID>4</ID>
          <Description>"Gold"</Description>
          <LastState Value="250" Activated="1" RealAddress="1F2A3B4C"/>
          <VariableType>4 Bytes</VariableType>
          <Address>Game.exe+1A2B0</Address>
          <Offsets><Offset>38</Offset><Offset>1D8</Offset></Offsets>
        </CheatEntry>
        <CheatEntry>
          <ID>5</ID>
          <Description>"Name"</Description>
          <VariableType>String</VariableType>
          <Length>12</Length>
          <Unicode>1</Unicode>
          <Address>[Game.exe+2000]+40</Address>
        </CheatEntry>
        <CheatEntry>
          <ID>6</ID>
          <Description>"Odd"</Description>
          <VariableType>Custom</VariableType>
          <CustomType>Float Big Endian</CustomType>
          <Address>Game.exe+3000</Address>
        </CheatEntry>
        <CheatEntry>
          <ID>7</ID>
          <Description>"Computed"</Description>
          <VariableType>4 Bytes</VariableType>
          <Address>Game.exe+10*4</Address>
        </CheatEntry>
      </CheatEntries>
    </CheatEntry>
  </CheatEntries>
  <LuaScript>print("hello from Cheat Engine")</LuaScript>
</CheatTable>
)";
    mmod::app::CheatTableImport table;
    QString error;
    QVERIFY2(mmod::app::readCheatTable(xml, &table, &error), qPrintable(error));
    QCOMPARE(table.entries.size(), 3);
    QCOMPARE(table.entries[0].description, QStringLiteral("Infinite health / Health"));
    QCOMPARE(table.entries[0].module, QStringLiteral("pPlayer"));
    QCOMPARE(table.entries[0].type, mmod::ValueType::Float);
    QCOMPARE(table.entries[1].description, QStringLiteral("Player / Gold"));
    QCOMPARE(table.entries[1].offsets, (QList<qint64>{0x1D8, 0x38}));
    QVERIFY(!table.entries[1].frozen);  // "Activated" in Cheat Engine: not frozen on opening
    QCOMPARE(table.entries[2].type, mmod::ValueType::Text16);
    QCOMPARE(table.entries[2].length, 24);
    QCOMPARE(table.entries[2].offsets, (QList<qint64>{0x40}));
    QCOMPARE(table.scripts.size(), 2);
    QCOMPARE(table.scripts[0].name, QStringLiteral("Infinite health"));
    QCOMPARE(table.scripts[1].name, QStringLiteral("Infinite health (2)"));  // repeated names stay apart
    QVERIFY(table.scripts[0].text.contains(QStringLiteral("registersymbol(pPlayer)")));
    QCOMPARE(table.skipped.size(), 3);  // the custom type, the calculation, the Lua script
    QVERIFY(table.skipped.join('\n').contains(QStringLiteral("Lua script")));
    QVERIFY(table.notes.join('\n').contains(QStringLiteral("hotkeys")));
    QVERIFY(!mmod::app::readCheatTable("<NotATable/>", &table, &error));

    // Opened in the window (File > Open): replaces the list, scripts switched off, nothing run.
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("Game.CT"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(xml);
    file.close();
    mmod::app::MainWindow window;
    QVERIFY2(window.openProject(path, &error), qPrintable(error));
    auto* list = window.findChild<QTableView*>(QStringLiteral("addressListView"));
    QVERIFY(list);
    QCOMPARE(list->model()->rowCount(), 3);
    QVERIFY(window.lastImportReport().first().contains(QStringLiteral("Save it")));
    QVERIFY(window.windowTitle().contains(QLatin1Char('*')));

    // A symbol from a script leads to the address (here in this test's own process).
    auto process = mmod::Process::open(static_cast<std::uint32_t>(QCoreApplication::applicationPid()));
    const mmod::Address target = reinterpret_cast<mmod::Address>(&table);
    mmod::app::AddressListModel model;
    model.setProcess(&process, mmod::ModuleMap(process.modules()));
    model.setSymbolLookup([target](const QString& name) -> std::optional<mmod::Address> {
        if (name.compare(QStringLiteral("pPlayer"), Qt::CaseInsensitive) == 0) return target - 0x10;
        return std::nullopt;
    });
    mmod::app::AddressEntry viaSymbol;
    viaSymbol.module = QStringLiteral("pPlayer");
    viaSymbol.offset = 0x10;
    QCOMPARE(model.resolve(viaSymbol), std::optional<mmod::Address>(target));
    mmod::app::AddressEntry unknown;
    unknown.module = QStringLiteral("pNobody");
    QVERIFY(!model.resolve(unknown));
}

// Memory tab > Pause the game here: the Debugger window stops the game at the instruction,
// shows the code and registers, steps, and closing it lets the game carry on.
void MainWindowTest::debuggerWindow() {
    QProcess game;
    game.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {});
    QVERIFY(game.waitForStarted(5000));
    const QRegularExpression codeLine(QStringLiteral(R"(hunger[^\n]*code at 0x([0-9A-Fa-f]+))"));
    QString output;
    for (int i = 0; i < 50 && !codeLine.match(output).hasMatch(); ++i) {
        game.waitForReadyRead(100);
        output += QString::fromLocal8Bit(game.readAllStandardOutput());
    }
    const auto match = codeLine.match(output);
    QVERIFY2(match.hasMatch(), qPrintable(output));
    const auto code = static_cast<mmod::Address>(match.captured(1).toULongLong(nullptr, 16));

    mmod::app::MainWindow window;
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto* search = window.findChild<QLineEdit*>(QStringLiteral("searchBox"));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    search->setText(QStringLiteral("MMOD-TestTarget"));
    int row = -1;
    QTRY_VERIFY_WITH_TIMEOUT(
        [&] {
            for (int r = 0; r < processes->model()->rowCount(); ++r) {
                if (processes->model()->index(r, 1).data().toString() == QString::number(game.processId())) row = r;
            }
            return row >= 0;
        }(),
        5000);
    processes->selectRow(row);
    window.findChild<QAction*>(QStringLiteral("attachAction"))->trigger();

    QPointer<mmod::app::DebuggerDialog> dialog = window.startDebugger(code);
    QVERIFY(dialog);
    QVERIFY2(dialog->started(), qPrintable(dialog->startError()));
    auto* status = dialog->findChild<QLabel*>(QStringLiteral("debugStatus"));
    auto* stepInto = dialog->findChild<QPushButton*>(QStringLiteral("debugStepInto"));
    auto* run = dialog->findChild<QPushButton*>(QStringLiteral("debugRun"));
    auto* codeView = dialog->findChild<QTableWidget*>(QStringLiteral("debugCode"));
    auto* registers = dialog->findChild<QTableWidget*>(QStringLiteral("debugRegisters"));
    QTRY_VERIFY_WITH_TIMEOUT(status->text().startsWith(QStringLiteral("Paused")), 5000);
    QVERIFY(status->text().contains(QStringLiteral("breakpoint")));
    QVERIFY(stepInto->isEnabled());
    QVERIFY(codeView->rowCount() > 4);
    QVERIFY(registers->rowCount() >= 17);
    QCOMPARE(dialog->stepper()->state().ip, code);
    screenshot(dialog, QStringLiteral("debugger"));

    stepInto->click();
    QTRY_VERIFY_WITH_TIMEOUT(status->text().contains(QStringLiteral("after a step")), 5000);
    QVERIFY(dialog->stepper()->state().ip != code);
    run->click();
    QTRY_VERIFY_WITH_TIMEOUT(status->text().contains(QStringLiteral("reached the breakpoint")), 5000);

    // Closing lets the game carry on (and a watch can start: only one debugger at a time).
    dialog->close();
    QTRY_VERIFY(dialog.isNull());
    QTest::qWait(200);
    QCOMPARE(game.state(), QProcess::Running);
    game.kill();
    game.waitForFinished(3000);
}

// Address list > Graph this value: 10 readings a second of the practice program's hunger, which
// the game drains, so the line goes down.
void MainWindowTest::valueGraph() {
    QProcess game;
    game.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {});
    QVERIFY(game.waitForStarted(5000));
    const QRegularExpression hungerLine(QStringLiteral(R"(hunger\s+\(int32\)\s+-?\d+\s+at 0x([0-9A-Fa-f]+))"));
    QString output;
    for (int i = 0; i < 50 && !hungerLine.match(output).hasMatch(); ++i) {
        game.waitForReadyRead(100);
        output += QString::fromLocal8Bit(game.readAllStandardOutput());
    }
    const auto match = hungerLine.match(output);
    QVERIFY2(match.hasMatch(), qPrintable(output));
    auto process = mmod::Process::open(static_cast<std::uint32_t>(game.processId()));
    mmod::app::AddressListModel model;
    model.setProcess(&process, mmod::ModuleMap(process.modules()));
    mmod::app::AddressEntry hunger;
    hunger.description = QStringLiteral("Hunger");
    hunger.offset = match.captured(1).toULongLong(nullptr, 16);
    hunger.type = mmod::ValueType::Int32;
    hunger.length = 4;

    mmod::app::ValueGraphDialog dialog(&model, hunger);
    dialog.setAttribute(Qt::WA_DeleteOnClose, false);
    dialog.show();
    QTRY_VERIFY_WITH_TIMEOUT(dialog.samples().size() >= 12, 5000);
    QVERIFY(dialog.samples().front().value > dialog.samples().back().value);  // draining
    QVERIFY(dialog.findChild<QLabel*>(QStringLiteral("valueGraphSummary"))->text().startsWith(QStringLiteral("Now:")));
    screenshot(&dialog, QStringLiteral("value-graph"));

    // Paused: no new readings.
    dialog.findChild<QPushButton*>(QStringLiteral("valueGraphPause"))->click();
    const auto count = dialog.samples().size();
    QTest::qWait(400);
    QCOMPARE(dialog.samples().size(), count);
    game.kill();
    game.waitForFinished(3000);
}

// Scanner tab > Group of values: finds where values sit together (here in this test's own memory).
void MainWindowTest::groupScan() {
    struct Player {
        std::int32_t health = 24'680'135;
        std::int32_t pad[5] = {};
        float speed = 3.25f;
    };
    auto player = std::make_unique<Player>();
    auto process = mmod::Process::open(static_cast<std::uint32_t>(QCoreApplication::applicationPid()));
    mmod::app::ScanPanel panel;
    panel.setProcess(&process);
    panel.show();
    auto* type = panel.findChild<QComboBox*>(QStringLiteral("scanTypeCombo"));
    const int group = type->findData(mmod::app::ScanPanel::kGroupScan);
    QVERIFY(group >= 0);
    type->setCurrentIndex(group);
    auto* within = panel.findChild<QSpinBox*>(QStringLiteral("scanGroupWithin"));
    QVERIFY(within->isVisibleTo(&panel));
    QVERIFY(!panel.findChild<QComboBox*>(QStringLiteral("valueTypeCombo"))->isEnabled());
    panel.findChild<QLineEdit*>(QStringLiteral("scanValueEdit"))->setText(QStringLiteral("4:24680135 f:3.25"));
    panel.findChild<QPushButton*>(QStringLiteral("firstScanButton"))->click();
    auto* results = panel.findChild<QTableWidget*>(QStringLiteral("scanResultsTable"));
    const QString where = QStringLiteral("%1").arg(reinterpret_cast<quintptr>(&player->health), 0, 16).toUpper();
    QTRY_VERIFY_WITH_TIMEOUT(
        [&] {
            for (int r = 0; r < results->rowCount(); ++r) {
                if (results->item(r, 0) && results->item(r, 0)->text().toUpper().contains(where)) return true;
            }
            return false;
        }(),
        20000);
    // After a group scan the scan narrows by the first value (4 bytes), like any other scan.
    QCOMPARE(panel.findChild<QComboBox*>(QStringLiteral("valueTypeCombo"))->currentData().toInt(),
             static_cast<int>(mmod::ValueType::Int32));
    QCOMPARE(type->findData(mmod::app::ScanPanel::kGroupScan), -1);
    QVERIFY(!within->isVisibleTo(&panel));
}

// Help > Check for updates: off at start unless switched on; reads the latest release (here from
// a local file standing in for GitHub) and says whether it's newer.
void MainWindowTest::updateCheck() {
    using mmod::app::isNewerVersion;
    QVERIFY(isNewerVersion(QStringLiteral("v1.0.2"), QStringLiteral("1.0.1")));
    QVERIFY(isNewerVersion(QStringLiteral("1.10.0"), QStringLiteral("1.9.9")));
    QVERIFY(!isNewerVersion(QStringLiteral("v1.0.1"), QStringLiteral("1.0.1")));
    QVERIFY(!isNewerVersion(QStringLiteral("1.0.0"), QStringLiteral("1.0.1")));
    QVERIFY(!isNewerVersion(QStringLiteral("nonsense"), QStringLiteral("1.0.1")));

    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("latest.json"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(R"({"tag_name": "v99.0.0", "html_url": "https://evil.example/download"})");
    file.close();
    qputenv("MMOD_UPDATE_URL", QUrl::fromLocalFile(path).toString().toUtf8());
    mmod::app::MainWindow window;
    auto* atStart = window.findChild<QAction*>(QStringLiteral("checkUpdatesAtStartAction"));
    QVERIFY(atStart && !atStart->isChecked());  // off unless the user turns it on
    window.checkForUpdates(false);
    QTRY_VERIFY_WITH_TIMEOUT(!window.lastUpdateMessage().isEmpty(), 5000);
    QVERIFY2(window.lastUpdateMessage().contains(QStringLiteral("99.0.0 is out")), qPrintable(window.lastUpdateMessage()));
    // A release page anywhere but MMOD's own GitHub isn't offered.
    QVERIFY(!window.lastUpdateMessage().contains(QStringLiteral("evil.example")));
    QVERIFY(window.lastUpdateMessage().contains(QStringLiteral("github.com/Wverit/MMOD")));
    qunsetenv("MMOD_UPDATE_URL");
}

// Help > Check for updates > Download and install: only MMOD's own release files, checked against
// SHA256SUMS.txt; the swap puts every old file back if one can't be replaced.
void MainWindowTest::updater() {
    namespace up = mmod::app::updater;
    auto write = [](const QString& path, const QByteArray& bytes) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
    };
    auto read = [](const QString& path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    QString error;

    // The release's files: only from MMOD's own GitHub downloads.
    const QString base = QStringLiteral("https://github.com/Wverit/MMOD/releases/download/v9.9.9/");
    auto release = [&](const QString& zipUrl) {
        return QJsonObject{{"tag_name", "v9.9.9"},
                           {"html_url", "https://github.com/Wverit/MMOD/releases/tag/v9.9.9"},
                           {"assets", QJsonArray{QJsonObject{{"name", "MMOD-9.9.9-win64.zip"}, {"browser_download_url", zipUrl}},
                                                 QJsonObject{{"name", "SHA256SUMS.txt"}, {"browser_download_url", base + "SHA256SUMS.txt"}}}}};
    };
    const auto good = up::parseRelease(release(base + "MMOD-9.9.9-win64.zip"), &error);
    QVERIFY2(good && good->version == QStringLiteral("9.9.9") && good->zipName == QStringLiteral("MMOD-9.9.9-win64.zip"), qPrintable(error));
    QVERIFY(!up::parseRelease(release(QStringLiteral("https://evil.example/MMOD-9.9.9-win64.zip")), &error));
    QVERIFY2(error.contains(QStringLiteral("aren't MMOD's own")), qPrintable(error));
    QVERIFY(!up::parseRelease(release(QStringLiteral("https://github.com/someone/else/releases/download/v9.9.9/x.zip")), &error));
    QVERIFY(!up::parseRelease(QJsonObject{{"tag_name", "v9.9.9"}}, &error));
    QVERIFY(!up::isAllowedDownload(QUrl::fromLocalFile(QStringLiteral("C:/x.zip"))));  // local files only while testing
    QVERIFY(up::isAllowedRedirect(QUrl(QStringLiteral("https://objects.githubusercontent.com/x"))));
    QVERIFY(!up::isAllowedRedirect(QUrl(QStringLiteral("http://objects.githubusercontent.com/x"))));
    QVERIFY(!up::isAllowedRedirect(QUrl(QStringLiteral("https://githubusercontent.com.evil.example/x"))));
    QCOMPARE(up::checksumFor("abc123  MMOD-9.9.9-win64.zip\r\nfff  other.zip\n", QStringLiteral("MMOD-9.9.9-win64.zip")), QStringLiteral("abc123"));
    QCOMPARE(up::checksumFor("ABC  *a.zip\n", QStringLiteral("a.zip")), QStringLiteral("abc"));
    QVERIFY(up::checksumFor("abc  b.zip\n", QStringLiteral("a.zip")).isEmpty());

    // This test runs from a build folder: MMOD built from source doesn't overwrite itself.
    QVERIFY(up::cannotUpdateIn(QCoreApplication::applicationDirPath()).contains(QStringLiteral("built from source")));
    QTemporaryDir dir;
    QVERIFY(up::cannotUpdateIn(dir.path()).isEmpty());

    // The swap.
    const QString install = dir.filePath(QStringLiteral("install"));
    const QString staging = dir.filePath(QStringLiteral("staging"));
    QVERIFY(write(install + "/MMOD.exe", "old exe") && write(install + "/x86/helper.dll", "old dll") && write(install + "/mine.txt", "kept"));
    QVERIFY(write(staging + "/MMOD.exe", "new exe") && write(staging + "/x86/helper.dll", "new dll") && write(staging + "/docs/new.md", "new"));
    {
        // A file that can't be moved (open without sharing): nothing changes.
        HANDLE locked = CreateFileW(reinterpret_cast<const wchar_t*>(QDir::toNativeSeparators(install + "/x86/helper.dll").utf16()),
                                    GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        QVERIFY(locked != INVALID_HANDLE_VALUE);
        QVERIFY(!up::install(staging, install, &error));
        CloseHandle(locked);
        QVERIFY2(error.contains(QStringLiteral("MMOD is as it was")), qPrintable(error));
        QCOMPARE(read(install + "/MMOD.exe"), QByteArray("old exe"));
        QCOMPARE(read(install + "/x86/helper.dll"), QByteArray("old dll"));
        QVERIFY(!QFileInfo::exists(install + "/docs/new.md"));
        QVERIFY(!QFileInfo::exists(install + "/" + up::kOldFolder));
    }
    QVERIFY2(up::install(staging, install, &error), qPrintable(error));
    QCOMPARE(read(install + "/MMOD.exe"), QByteArray("new exe"));
    QCOMPARE(read(install + "/x86/helper.dll"), QByteArray("new dll"));
    QCOMPARE(read(install + "/docs/new.md"), QByteArray("new"));
    QCOMPARE(read(install + "/mine.txt"), QByteArray("kept"));
    QCOMPARE(read(install + "/" + up::kOldFolder + "/MMOD.exe"), QByteArray("old exe"));
    QSettings().setValue(QStringLiteral("updates/installed"), QStringLiteral("9.9.9"));
    QCOMPARE(up::cleanUpAfterUpdate(install), QStringLiteral("9.9.9"));
    QVERIFY(!QFileInfo::exists(install + "/" + up::kOldFolder));
    QVERIFY(up::cleanUpAfterUpdate(install).isEmpty());

    // Downloading (local files stand in for GitHub's), checking and unpacking.
    const QString packed = dir.filePath(QStringLiteral("pack"));
    QVERIFY(write(packed + "/MMOD-9.9.9-win64/MMOD.exe", "new exe"));
    const QString zip = dir.filePath(QStringLiteral("MMOD-9.9.9-win64.zip"));
    QProcess tar;
    tar.start(QStringLiteral("C:/Windows/System32/tar.exe"), {QStringLiteral("-a"), QStringLiteral("-cf"), zip, QStringLiteral("-C"), packed,
                                                              QStringLiteral("MMOD-9.9.9-win64")});
    QVERIFY(tar.waitForFinished(30000) && tar.exitCode() == 0);
    qputenv("MMOD_UPDATE_URL", QUrl::fromLocalFile(dir.filePath(QStringLiteral("latest.json"))).toString().toUtf8());
    auto download = [&](const QByteArray& sums) {
        QVERIFY(write(dir.filePath(QStringLiteral("SHA256SUMS.txt")), sums));
        up::Release r;
        r.version = QStringLiteral("9.9.9");
        r.zipName = QStringLiteral("MMOD-9.9.9-win64.zip");
        r.zip = QUrl::fromLocalFile(zip);
        r.sums = QUrl::fromLocalFile(dir.filePath(QStringLiteral("SHA256SUMS.txt")));
        up::Downloader d;
        QSignalSpy done(&d, &up::Downloader::finished);
        d.start(r, dir.filePath(QStringLiteral("download-%1").arg(QDateTime::currentMSecsSinceEpoch())));
        QVERIFY(done.wait(30000));
        error = done.at(0).at(1).toString();
        QCOMPARE(done.at(0).at(0).toBool(), sums.startsWith(up::sha256Of(zip).toLatin1()));
    };
    download(up::sha256Of(zip).toLatin1() + "  MMOD-9.9.9-win64.zip\n");
    QCOMPARE(read(error + "/MMOD.exe"), QByteArray("new exe"));  // the unpacked folder
    download("0000  MMOD-9.9.9-win64.zip\n");
    QVERIFY2(error.contains(QStringLiteral("damaged")), qPrintable(error));
    qunsetenv("MMOD_UPDATE_URL");
}

// Saves with structure show as named values; a change rewrites only that value's bytes.
void MainWindowTest::saveEditorValues() {
    QTemporaryDir dir;
    auto writeFile = [&dir](const QString& name, const QByteArray& bytes) {
        const QString path = dir.filePath(name);
        QFile f(path);
        if (f.open(QIODevice::WriteOnly)) f.write(bytes);
        return path;
    };
    auto readFile = [](const QString& path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    QString error;

    // JSON (saved as .sav: found by what's in it). Key order, spacing and the rest stay as they were.
    const QByteArray json = "\xEF\xBB\xBF{\"b\": 1,\r\n  \"a\": {\"gold\": 250, \"name\": \"Gn\\\"ome\"},\r\n"
                            "  \"list\": [1.5, true, null]}";
    const QString jsonPath = writeFile(QStringLiteral("slot.sav"), json);
    {
        mmod::app::SaveEditor editor;
        editor.setAttribute(Qt::WA_DeleteOnClose, false);
        QVERIFY2(editor.openFile(jsonPath, &error), qPrintable(error));
        QCOMPARE(editor.fields().format, mmod::app::SaveFormat::Json);
        QCOMPARE(editor.fields().fields.size(), 6);
        const int gold = editor.fieldIndex(QStringLiteral("a.gold"));
        const int name = editor.fieldIndex(QStringLiteral("a.name"));
        QVERIFY(gold >= 0 && name >= 0);
        QCOMPARE(editor.fields().fields[name].value, QStringLiteral("Gn\"ome"));
        QVERIFY(!editor.fields().fields[editor.fieldIndex(QStringLiteral("list[2]"))].editable);  // null
        QVERIFY(!editor.setField(gold, QStringLiteral("2.5"), &error));  // a whole number stays whole
        QVERIFY(error.contains(QStringLiteral("whole number")));
        QVERIFY2(editor.setField(gold, QStringLiteral("999999"), &error), qPrintable(error));
        QVERIFY2(editor.setField(editor.fieldIndex(QStringLiteral("a.name")), QStringLiteral("Hi \"you\""), &error),
                 qPrintable(error));
        QVERIFY2(editor.setField(editor.fieldIndex(QStringLiteral("list[1]")), QStringLiteral("false"), &error),
                 qPrintable(error));
        QCOMPARE(editor.data(), QByteArray("\xEF\xBB\xBF{\"b\": 1,\r\n  \"a\": {\"gold\": 999999, \"name\": "
                                           "\"Hi \\\"you\\\"\"},\r\n  \"list\": [1.5, false, null]}"));
        QCOMPARE(editor.fields().fields[editor.fieldIndex(QStringLiteral("a.name"))].value, QStringLiteral("Hi \"you\""));
        editor.show();
        screenshot(&editor, QStringLiteral("save-editor-values"));
        QVERIFY2(editor.save(&error), qPrintable(error));
        // Compare with the original: the changed names are the ones highlighted.
        editor.compareWith(editor.backupPath(), &error);
        QCOMPARE(editor.changedFields(), (QSet<QString>{QStringLiteral("a.gold"), QStringLiteral("a.name"),
                                                        QStringLiteral("list[1]")}));
        // Typing in the table changes the value too.
        auto* table = editor.findChild<QTableWidget*>(QStringLiteral("saveFieldsTable"));
        QVERIFY(table);
        table->item(gold, 1)->setText(QStringLiteral("7"));
        QTRY_COMPARE(editor.fields().fields[gold].value, QStringLiteral("7"));
        QVERIFY(editor.modified());
        auto* filter = editor.findChild<QLineEdit*>(QStringLiteral("saveFieldFilter"));
        filter->setText(QStringLiteral("gold"));
        QVERIFY(!table->isRowHidden(gold));
        QVERIFY(table->isRowHidden(editor.fieldIndex(QStringLiteral("b"))));
        editor.setField(gold, QStringLiteral("250"));
        QVERIFY(editor.save(&error));
    }

    // Godot's ConfigFile: sections, a dictionary over several lines, a value MMOD writes as typed.
    const QByteArray cfg = "; settings\n[Audio]\n\nmaster_volume=0.51\nmuted=false\n\n[player]\nname=\"Gnome\"\n"
                           "stats={\n\"hp\": 10,\n\"tags\": [\"a\", \"b\"]\n}\nspot=Vector2(1, 2)\n";
    {
        mmod::app::SaveEditor editor;
        editor.setAttribute(Qt::WA_DeleteOnClose, false);
        QVERIFY2(editor.openFile(writeFile(QStringLiteral("settings.cfg"), cfg), &error), qPrintable(error));
        QCOMPARE(editor.fields().format, mmod::app::SaveFormat::Settings);
        const auto& f = editor.fields();
        QCOMPARE(f.fields.size(), 7);
        QCOMPARE(f.fields[editor.fieldIndex(QStringLiteral("[Audio] master_volume"))].kind, mmod::app::SaveField::Kind::Number);
        QCOMPARE(f.fields[editor.fieldIndex(QStringLiteral("[player] name"))].value, QStringLiteral("Gnome"));
        QCOMPARE(f.fields[editor.fieldIndex(QStringLiteral("[player] stats.hp"))].value, QStringLiteral("10"));
        QCOMPARE(f.fields[editor.fieldIndex(QStringLiteral("[player] stats.tags[1]"))].value, QStringLiteral("b"));
        QCOMPARE(f.fields[editor.fieldIndex(QStringLiteral("[player] spot"))].kind, mmod::app::SaveField::Kind::Other);
        QVERIFY(editor.setField(editor.fieldIndex(QStringLiteral("[player] stats.hp")), QStringLiteral("99"), &error));
        QVERIFY(editor.setField(editor.fieldIndex(QStringLiteral("[player] spot")), QStringLiteral("Vector2(5, 6)"), &error));
        QVERIFY(editor.setField(editor.fieldIndex(QStringLiteral("[Audio] muted")), QStringLiteral("yes"), &error));
        QByteArray expected = cfg;
        expected.replace("\"hp\": 10", "\"hp\": 99").replace("Vector2(1, 2)", "Vector2(5, 6)").replace("muted=false", "muted=true");
        QCOMPARE(editor.data(), expected);
    }
    // An INI file's Windows path in quotes isn't Godot text: shown and written exactly as it is.
    {
        mmod::app::SaveEditor editor;
        editor.setAttribute(Qt::WA_DeleteOnClose, false);
        QVERIFY(editor.openFile(writeFile(QStringLiteral("game.ini"), "[Paths]\nsaves=\"C:\\Games\\Saves\"\n"), &error));
        const int saves = editor.fieldIndex(QStringLiteral("[Paths] saves"));
        QVERIFY(saves >= 0);
        QCOMPARE(editor.fields().fields[saves].value, QStringLiteral("\"C:\\Games\\Saves\""));
        QVERIFY(editor.setField(saves, QStringLiteral("\"D:\\Saves\""), &error));
        QCOMPARE(editor.data(), QByteArray("[Paths]\nsaves=\"D:\\Saves\"\n"));
    }

    // Godot's binary values (FileAccess.store_var): Godot 4, then Godot 3.
    auto u32 = [](QByteArray& b, quint32 v) { b.append(reinterpret_cast<const char*>(&v), 4); };
    auto text = [&u32](QByteArray& b, const QByteArray& s) {
        u32(b, static_cast<quint32>(s.size()));
        b += s;
        b += QByteArray((4 - s.size() % 4) % 4, '\0');
    };
    auto key = [&](QByteArray& b, const QByteArray& s) {
        u32(b, 4);
        text(b, s);
    };
    QByteArray v4;
    u32(v4, 27);  // a dictionary
    u32(v4, 6);
    key(v4, "gold");
    u32(v4, 2);
    u32(v4, 250);
    key(v4, "speed");
    u32(v4, 3);
    const float speed = 1.5f;
    v4.append(reinterpret_cast<const char*>(&speed), 4);
    key(v4, "name");
    u32(v4, 4);
    text(v4, "Gnome");
    key(v4, "alive");
    u32(v4, 1);
    u32(v4, 1);
    key(v4, "spot");
    u32(v4, 5);  // Vector2
    const float spot[2] = {1.f, 2.f};
    v4.append(reinterpret_cast<const char*>(spot), 8);
    key(v4, "big");
    u32(v4, 2 | (1u << 16));  // a 64-bit whole number
    const qint64 big = 5'000'000'000;
    v4.append(reinterpret_cast<const char*>(&big), 8);
    QByteArray godot4;
    u32(godot4, static_cast<quint32>(v4.size()));
    godot4 += v4;
    {
        mmod::app::SaveEditor editor;
        editor.setAttribute(Qt::WA_DeleteOnClose, false);
        const QString path = writeFile(QStringLiteral("progress.dat"), godot4);
        QVERIFY2(editor.openFile(path, &error), qPrintable(error));
        const auto& f = editor.fields();
        QCOMPARE(f.format, mmod::app::SaveFormat::GodotBinary);
        QCOMPARE(f.godotVersion, 4);
        QCOMPARE(f.fields.size(), 6);
        QCOMPARE(f.fields[editor.fieldIndex(QStringLiteral("speed"))].value, QStringLiteral("1.5"));
        QCOMPARE(f.fields[editor.fieldIndex(QStringLiteral("spot"))].value, QStringLiteral("1, 2"));
        QCOMPARE(f.fields[editor.fieldIndex(QStringLiteral("big"))].value, QStringLiteral("5000000000"));
        QVERIFY(!editor.setField(editor.fieldIndex(QStringLiteral("gold")), QStringLiteral("5000000000"), &error));
        QVERIFY(editor.setField(editor.fieldIndex(QStringLiteral("gold")), QStringLiteral("99999"), &error));
        QVERIFY(editor.setField(editor.fieldIndex(QStringLiteral("spot")), QStringLiteral("(3, -4.5)"), &error));
        QVERIFY(!editor.setField(editor.fieldIndex(QStringLiteral("spot")), QStringLiteral("3"), &error));
        QVERIFY(editor.setField(editor.fieldIndex(QStringLiteral("alive")), QStringLiteral("false"), &error));
        // Longer text: the length in front of the whole record grows with it.
        QVERIFY2(editor.setField(editor.fieldIndex(QStringLiteral("name")), QStringLiteral("Gnome King"), &error),
                 qPrintable(error));
        QCOMPARE(editor.data().size(), godot4.size() + 4);
        QCOMPARE(editor.fields().format, mmod::app::SaveFormat::GodotBinary);
        QCOMPARE(editor.fields().fields[editor.fieldIndex(QStringLiteral("name"))].value, QStringLiteral("Gnome King"));
        QCOMPARE(editor.fields().fields[editor.fieldIndex(QStringLiteral("gold"))].value, QStringLiteral("99999"));
        QCOMPARE(editor.fields().fields[editor.fieldIndex(QStringLiteral("spot"))].value, QStringLiteral("3, -4.5"));
        QCOMPARE(editor.fields().fields[editor.fieldIndex(QStringLiteral("alive"))].value, QStringLiteral("false"));
        QCOMPARE(editor.fields().fields[editor.fieldIndex(QStringLiteral("big"))].value, QStringLiteral("5000000000"));
        QVERIFY(editor.save(&error));
        QCOMPARE(readFile(path), editor.data());
    }
    QByteArray v3;
    u32(v3, 18);  // a Godot 3 dictionary
    u32(v3, 1);
    key(v3, "level");
    u32(v3, 2);
    u32(v3, 7);
    QByteArray godot3;
    u32(godot3, static_cast<quint32>(v3.size()));
    godot3 += v3;
    {
        mmod::app::SaveEditor editor;
        editor.setAttribute(Qt::WA_DeleteOnClose, false);
        QVERIFY2(editor.openFile(writeFile(QStringLiteral("cupsave.dat"), godot3), &error), qPrintable(error));
        QCOMPARE(editor.fields().godotVersion, 3);
        QCOMPARE(editor.fields().fields.size(), 1);
        QCOMPARE(editor.fields().fields[0].path, QStringLiteral("level"));
        QCOMPARE(editor.fields().fields[0].value, QStringLiteral("7"));
    }

    // Unreal saves (GVAS). First as Unreal 4.27 writes them: a tag of name, type, size and the
    // type's details in front of each value.
    auto i32 = [](QByteArray& b, qint32 v) { b.append(reinterpret_cast<const char*>(&v), 4); };
    auto fstr = [&i32](QByteArray& b, const QByteArray& s) {
        i32(b, static_cast<qint32>(s.size() + 1));
        b += s;
        b += '\0';
    };
    auto tag = [&](QByteArray& b, const QByteArray& name, const QByteArray& type, qint32 size) {
        fstr(b, name);
        fstr(b, type);
        i32(b, size);
        i32(b, 0);  // array index
    };
    auto gvasHeader = [&](QByteArray& b, qint32 saveVersion, qint32 ue5) {
        b += "GVAS";
        i32(b, saveVersion);
        i32(b, 522);
        if (saveVersion >= 3) i32(b, ue5);
        b += QByteArray(10, '\0');  // engine version
        fstr(b, "++UE+Release");
        i32(b, 3);
        i32(b, 1);  // one custom version
        b += QByteArray(20, '\x11');
        fstr(b, "/Game/SaveSlot.SaveSlot_C");
    };
    QByteArray ue4;
    gvasHeader(ue4, 2, 0);
    tag(ue4, "Gold", "IntProperty", 4);
    ue4 += '\0';
    i32(ue4, 250);
    tag(ue4, "PlayerName", "StrProperty", 9);
    ue4 += '\0';
    fstr(ue4, "Hero");
    tag(ue4, "Alive", "BoolProperty", 0);
    ue4 += '\x01';
    ue4 += '\0';
    tag(ue4, "Speed", "FloatProperty", 4);
    ue4 += '\0';
    const float ue4Speed = 1.5f;
    ue4.append(reinterpret_cast<const char*>(&ue4Speed), 4);
    tag(ue4, "Spot", "StructProperty", 12);
    fstr(ue4, "Vector");
    ue4 += QByteArray(17, '\0');
    const float ue4Spot[3] = {1.f, 2.f, 3.f};
    ue4.append(reinterpret_cast<const char*>(ue4Spot), 12);
    // A list of Blueprint structs, with a tag for them in front: names with Blueprint's suffix.
    QByteArray item;
    tag(item, "Count_2_0123456789ABCDEF0123456789ABCDEF", "IntProperty", 4);
    item += '\0';
    i32(item, 3);
    tag(item, "Label_5_0123456789ABCDEF0123456789ABCDEF", "StrProperty", 8);
    item += '\0';
    fstr(item, "Rod");
    fstr(item, "None");
    QByteArray items;
    i32(items, 2);
    QByteArray itemTag;
    tag(itemTag, "Items", "StructProperty", static_cast<qint32>(item.size() * 2));
    fstr(itemTag, "Item");
    itemTag += QByteArray(17, '\0');
    items += itemTag + item + item;
    tag(ue4, "Items", "ArrayProperty", static_cast<qint32>(items.size()));
    fstr(ue4, "StructProperty");
    ue4 += '\0';
    ue4 += items;
    // A map of text to whole numbers.
    QByteArray stats;
    i32(stats, 0);
    i32(stats, 1);
    fstr(stats, "Kills");
    i32(stats, 5);
    tag(ue4, "Stats", "MapProperty", static_cast<qint32>(stats.size()));
    fstr(ue4, "StrProperty");
    fstr(ue4, "IntProperty");
    ue4 += '\0';
    ue4 += stats;
    fstr(ue4, "None");
    i32(ue4, 0);
    {
        mmod::app::SaveEditor editor;
        editor.setAttribute(Qt::WA_DeleteOnClose, false);
        const QString path = writeFile(QStringLiteral("SaveSlot.sav"), ue4);
        QVERIFY2(editor.openFile(path, &error), qPrintable(error));
        auto value = [&editor](const char* name) {
            const int i = editor.fieldIndex(QLatin1String(name));
            return i < 0 ? QStringLiteral("(missing)") : editor.fields().fields[i].value;
        };
        QCOMPARE(editor.fields().format, mmod::app::SaveFormat::UnrealSave);
        QCOMPARE(editor.fields().fields.size(), 11);
        QCOMPARE(value("Gold"), QStringLiteral("250"));
        QCOMPARE(value("PlayerName"), QStringLiteral("Hero"));
        QCOMPARE(value("Alive"), QStringLiteral("true"));
        QCOMPARE(value("Speed"), QStringLiteral("1.5"));
        QCOMPARE(value("Spot"), QStringLiteral("1, 2, 3"));
        QCOMPARE(value("Items[1].Count"), QStringLiteral("3"));
        QCOMPARE(value("Items[1].Label"), QStringLiteral("Rod"));
        QCOMPARE(value("Stats{Kills}"), QStringLiteral("5"));
        QVERIFY(!editor.setField(editor.fieldIndex(QStringLiteral("Gold")), QStringLiteral("5000000000"), &error));
        QVERIFY(editor.setField(editor.fieldIndex(QStringLiteral("Gold")), QStringLiteral("99999"), &error));
        QVERIFY(editor.setField(editor.fieldIndex(QStringLiteral("Alive")), QStringLiteral("false"), &error));
        QVERIFY(editor.setField(editor.fieldIndex(QStringLiteral("Spot")), QStringLiteral("4, 5, 6.5"), &error));
        // Longer text: the sizes of the list, of the structs' tag and of the text's own tag grow.
        QVERIFY2(editor.setField(editor.fieldIndex(QStringLiteral("Items[1].Label")), QStringLiteral("Golden rod"), &error),
                 qPrintable(error));
        QVERIFY2(editor.setField(editor.fieldIndex(QStringLiteral("PlayerName")), QStringLiteral("Héro"), &error), qPrintable(error));
        QCOMPARE(editor.fields().fields.size(), 11);
        QCOMPARE(value("Gold"), QStringLiteral("99999"));
        QCOMPARE(value("Alive"), QStringLiteral("false"));
        QCOMPARE(value("Spot"), QStringLiteral("4, 5, 6.5"));
        QCOMPARE(value("Items[1].Label"), QStringLiteral("Golden rod"));
        QCOMPARE(value("Items[0].Label"), QStringLiteral("Rod"));
        QCOMPARE(value("PlayerName"), QStringLiteral("Héro"));  // not ASCII: written as UTF-16
        QCOMPARE(value("Stats{Kills}"), QStringLiteral("5"));
        QCOMPARE(editor.data().size(), ue4.size() + 7 + (4 * 2 + 2 - 5));
        QVERIFY(editor.save(&error));
        QCOMPARE(readFile(path), editor.data());
    }

    // Unreal 5.4 and later: the type as a tree of names, the size, then a flags byte (a
    // true/false is one bit of it); vectors hold doubles.
    auto typeName = [&](QByteArray& b, const QByteArray& name, qint32 inner) {
        fstr(b, name);
        i32(b, inner);
    };
    QByteArray ue5;
    gvasHeader(ue5, 3, 1012);
    ue5 += '\0';  // the object's own flags byte
    fstr(ue5, "Gold");
    typeName(ue5, "IntProperty", 0);
    i32(ue5, 4);
    ue5 += '\0';
    i32(ue5, 7);
    fstr(ue5, "Flag");
    typeName(ue5, "BoolProperty", 0);
    i32(ue5, 0);
    ue5 += '\x10';
    fstr(ue5, "Pos");
    typeName(ue5, "StructProperty", 1);
    typeName(ue5, "Vector", 1);
    typeName(ue5, "/Script/CoreUObject", 0);
    i32(ue5, 24);
    ue5 += '\x08';  // kept in the engine's own format, which for a vector is its three numbers
    const double ue5Pos[3] = {1.0, -2.5, 3.0};
    ue5.append(reinterpret_cast<const char*>(ue5Pos), 24);
    QByteArray tags;
    i32(tags, 2);
    fstr(tags, "a");
    fstr(tags, "b");
    fstr(ue5, "Tags");
    typeName(ue5, "ArrayProperty", 1);
    typeName(ue5, "StrProperty", 0);
    i32(ue5, static_cast<qint32>(tags.size()));
    ue5 += '\0';
    ue5 += tags;
    fstr(ue5, "Mode");
    typeName(ue5, "ByteProperty", 1);
    typeName(ue5, "EMode", 1);
    typeName(ue5, "/Script/Game", 0);
    i32(ue5, 16);
    ue5 += '\0';
    fstr(ue5, "EMode::Fast");
    fstr(ue5, "None");
    i32(ue5, 0);
    {
        mmod::app::SaveEditor editor;
        editor.setAttribute(Qt::WA_DeleteOnClose, false);
        QVERIFY2(editor.openFile(writeFile(QStringLiteral("Profile.sav"), ue5), &error), qPrintable(error));
        auto value = [&editor](const char* name) {
            const int i = editor.fieldIndex(QLatin1String(name));
            return i < 0 ? QStringLiteral("(missing)") : editor.fields().fields[i].value;
        };
        QCOMPARE(editor.fields().format, mmod::app::SaveFormat::UnrealSave);
        QCOMPARE(editor.fields().fields.size(), 6);
        QCOMPARE(value("Gold"), QStringLiteral("7"));
        QCOMPARE(value("Flag"), QStringLiteral("true"));
        QCOMPARE(value("Pos"), QStringLiteral("1, -2.5, 3"));
        QVERIFY(editor.setField(editor.fieldIndex(QStringLiteral("Pos")), QStringLiteral("10, 20, 30"), &error));
        QCOMPARE(value("Tags[1]"), QStringLiteral("b"));
        QCOMPARE(value("Mode"), QStringLiteral("EMode::Fast"));
        QVERIFY(editor.setField(editor.fieldIndex(QStringLiteral("Flag")), QStringLiteral("false"), &error));
        QVERIFY(editor.setField(editor.fieldIndex(QStringLiteral("Tags[0]")), QStringLiteral("alpha"), &error));
        QVERIFY(editor.setField(editor.fieldIndex(QStringLiteral("Mode")), QStringLiteral("EMode::Slow"), &error));
        QCOMPARE(value("Flag"), QStringLiteral("false"));
        QCOMPARE(value("Tags[0]"), QStringLiteral("alpha"));
        QCOMPARE(value("Tags[1]"), QStringLiteral("b"));
        QCOMPARE(value("Mode"), QStringLiteral("EMode::Slow"));
        QCOMPARE(value("Gold"), QStringLiteral("7"));
        QCOMPARE(value("Pos"), QStringLiteral("10, 20, 30"));
    }

    // Unreal 4: a list of structs MMOD can't read (shown as one value, its size left alone when
    // text after it grows), then a map from Guid keys to structs (both entries read).
    QByteArray odd;
    gvasHeader(odd, 2, 0);
    QByteArray boxes;
    i32(boxes, 2);
    QByteArray boxTag;
    tag(boxTag, "Boxes", "StructProperty", 32);
    fstr(boxTag, "Box");
    boxTag += QByteArray(17, '\0');
    boxes += boxTag + QByteArray(32, '\x7F');
    tag(odd, "Boxes", "ArrayProperty", static_cast<qint32>(boxes.size()));
    fstr(odd, "StructProperty");
    odd += '\0';
    const qint64 boxesSizeAt = odd.size() - 1 - 15 - 4 - 4 - 4;  // the list's size, in its tag
    odd += boxes;
    QByteArray entry;
    tag(entry, "Level", "IntProperty", 4);
    entry += '\0';
    i32(entry, 4);
    fstr(entry, "None");
    QByteArray map;
    i32(map, 0);
    i32(map, 2);
    map += QByteArray(16, '\x01') + entry + QByteArray(16, '\x02') + entry;
    tag(odd, "Rooms", "MapProperty", static_cast<qint32>(map.size()));
    fstr(odd, "StructProperty");
    fstr(odd, "StructProperty");
    odd += '\0';
    odd += map;
    tag(odd, "Note", "StrProperty", 7);
    odd += '\0';
    fstr(odd, "hi");
    fstr(odd, "None");
    i32(odd, 0);
    {
        mmod::app::SaveEditor editor;
        editor.setAttribute(Qt::WA_DeleteOnClose, false);
        QVERIFY2(editor.openFile(writeFile(QStringLiteral("Odd.sav"), odd), &error), qPrintable(error));
        auto value = [&editor](const char* name) {
            const int i = editor.fieldIndex(QLatin1String(name));
            return i < 0 ? QStringLiteral("(missing)") : editor.fields().fields[i].value;
        };
        QCOMPARE(editor.fields().format, mmod::app::SaveFormat::UnrealSave);
        QVERIFY(!editor.fields().fields[editor.fieldIndex(QStringLiteral("Boxes"))].editable);
        QCOMPARE(value("Rooms{0}.Level"), QStringLiteral("4"));
        QCOMPARE(value("Rooms{1}.Level"), QStringLiteral("4"));
        const int count = static_cast<int>(editor.fields().fields.size());
        QVERIFY2(editor.setField(editor.fieldIndex(QStringLiteral("Note")), QStringLiteral("a longer note"), &error), qPrintable(error));
        QCOMPARE(value("Note"), QStringLiteral("a longer note"));
        QCOMPARE(static_cast<int>(editor.fields().fields.size()), count);
        QCOMPARE(editor.data().mid(boxesSizeAt, 4), odd.mid(boxesSizeAt, 4));
        QCOMPARE(editor.data().size(), odd.size() + 11);
    }

    // A file without structure MMOD knows: the bytes only.
    {
        mmod::app::SaveEditor editor;
        editor.setAttribute(Qt::WA_DeleteOnClose, false);
        QVERIFY(editor.openFile(writeFile(QStringLiteral("packed.bin"), QByteArray("\x01\x02\x00\xFFxyz", 7)), &error));
        QCOMPARE(editor.fields().format, mmod::app::SaveFormat::None);
        QCOMPARE(editor.findChild<QTabWidget*>(QStringLiteral("saveViews"))->currentIndex(), 1);
    }
}

// Tools > Edit Unity PlayerPrefs, on a made-up game's values in a key of the test's own (deleted
// afterwards): Unity's three kinds read and written as Unity does, a backup first, and putting it
// back.
void MainWindowTest::playerPrefs() {
    const QString base = QStringLiteral("Software\\MMOD-Tests-%1").arg(QCoreApplication::applicationPid());
    const QString key = base + QStringLiteral("\\Fake Co\\Fake Game");
    struct Cleanup {
        QString base;
        ~Cleanup() { RegDeleteTreeW(HKEY_CURRENT_USER, reinterpret_cast<const wchar_t*>(base.utf16())); }
    } cleanup{base};
    HKEY h = nullptr;
    QCOMPARE(RegCreateKeyExW(HKEY_CURRENT_USER, reinterpret_cast<const wchar_t*>(key.utf16()), 0, nullptr, 0, KEY_ALL_ACCESS,
                             nullptr, &h, nullptr),
             LONG(ERROR_SUCCESS));
    auto set = [h](const wchar_t* name, DWORD type, const void* data, DWORD size) {
        RegSetValueExW(h, name, 0, type, static_cast<const BYTE*>(data), size);
    };
    const std::int32_t gold = 250;
    const double volume = 0.75;
    set(L"gold_h193410979", REG_DWORD, &gold, 4);
    set(L"volume_h3349735468", REG_DWORD, &volume, 8);  // Unity keeps decimals as 8 bytes in a DWORD
    set(L"name_h2090536006", REG_BINARY, "Gnome", 6);
    set(L"blob_h1", REG_BINARY, "\x01\x02\x03", 3);
    RegCloseKey(h);
    // Something else's key (no _h names) isn't a game.
    const QString other = base + QStringLiteral("\\Other Co\\Tool");
    QCOMPARE(RegCreateKeyExW(HKEY_CURRENT_USER, reinterpret_cast<const wchar_t*>(other.utf16()), 0, nullptr, 0, KEY_ALL_ACCESS,
                             nullptr, &h, nullptr),
             LONG(ERROR_SUCCESS));
    RegSetValueExW(h, L"Setting", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&gold), 4);
    RegCloseKey(h);

    QTemporaryDir backups;
    qputenv("MMOD_PREFS_BACKUP_DIR", backups.path().toUtf8());
    QCOMPARE(mmod::app::player_prefs_games(base), QStringList{QStringLiteral("Fake Co\\Fake Game")});
    mmod::app::PlayerPrefsDialog dialog(nullptr, base);
    dialog.setAttribute(Qt::WA_DeleteOnClose, false);
    using Kind = mmod::app::PlayerPref::Kind;
    QCOMPARE(dialog.prefs().size(), 4);
    const int g = dialog.prefIndex(QStringLiteral("gold"));
    const int v = dialog.prefIndex(QStringLiteral("volume"));
    const int n = dialog.prefIndex(QStringLiteral("name"));
    const int b = dialog.prefIndex(QStringLiteral("blob"));
    QVERIFY(g >= 0 && v >= 0 && n >= 0 && b >= 0);
    QCOMPARE(dialog.prefs()[g].kind, Kind::Whole);
    QCOMPARE(dialog.prefs()[g].value, QStringLiteral("250"));
    QCOMPARE(dialog.prefs()[v].kind, Kind::Number);
    QCOMPARE(dialog.prefs()[v].value, QStringLiteral("0.75"));
    QCOMPARE(dialog.prefs()[n].kind, Kind::Text);
    QCOMPARE(dialog.prefs()[n].value, QStringLiteral("Gnome"));
    QCOMPARE(dialog.prefs()[b].kind, Kind::Bytes);
    QString error;
    QVERIFY(!dialog.setPending(g, QStringLiteral("2.5"), &error));
    QVERIFY(!dialog.setPending(b, QStringLiteral("x"), &error));
    QVERIFY(dialog.setPending(g, QStringLiteral("99999"), &error));
    QVERIFY(dialog.setPending(v, QStringLiteral("0.5"), &error));
    QVERIFY(dialog.setPending(n, QStringLiteral("Gnome King"), &error));
    QVERIFY(dialog.modified());
    dialog.show();
    QTest::qWait(50);
    screenshot(&dialog, QStringLiteral("player-prefs"));
    QVERIFY2(dialog.save(&error), qPrintable(error));
    QVERIFY(!dialog.modified());
    QVERIFY(QFileInfo::exists(dialog.lastBackup()));

    // In the registry as Unity writes them: same kinds and sizes.
    auto raw = [&key](const wchar_t* name, DWORD* type) {
        QByteArray data(64, '\0');
        DWORD size = 64;
        RegGetValueW(HKEY_CURRENT_USER, reinterpret_cast<const wchar_t*>(key.utf16()), name, RRF_RT_ANY | RRF_NOEXPAND, type,
                     data.data(), &size);
        data.resize(size);
        return data;
    };
    DWORD type = 0;
    QByteArray data = raw(L"gold_h193410979", &type);
    QCOMPARE(type, DWORD(REG_DWORD));
    QCOMPARE(data.size(), 4);
    QCOMPARE(*reinterpret_cast<const std::int32_t*>(data.constData()), 99999);
    data = raw(L"volume_h3349735468", &type);
    QCOMPARE(type, DWORD(REG_DWORD));
    QCOMPARE(data.size(), 8);
    QCOMPARE(*reinterpret_cast<const double*>(data.constData()), 0.5);
    data = raw(L"name_h2090536006", &type);
    QCOMPARE(type, DWORD(REG_BINARY));
    QCOMPARE(data, QByteArray("Gnome King", 11));
    QCOMPARE(dialog.prefs()[dialog.prefIndex(QStringLiteral("name"))].value, QStringLiteral("Gnome King"));

    // Putting the backup back.
    QCOMPARE(mmod::app::restore_player_prefs_backup(key, dialog.lastBackup(), &error), 4);
    QCOMPARE(*reinterpret_cast<const std::int32_t*>(raw(L"gold_h193410979", &type).constData()), 250);
    QCOMPARE(raw(L"name_h2090536006", &type), QByteArray("Gnome", 6));
    QCOMPARE(raw(L"volume_h3349735468", &type).size(), 8);
    QVERIFY(mmod::app::restore_player_prefs_backup(base + QStringLiteral("\\Other Co\\Tool"), dialog.lastBackup(), &error) < 0);
    qunsetenv("MMOD_PREFS_BACKUP_DIR");
}

// Tools > Edit a save file: find a value, narrow after the "game" saves again, change it, save
// (with a backup of the original), and compare two saves.
void MainWindowTest::saveEditor() {
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("slot1.sav"));
    QByteArray bytes(256, '\0');
    auto put = [&bytes](int at, std::int32_t v) { std::memcpy(bytes.data() + at, &v, 4); };
    put(0x40, 250);  // gold
    put(0x90, 250);  // something else that happens to be 250
    auto write = [&] {
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(bytes);
    };
    write();

    mmod::app::SaveEditor editor;
    editor.setAttribute(Qt::WA_DeleteOnClose, false);
    QString error;
    QVERIFY2(editor.openFile(path, &error), qPrintable(error));
    QCOMPARE(editor.find(QStringLiteral("250"), mmod::ValueType::Int32, false, &error), 2);
    // The game saves again with 300 gold: narrowing keeps only the gold.
    put(0x40, 300);
    write();
    QCOMPARE(editor.find(QStringLiteral("300"), mmod::ValueType::Int32, true, &error), 1);
    QCOMPARE(editor.results().front(), qint64(0x40));
    editor.show();
    screenshot(&editor, QStringLiteral("save-editor"));

    QVERIFY(editor.setValue(0x40, mmod::ValueType::Int32, QStringLiteral("99999"), &error));
    QVERIFY(editor.modified());
    QVERIFY2(editor.save(&error), qPrintable(error));
    QVERIFY(!editor.modified());
    QFile saved(path);
    QVERIFY(saved.open(QIODevice::ReadOnly));
    const QByteArray now = saved.readAll();
    std::int32_t gold = 0;
    std::memcpy(&gold, now.constData() + 0x40, 4);
    QCOMPARE(gold, 99999);
    // The backup is the file as it was before MMOD first wrote it.
    QFile backup(editor.backupPath());
    QVERIFY(backup.open(QIODevice::ReadOnly));
    const QByteArray original = backup.readAll();
    std::memcpy(&gold, original.constData() + 0x40, 4);
    QCOMPARE(gold, 300);

    QCOMPARE(editor.compareWith(editor.backupPath(), &error), 1);
    QCOMPARE(editor.results().front(), qint64(0x40));
    // Shown as numbers: this save's value and the other save's.
    auto* results = editor.findChild<QTableWidget*>(QStringLiteral("saveResultsTable"));
    QVERIFY(!results->isColumnHidden(2));
    QCOMPARE(results->item(0, 1)->text(), QStringLiteral("99999"));
    QCOMPARE(results->item(0, 2)->text(), QStringLiteral("300"));
    QVERIFY(results->horizontalHeaderItem(2)->text().contains(QFileInfo(editor.backupPath()).fileName()));
    // Another type picked: read again as that type.
    auto* type = editor.findChild<QComboBox*>(QStringLiteral("saveTypeCombo"));
    type->setCurrentIndex(type->findData(static_cast<int>(mmod::ValueType::Int16)));
    QCOMPARE(results->item(0, 2)->text(), QStringLiteral("300"));
    type->setCurrentIndex(type->findData(static_cast<int>(mmod::ValueType::Int32)));
    // Find change: the place that went from 300 (the other save) to 99999 (this one); the other 250
    // didn't change, so it isn't found.
    QCOMPARE(editor.findChange(QStringLiteral("300"), QStringLiteral("99999"), mmod::ValueType::Int32, &error), 1);
    QCOMPARE(editor.results().front(), qint64(0x40));
    QCOMPARE(editor.findChange(QStringLiteral("250"), QStringLiteral("250"), mmod::ValueType::Int32, &error), 1);
    QCOMPARE(editor.results().front(), qint64(0x90));
    QCOMPARE(editor.findChange(QStringLiteral("1"), QStringLiteral("2"), mmod::ValueType::Int32, &error), 0);
    QVERIFY(editor.setValue(0xFF, mmod::ValueType::Int32, QStringLiteral("1"), &error) == false);  // past the end
    // Before comparing, Find change says what to do first.
    mmod::app::SaveEditor fresh;
    fresh.setAttribute(Qt::WA_DeleteOnClose, false);
    QVERIFY(fresh.openFile(path, &error));
    QCOMPARE(fresh.findChange(QStringLiteral("300"), QStringLiteral("99999"), mmod::ValueType::Int32, &error), -1);
    QVERIFY(error.contains(QStringLiteral("Compare with")));
}

// Address list > Copy to share / Paste entries: entries go through text (a readable list and one
// mmod:v1: line) and come back the same, never frozen.
void MainWindowTest::shareEntries() {
    using mmod::app::AddressEntry;
    mmod::app::AddressListModel from;
    AddressEntry health;
    health.description = QStringLiteral("Health");
    health.module = QStringLiteral("Game-Win64-Shipping.exe");
    health.offset = 0x7F3E2A0;
    health.offsets = {0x1D8, 0x38};
    health.type = mmod::ValueType::Float;
    health.length = 4;
    health.signature = QStringLiteral("48 8B 05 ** ** ** ** | 48 85 C0");
    health.frozen = true;
    const float v = 100.f;
    health.frozenBytes = QByteArray(reinterpret_cast<const char*>(&v), 4);
    from.addEntry(health);
    AddressEntry name;
    name.description = QStringLiteral("Name");
    name.offset = 0x1F2A3B4C;
    name.type = mmod::ValueType::Text;
    name.length = 16;
    from.addEntry(name);

    const QString text = from.shareText({0, 1});
    QVERIFY(text.contains(QStringLiteral("# Health: Game-Win64-Shipping.exe+")));
    QVERIFY(text.contains(QStringLiteral("mmod:v1:")));

    mmod::app::AddressListModel to;
    QString error;
    // Pasted from a forum post: other text around it is fine.
    QCOMPARE(to.pasteShared(QStringLiteral("Here's my table:\n") + text + QStringLiteral("\nhave fun"), &error), 2);
    QCOMPARE(to.rowCount(), 2);
    QCOMPARE(to.entry(0).description, QStringLiteral("Health"));
    QCOMPARE(mmod::app::addressText(to.entry(0)), mmod::app::addressText(health));
    QCOMPARE(to.entry(0).signature, health.signature);
    QCOMPARE(to.entry(0).type, mmod::ValueType::Float);
    QVERIFY(!to.entry(0).frozen);  // pasting never changes the game
    QCOMPARE(to.entry(1).length, 16);

    QCOMPARE(to.pasteShared(QStringLiteral("just some text"), &error), -1);
    QVERIFY(error.contains(QStringLiteral("mmod:v1:")));
    QCOMPARE(to.pasteShared(QStringLiteral("mmod:v1:@@@"), &error), -1);
    QCOMPARE(to.rowCount(), 2);
}

// The Teleport window: saving spots (kept per game), going there and moving by an amount, on a
// stand-in for the game's player.
void MainWindowTest::teleportWindow() {
    QSettings().remove(QStringLiteral("teleport/TestGame.exe"));
    mmod::unreal::Position where{1, 2, 3};
    QString level = QStringLiteral("Map_A");
    auto mover = [&where, &level] {
        mmod::app::TeleportDialog::Mover m;
        m.what = QStringLiteral("the player");
        m.gameKey = QStringLiteral("TestGame.exe");
        m.get = [&where](QString*) -> std::optional<mmod::unreal::Position> { return where; };
        m.set = [&where](const mmod::unreal::Position& to, QString*) {
            where = to;
            return true;
        };
        m.level = [&level] { return level; };
        return m;
    };
    {
        mmod::app::TeleportDialog dialog(mover());
        dialog.setAttribute(Qt::WA_DeleteOnClose, false);
        QVERIFY(dialog.findChild<QLabel*>(QStringLiteral("teleportNow"))->text().contains(QStringLiteral("1.0, 2.0, 3.0")));
        QString error;
        QVERIFY(dialog.saveHere(QStringLiteral("Start"), &error));
        QVERIFY(dialog.moveBy(0, 0, 500, &error));
        QCOMPARE(where.z, 503.0);
        QVERIFY(dialog.saveHere(QStringLiteral("Up high"), &error));
        QVERIFY(dialog.goTo(0, &error));
        QCOMPARE(where.z, 3.0);
        QVERIFY(!dialog.goTo(7, &error));
    }
    // The spots are kept for the next time (for this game).
    mmod::app::TeleportDialog again(mover());
    again.setAttribute(Qt::WA_DeleteOnClose, false);
    QCOMPARE(again.spotCount(), 2);
    QString error;
    QVERIFY(again.goTo(1, &error));
    QCOMPARE(where.z, 503.0);
    // In another level the spot's coordinates mean nothing: refused.
    level = QStringLiteral("Map_B");
    QVERIFY(!again.goTo(0, &error));
    QVERIFY(error.contains(QStringLiteral("Map_A")));
    QCOMPARE(where.z, 503.0);
    QSettings().remove(QStringLiteral("teleport/TestGame.exe"));
}

// Unreal tab > Map…: actors drawn from above, the player followed, and double-click goes onto the
// ground there (or at the player's height with Shift), on stand-ins for the game.
void MainWindowTest::overheadMap() {
    mmod::unreal::Position player{0, 0, 500};
    std::vector<std::pair<double, double>> traced;
    mmod::app::MapDialog::Hooks hooks;
    hooks.actors = [] {
        std::vector<mmod::unreal::MapActor> actors;
        actors.push_back({1, {1000, 1000, 100}, "BP_Door_C_1", "BP_Door_C"});
        actors.push_back({2, {-2000, 500, 0}, "Rock_3", "StaticMeshActor"});
        actors.push_back({3, {2500, -1500, 900}, "BP_Chest_C_2", "BP_Chest_C"});
        return actors;
    };
    hooks.player = [&player]() -> std::optional<mmod::unreal::Position> { return player; };
    // Two surfaces where x < 5000: a roof at 1000 over a floor at 40.
    hooks.ground = [&traced](double x, double y, double fromZ, double toZ, QString* why) -> std::optional<double> {
        traced.emplace_back(fromZ, toZ);
        (void)y;
        if (x < 5000 && fromZ >= 1000 && toZ <= 1000) return 1000.0;
        if (x < 5000 && fromZ >= 40 && toZ <= 40) return 40.0;
        *why = QStringLiteral("Nothing solid below that spot.");
        return std::nullopt;
    };
    hooks.teleport = [&player](const mmod::unreal::Position& to, QString*) {
        player = to;
        return true;
    };
    std::optional<mmod::unreal::Position> camera;
    int cameraOffs = 0;
    std::vector<QPointF> picks;
    int cameraMoves = 0;
    std::atomic<int> frames{0};
    std::atomic<bool> lastEffects{true};
    hooks.cameraOn = [&camera, &cameraMoves](const mmod::unreal::Position& at, QSize, QString*) {
        camera = at;
        ++cameraMoves;
        return true;
    };
    hooks.cameraOff = [&cameraOffs] { ++cameraOffs; };
    hooks.pick = [&picks](double u, double v, double, const mmod::unreal::Position&, QString*)
        -> std::optional<mmod::unreal::Position> {
        picks.emplace_back(u, v);
        return mmod::unreal::Position{u * 8000 - 2000, v * 1000, 70};
    };
    hooks.frame = [&frames, &lastEffects, &camera](mmod::app::MapDialog::Look look) {
        ++frames;
        lastEffects = look.effects;
        QImage image(320, 180, QImage::Format_RGB32);
        image.fill(look.effects ? QColor(60, 90, 50) : QColor(90, 120, 80));
        return mmod::app::MapDialog::Picture{image, camera};  // from where the camera was
    };
    hooks.pins = [] { return std::vector<mmod::app::MapPin>{{QStringLiteral("Camp"), {-500, -500, 333}}}; };
    mmod::app::MapDialog dialog(hooks);
    dialog.setAttribute(Qt::WA_DeleteOnClose, false);
    dialog.show();
    QTRY_COMPARE(dialog.view()->actors().size(), std::size_t(3));
    // Fitted: every actor is inside the view.
    auto* view = dialog.view();
    for (const auto& a : view->actors()) {
        const QPointF w = view->toWidget(a.at.x, a.at.y);
        QVERIFY(view->rect().contains(w.toPoint()));
    }
    // Widget and world points map back and forth.
    const QPointF w = view->toWidget(1234, -567);
    const QPointF back = view->toWorld(w);
    QVERIFY(std::abs(back.x() - 1234) < 1e-6 && std::abs(back.y() + 567) < 1e-6);
    // Highlighting by name or class.
    dialog.findChild<QLineEdit*>(QStringLiteral("mapFind"))->setText(QStringLiteral("chest"));
    QCOMPARE(view->highlighted(), 1);
    QVERIFY(dialog.findChild<QLabel*>(QStringLiteral("mapStatus"))->text().contains(QStringLiteral("1 match")));
    // Double-click on the map: onto the ground there. The player (at 500) is under the roof, so the
    // floor at their level is meant, traced from just above them.
    QTest::mouseDClick(view, Qt::LeftButton, Qt::NoModifier, view->toWidget(2000, -1000).toPoint());
    QVERIFY(std::abs(player.x - 2000) < 20 && std::abs(player.y + 1000) < 20);
    QCOMPARE(player.z, 160.0);  // floor 40 + standing height
    QVERIFY(!traced.empty());
    QCOMPARE(traced.back().first, 500.0 + 150);
    // On the roof (nothing above), a double-click lands on the top surface there.
    player.z = 1120;
    QString why;
    QVERIFY(dialog.goTo(1500, 0, false, &why));
    QCOMPARE(player.z, 1120.0);
    QCOMPARE(traced.back().first, 1120.0 + 5000);
    // Shift keeps the height.
    QString error;
    QVERIFY(dialog.goTo(-2000, 500, true, &error));
    QCOMPARE(player.z, 1120.0);
    QCOMPARE(player.x, -2000.0);
    // No ground: nothing moves and it says why.
    QVERIFY(!dialog.goTo(9000, 0, false, &error));
    QVERIFY(error.contains(QStringLiteral("Nothing solid")));
    QCOMPARE(player.x, -2000.0);
    // Nearby: nearest first; double-click goes next to it (toward the player), onto the ground.
    auto* nearby = dialog.findChild<QListWidget*>(QStringLiteral("mapNearby"));
    QTRY_VERIFY(nearby->count() == 1);  // the Highlight box ("chest") narrows it
    dialog.findChild<QLineEdit*>(QStringLiteral("mapFind"))->clear();
    QTRY_VERIFY(nearby->count() == 3);
    QVERIFY(nearby->item(0)->text().startsWith(QStringLiteral("Rock_3")));  // -2000,500: nearest to -2000,500
    emit nearby->itemDoubleClicked(nearby->item(1));
    QVERIFY(std::abs(player.x - 1000) < 200 && std::abs(player.y - 1000) < 200);  // next to BP_Door_C_1
    QVERIFY(std::abs(player.x - 1000) + std::abs(player.y - 1000) > 50);         // not on it
    // A saved spot: a pin; double-click on it goes there exactly.
    QTest::mouseDClick(view, Qt::LeftButton, Qt::NoModifier, view->toWidget(-500, -500).toPoint());
    QCOMPARE(player.z, 333.0);
    QCOMPARE(player.x, -500.0);
    // The trail: where the player has been.
    QVERIFY(dialog.findChild<QCheckBox*>(QStringLiteral("mapTrail"))->isChecked());
    // The player marker follows.
    player = {300, 300, 160};
    QTRY_VERIFY(view->rect().contains(view->toWidget(300, 300).toPoint()));
    // Zoom buttons.
    const QPointF a = view->toWidget(0, 0), b = view->toWidget(1000, 0);
    dialog.findChild<QPushButton*>(QStringLiteral("mapZoomIn"))->click();
    QVERIFY(view->toWidget(1000, 0).x() - view->toWidget(0, 0).x() > (b.x() - a.x()) * 1.4);
    dialog.findChild<QPushButton*>(QStringLiteral("mapZoomOut"))->click();
    QVERIFY(std::abs((view->toWidget(1000, 0).x() - view->toWidget(0, 0).x()) - (b.x() - a.x())) < 0.01);
    // Game view: a camera above the player and the game's picture (here, a made-up one). The camera
    // goes 25 m above the player; double-click goes onto what's at that point of the picture; the
    // wheel and +/- raise and lower the camera; off puts the player's view back.
    dialog.findChild<QPushButton*>(QStringLiteral("mapGameViewButton"))->click();
    QVERIFY(dialog.gameViewOn());
    QVERIFY(camera && camera->z == player.z + 2500 && camera->x == player.x);
    QTRY_VERIFY(!dialog.gameView()->frame().isNull());
    screenshot(&dialog, QStringLiteral("map-game-view"));
    const QRectF picture = dialog.gameView()->pictureRect();
    QTest::mouseDClick(dialog.gameView(), Qt::LeftButton, Qt::NoModifier,
                       QPoint(int(picture.left() + picture.width() * 0.75), int(picture.top() + picture.height() * 0.5)));
    QCOMPARE(picks.size(), std::size_t(1));
    QVERIFY(std::abs(picks[0].x() - 0.75) < 0.01 && std::abs(picks[0].y() - 0.5) < 0.01);
    QVERIFY(std::abs(player.x - 4000) < 30);  // the fake picture: x = 4000 at three quarters across
    QCOMPARE(player.z, 70.0 + 120);
    dialog.setFollow(false);  // (it would move the camera to the player too)
    // Zoom: the picture scales at once and the camera follows straight after (two clicks: a move or
    // two, not one per step of the wheel).
    const double before = camera->z;
    int moves = cameraMoves;
    dialog.findChild<QPushButton*>(QStringLiteral("mapZoomIn"))->click();
    dialog.findChild<QPushButton*>(QStringLiteral("mapZoomIn"))->click();
    QVERIFY(dialog.gameView()->previewZoom() > 2.2);
    QTRY_VERIFY(camera->z < before);  // lower: closer
    QVERIFY(cameraMoves - moves <= 2);
    QTRY_COMPARE(dialog.gameView()->previewZoom(), 1.0);  // the new picture replaces the preview
    // Drag: the picture follows the mouse at once and the camera goes along while dragging.
    const double cameraX = camera->x;
    auto* gv = dialog.gameView();
    const QPoint from = gv->rect().center();
    QTest::mousePress(gv, Qt::LeftButton, Qt::NoModifier, from);
    for (int step = 1; step <= 5; ++step) {
        QMouseEvent move(QEvent::MouseMove, QPointF(from + QPoint(step * 20, 0)), gv->mapToGlobal(QPointF(from + QPoint(step * 20, 0))),
                         Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(gv, &move);
    }
    QVERIFY2(std::abs(gv->previewShift().x() - 100.0) < 1 || camera->x < cameraX,
             qPrintable(QString::number(gv->previewShift().x())));
    QTRY_VERIFY(camera->x < cameraX);  // dragged right: the camera went left
    QTest::mouseRelease(gv, Qt::LeftButton, Qt::NoModifier, from + QPoint(100, 0));
    QTRY_COMPARE(gv->previewShift(), QPointF());  // a picture from there replaces the preview
    QVERIFY(!dialog.following());  // dragging looks elsewhere: the camera stops following
    // Effects off: the raw map.
    QVERIFY(dialog.findChild<QCheckBox*>(QStringLiteral("mapEffects"))->isVisible());
    dialog.findChild<QCheckBox*>(QStringLiteral("mapEffects"))->setChecked(false);
    QTRY_VERIFY(!lastEffects);
    // Follow: the camera goes over the player as they move, and the picture shown slides along at
    // once (until the next one comes).
    dialog.setFollow(true);
    QTRY_VERIFY(std::abs(camera->x - player.x) < 1);
    QTRY_COMPARE(dialog.gameView()->previewShift(), QPointF());
    player.x += 1000;
    QTRY_VERIFY(std::abs(camera->x - player.x) < 1);
    // Otherwise a new picture about once a second, not more.
    const int count = frames;
    QTest::qWait(1500);
    QVERIFY2(frames - count <= 3, qPrintable(QString::number(frames - count)));
    dialog.findChild<QPushButton*>(QStringLiteral("mapGameViewButton"))->click();
    QVERIFY(!dialog.gameViewOn());
    QCOMPARE(cameraOffs, 1);
    QCOMPARE(dialog.view()->isVisible(), true);
    // Closing the window with the game view on puts the view back too.
    QVERIFY(dialog.setGameView(true));
    dialog.close();
    QCOMPARE(cameraOffs, 2);
}

// Scanner tab > Value type: All number types: the number is found however it's stored (here a
// 4-byte number and a double, in this test's own memory), each row with its type; next scans
// narrow every type together, and rows go to the address list with their own type.
// Scanner tab > Find a value…: the number typed, changed in the "game" (this test's memory), typed
// again, until a few places are left; then added to the address list.
void MainWindowTest::findValueGuide() {
    auto health = std::make_unique<std::int32_t>(81'234'567);
    auto process = mmod::Process::open(static_cast<std::uint32_t>(QCoreApplication::applicationPid()));
    mmod::app::ScanPanel panel;
    panel.setProcess(&process);
    panel.show();
    QList<quint64> added;
    connect(&panel, &mmod::app::ScanPanel::addToAddressList, this,
            [&added](const QList<quint64>& addresses, mmod::ValueType, int) { added += addresses; });
    auto* guide = panel.openGuide();
    QVERIFY(guide);
    auto* step = guide->findChild<QLabel*>(QStringLiteral("guideStep"));
    guide->findChild<QLineEdit*>(QStringLiteral("guideName"))->setText(QStringLiteral("Health"));
    guide->findChild<QLineEdit*>(QStringLiteral("guideNumber"))->setText(QStringLiteral("81234567"));
    guide->findChild<QPushButton*>(QStringLiteral("guideGo"))->click();
    QTRY_VERIFY_WITH_TIMEOUT(step->text().contains(QStringLiteral("places have that number")) ||
                                 step->text().contains(QStringLiteral("Found it")),
                             30000);
    // It changes in the game; the new number is typed until it's found.
    for (int round = 0; round < 4 && !step->text().contains(QStringLiteral("Found it")); ++round) {
        *health -= 17;
        guide->findChild<QLineEdit*>(QStringLiteral("guideNumber"))->setText(QString::number(*health));
        guide->findChild<QPushButton*>(QStringLiteral("guideGo"))->click();
        QTRY_VERIFY_WITH_TIMEOUT(!step->text().contains(QStringLiteral("Searching")), 30000);
    }
    QVERIFY2(step->text().contains(QStringLiteral("Found it")), qPrintable(step->text()));
    guide->findChild<QPushButton*>(QStringLiteral("guideAdd"))->click();
    QVERIFY(added.contains(reinterpret_cast<quintptr>(health.get())));
    guide->close();
}

void MainWindowTest::allTypesScan() {
    struct Values {
        std::int32_t asInt = 73'519'864;
        std::int32_t pad = 0;
        double asDouble = 73'519'864.0;
    };
    auto values = std::make_unique<Values>();
    auto process = mmod::Process::open(static_cast<std::uint32_t>(QCoreApplication::applicationPid()));
    mmod::app::ScanPanel panel;
    panel.setProcess(&process);
    panel.show();
    auto* type = panel.findChild<QComboBox*>(QStringLiteral("valueTypeCombo"));
    const int all = type->findData(mmod::app::ScanPanel::kAllTypes);
    QVERIFY(all >= 0);
    type->setCurrentIndex(all);
    panel.findChild<QLineEdit*>(QStringLiteral("scanValueEdit"))->setText(QStringLiteral("73519864"));
    panel.findChild<QPushButton*>(QStringLiteral("firstScanButton"))->click();
    auto* results = panel.findChild<QTableWidget*>(QStringLiteral("scanResultsTable"));
    // The row for an address read as a type (the int is also an 8-byte number: the zeros follow it).
    auto rowFor = [&](const void* p, const QString& type = QString()) {
        for (int r = 0; r < results->rowCount(); ++r) {
            if (results->item(r, 0) && results->item(r, 0)->data(Qt::UserRole + 1).toULongLong() == reinterpret_cast<quintptr>(p) &&
                results->item(r, 0)->text().contains(type)) {
                return r;
            }
        }
        return -1;
    };
    QTRY_VERIFY_WITH_TIMEOUT(rowFor(&values->asInt, QStringLiteral("(4 Bytes)")) >= 0 && rowFor(&values->asDouble, QStringLiteral("(Double)")) >= 0, 30000);
    QVERIFY(results->item(rowFor(&values->asInt, QStringLiteral("(4 Bytes)")), 0)->text().contains(QStringLiteral("(4 Bytes)")));
    QVERIFY(results->item(rowFor(&values->asDouble, QStringLiteral("(Double)")), 0)->text().contains(QStringLiteral("(Double)")));

    // Next scan: both changed the same way are kept.
    values->asInt = 73'519'000;
    values->asDouble = 73'519'000.0;
    auto* scanType = panel.findChild<QComboBox*>(QStringLiteral("scanTypeCombo"));
    scanType->setCurrentIndex(scanType->findData(static_cast<int>(mmod::ScanType::Decreased)));
    panel.findChild<QPushButton*>(QStringLiteral("nextScanButton"))->click();
    // (Waited for, not checked once: under load the button can still be enabled before the scan has
    // started, with the results not shown yet.)
    QTRY_VERIFY_WITH_TIMEOUT(panel.findChild<QPushButton*>(QStringLiteral("nextScanButton"))->isEnabled() &&
                                 rowFor(&values->asInt, QStringLiteral("(4 Bytes)")) >= 0 &&
                                 rowFor(&values->asDouble, QStringLiteral("(Double)")) >= 0,
                             30000);

    // Added to the address list with their own types.
    QList<QPair<int, int>> added;  // type, length
    connect(&panel, &mmod::app::ScanPanel::addToAddressList, this,
            [&added](const QList<quint64>&, mmod::ValueType t, int length) { added.append({static_cast<int>(t), length}); });
    results->clearSelection();
    results->setSelectionMode(QAbstractItemView::MultiSelection);
    results->selectRow(rowFor(&values->asInt, QStringLiteral("(4 Bytes)")));
    results->selectRow(rowFor(&values->asDouble, QStringLiteral("(Double)")));
    panel.findChild<QPushButton*>(QStringLiteral("addToListButton"))->click();
    QCOMPARE(added.size(), 2);
    QVERIFY(added.contains(qMakePair(static_cast<int>(mmod::ValueType::Int32), 4)));
    QVERIFY(added.contains(qMakePair(static_cast<int>(mmod::ValueType::Double), 8)));
}

// Tools > Save backups: a watched save folder is copied when it changes (after it goes quiet), not
// when it doesn't, and a copy can be put back (after the folder as it is is copied too).
// Tools > Dump game files: a Unity Mono game's C# code dumped from the dialog.
void MainWindowTest::dumpGameFiles() {
    QTemporaryDir dir;
    const QString game = dir.filePath(QStringLiteral("Game"));
    QVERIFY(QDir().mkpath(game + QStringLiteral("/Fake_Data/Managed")));
    QVERIFY(QFile::copy(QCoreApplication::applicationDirPath() + QStringLiteral("/fake_mono/Assembly-CSharp.dll"),
                        game + QStringLiteral("/Fake_Data/Managed/Assembly-CSharp.dll")));
    QSettings().remove(QStringLiteral("dump"));
    auto* dialog = new mmod::app::DumpDialog(game);
    dialog->show();
    auto* output = dialog->findChild<QLineEdit*>(QStringLiteral("dumpOutputFolder"));
    QVERIFY(output->text().endsWith(QStringLiteral("Game")));  // named after the game's folder
    output->setText(dir.filePath(QStringLiteral("Out")));
    for (const QString& kind : {"textures", "models", "audio", "text", "other"}) {
        dialog->findChild<QCheckBox*>(QStringLiteral("dumpKind_") + kind)->setChecked(false);
    }
    auto* start = dialog->findChild<QPushButton*>(QStringLiteral("dumpStart"));
    auto* open = dialog->findChild<QPushButton*>(QStringLiteral("dumpOpenFolder"));
    auto* status = dialog->findChild<QLabel*>(QStringLiteral("dumpStatus"));
    auto* log = dialog->findChild<QPlainTextEdit*>(QStringLiteral("dumpLog"));
    start->click();
    QCOMPARE(start->text(), QStringLiteral("Stop"));
    QTRY_VERIFY_WITH_TIMEOUT(open->isEnabled(), 60000);
    QVERIFY2(status->text().contains(QStringLiteral("files written")), qPrintable(status->text() + log->toPlainText()));
    QVERIFY(log->toPlainText().contains(QStringLiteral("Unity (Mono)")));
    QCOMPARE(start->text(), QStringLiteral("Dump"));
    QVERIFY(QFileInfo::exists(dir.filePath(QStringLiteral("Out/Scripts/Assembly-CSharp/Game/PlayerStats.cs"))));
    screenshot(dialog, QStringLiteral("dump-dialog"));
    dialog->close();
    QSettings().remove(QStringLiteral("dump"));
}

// Tools > Put edited files back into a game: a copy of the fake Godot game, dumped, one file edited;
// the dialog lists it, puts it back, and undo puts the game's own pack back.
// Tools > Mods: a mod added from a folder and switched on and off with its tick; a change cut short
// (MMOD closed while copying) is undone the next time the game's mods are opened.
void MainWindowTest::modsDialog() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    qputenv("MMOD_MODS_DIR", dir.filePath("Library").toUtf8());
    auto read = [](const QString& path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    auto write = [](const QString& path, const QByteArray& bytes) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(bytes) == bytes.size();
    };
    const QString game = dir.filePath("Game");
    QVERIFY(write(game + "/game.exe", "MZ"));
    QVERIFY(write(game + "/Content/data.txt", "original"));
    QVERIFY(write(dir.filePath("Brighter/data.txt"), "modded"));
    QVERIFY(write(dir.filePath("Brighter/extra/added.txt"), "added"));

    auto* dialog = new mmod::app::ModsDialog(game);
    dialog->show();
    auto* list = dialog->findChild<QTreeWidget*>(QStringLiteral("modsList"));
    auto* status = dialog->findChild<QLabel*>(QStringLiteral("modsStatus"));
    QVERIFY(list && status);
    QCOMPARE(list->topLevelItemCount(), 0);
    QString error;
    QVERIFY2(dialog->addFrom(dir.filePath("Brighter"), {}, QStringLiteral("Content"), &error), qPrintable(error));
    QCOMPARE(list->topLevelItemCount(), 1);
    auto* item = list->topLevelItem(0);
    QCOMPARE(item->text(1), QStringLiteral("Brighter"));
    QCOMPARE(item->text(3), QStringLiteral("2"));
    QCOMPARE(item->checkState(0), Qt::Unchecked);

    item->setCheckState(0, Qt::Checked);
    QVERIFY2(status->text().contains(QStringLiteral("is on")), qPrintable(status->text()));
    QCOMPARE(read(game + "/Content/data.txt"), QByteArray("modded"));
    QCOMPARE(read(game + "/Content/extra/added.txt"), QByteArray("added"));
    list->topLevelItem(0)->setCheckState(0, Qt::Unchecked);
    QVERIFY2(status->text().contains(QStringLiteral("is off")), qPrintable(status->text()));
    QCOMPARE(read(game + "/Content/data.txt"), QByteArray("original"));
    QVERIFY(!QFileInfo::exists(game + "/Content/extra"));

    // On again, then made to look cut short: the state says it was still being switched on.
    list->topLevelItem(0)->setCheckState(0, Qt::Checked);
    QCOMPARE(read(game + "/Content/data.txt"), QByteArray("modded"));
    const QString statePath = QDir(dialog->library()->folder()).filePath(QStringLiteral("state.json"));
    QJsonObject state = QJsonDocument::fromJson(read(statePath)).object();
    QJsonArray mods = state.value("mods").toArray();
    QJsonObject mod = mods[0].toObject();
    mod.insert("enabled", false);
    mods[0] = mod;
    state.insert("mods", mods);
    QJsonArray files = state.value("files").toArray();
    for (int i = 0; i < files.size(); ++i) {
        QJsonObject f = files[i].toObject();
        f.insert("pending", true);
        files[i] = f;
    }
    state.insert("files", files);
    QVERIFY(write(statePath, QJsonDocument(state).toJson()));
    dialog->close();

    auto* again = new mmod::app::ModsDialog(game);
    again->show();
    auto* status2 = again->findChild<QLabel*>(QStringLiteral("modsStatus"));
    QVERIFY2(status2->text().contains(QStringLiteral("cut short")), qPrintable(status2->text()));
    QCOMPARE(read(game + "/Content/data.txt"), QByteArray("original"));
    QVERIFY(!QFileInfo::exists(game + "/Content/extra"));
    QCOMPARE(again->findChild<QTreeWidget*>(QStringLiteral("modsList"))->topLevelItem(0)->checkState(0), Qt::Unchecked);
    again->close();
    qunsetenv("MMOD_MODS_DIR");
}

void MainWindowTest::putBackFiles() {
    QTemporaryDir dir;
    QTemporaryDir backups;
    qputenv("MMOD_GAME_BACKUP_DIR", backups.path().toUtf8());
    const QString game = dir.filePath(QStringLiteral("Game"));
    QVERIFY(QDir().mkpath(game));
    const QString pack = game + QStringLiteral("/Fake.pck");
    QVERIFY(QFile::copy(QCoreApplication::applicationDirPath() + QStringLiteral("/fake_godot/Fake.pck"), pack));
    auto read = [](const QString& path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    const QByteArray original = read(pack);
    mmod::app::DumpRequest request;
    request.game = game;
    request.output = dir.filePath(QStringLiteral("Dump"));
    request.kinds = QStringList{QStringLiteral("text"), QStringLiteral("audio")};
    const auto dumped = mmod::app::dumpGame(request);
    QVERIFY2(dumped.ok, qPrintable(dumped.text()));
    {
        QFile items(request.output + QStringLiteral("/Text/data/items.json"));
        QVERIFY(items.open(QIODevice::WriteOnly | QIODevice::Truncate));
        items.write("{\"sword\": 99}");
        QFile shot(request.output + QStringLiteral("/Audio/sounds/shot.wav"));
        QVERIFY(shot.open(QIODevice::Append));
        shot.write("xx");
    }

    QSettings().remove(QStringLiteral("putBack"));
    auto* dialog = new mmod::app::PutBackDialog;
    dialog->show();
    auto* folder = dialog->findChild<QLineEdit*>(QStringLiteral("putBackFolder"));
    auto* gameLabel = dialog->findChild<QLabel*>(QStringLiteral("putBackGame"));
    auto* list = dialog->findChild<QListWidget*>(QStringLiteral("putBackList"));
    auto* status = dialog->findChild<QLabel*>(QStringLiteral("putBackStatus"));
    auto* check = dialog->findChild<QPushButton*>(QStringLiteral("putBackCheck"));
    auto* apply = dialog->findChild<QPushButton*>(QStringLiteral("putBackApply"));
    auto* restore = dialog->findChild<QPushButton*>(QStringLiteral("putBackRestore"));
    QVERIFY(folder && gameLabel && list && status && check && apply && restore);
    QVERIFY(!check->isEnabled() && !apply->isEnabled());
    folder->setText(QDir::toNativeSeparators(request.output));
    QCOMPARE(gameLabel->text(), QDir::toNativeSeparators(game));
    check->click();
    QTRY_VERIFY_WITH_TIMEOUT(check->isEnabled(), 60000);
    QVERIFY2(status->text().contains(QStringLiteral("1 file(s) will go back")), qPrintable(status->text()));
    QCOMPARE(list->count(), 2);
    QCOMPARE(list->item(0)->text(), QStringLiteral("Text\\data\\items.json"));
    QVERIFY(list->item(1)->text().contains(QStringLiteral("can't go back yet")));
    QVERIFY(apply->isEnabled());
    screenshot(dialog, QStringLiteral("put-back-dialog"));
    apply->click();
    QTRY_VERIFY_WITH_TIMEOUT(check->isEnabled(), 60000);
    QVERIFY2(status->text().contains(QStringLiteral("Done: 1 file(s) put back")), qPrintable(status->text()));
    QVERIFY(read(pack) != original);
    QVERIFY(!apply->isEnabled());
    restore->click();
    QTRY_VERIFY_WITH_TIMEOUT(check->isEnabled(), 60000);
    QVERIFY2(status->text().contains(QStringLiteral("Done: 1 of the game's own file(s) put back")), qPrintable(status->text()));
    QCOMPARE(read(pack), original);
    dialog->close();
    QSettings().remove(QStringLiteral("putBack"));
    qunsetenv("MMOD_GAME_BACKUP_DIR");
}

// RPG Maker saves: an MV save made by RPG Maker's own LZString (lz-string.js run in Node) unpacks
// to its JSON, a value changes, and it's saved packed again; MZ saves (zlib, raw and as UTF-8 text)
// the same.
void MainWindowTest::rpgMakerSaves() {
    using mmod::app::SavePacking;
    const QByteArray json = QStringLiteral(
        "{\"system\":{\"gold\":1234,\"@c\":1},\"party\":{\"actors\":[1,2]},\"actors\":{\"_data\":[null,{\"_name\":\"\u30CF\u30ED\u30EB\u30C9\","
        "\"_level\":5,\"_hp\":120}]},\"variables\":{\"_data\":[null,0,7,\"text\"]}}").toUtf8();
    const QByteArray mv = "N4IgzgnmAuCmC2IBcoDmB7ANgE2QRgCYBmAFgBoQABAY3wF8KAHAQwCdoJlRnrp1WwyANp4yBALoMQPPgK4gA+tmbRmwgHYBXTJjKgF6"
                          "5vFjIQgeYZAtwyBrhkCTDCAoLMsAG6xMyAKwOAFo3wEABjpJCmc2AEtmACMnQRRFZVUNbV0AsgB2CjgAD2gQSTogAAA=";
    QCOMPARE(mmod::app::lzstring_compress_base64(QString::fromUtf8(json)).toLatin1(), mv);  // the same as RPG Maker's own
    const auto unpacked = mmod::app::unpack_save(mv);
    QVERIFY(unpacked);
    QCOMPARE(unpacked->packing, SavePacking::LzString);
    QCOMPARE(unpacked->inside, json);
    for (const auto packing : {SavePacking::LzString, SavePacking::Zlib, SavePacking::ZlibText}) {
        const auto packed = mmod::app::pack_save(json, packing);
        QVERIFY(packed);
        const auto again = mmod::app::unpack_save(*packed);
        QVERIFY(again);
        QCOMPARE(again->packing, packing);
        QCOMPARE(again->inside, json);
    }
    QVERIFY(!mmod::app::unpack_save("{\"plain\": 1}"));
    QVERIFY(!mmod::app::unpack_save("SGVsbG8gd29ybGQ="));  // Base64, but not LZString JSON

    QTemporaryDir dir;
    for (const auto packing : {SavePacking::LzString, SavePacking::ZlibText}) {
        const QString path = dir.filePath(packing == SavePacking::LzString ? QStringLiteral("file1.rpgsave") : QStringLiteral("file1.rmmzsave"));
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(*mmod::app::pack_save(json, packing));
        }
        QString error;
        mmod::app::SaveEditor editor;
        editor.setAttribute(Qt::WA_DeleteOnClose, false);
        QVERIFY2(editor.openFile(path, &error), qPrintable(error));
        QCOMPARE(editor.packing(), packing);
        QCOMPARE(editor.fields().format, mmod::app::SaveFormat::Json);
        const int gold = editor.fieldIndex(QStringLiteral("system.gold"));
        QVERIFY(gold >= 0);
        QCOMPARE(editor.fields().fields[gold].value, QStringLiteral("1234"));
        QCOMPARE(editor.fields().fields[editor.fieldIndex(QStringLiteral("actors._data[1]._name"))].value, QStringLiteral("\u30CF\u30ED\u30EB\u30C9"));
        QVERIFY2(editor.setField(gold, QStringLiteral("99999"), &error), qPrintable(error));
        QVERIFY2(editor.save(&error), qPrintable(error));
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const auto saved = mmod::app::unpack_save(f.readAll());
        QVERIFY(saved);
        QCOMPARE(saved->packing, packing);
        QVERIFY(saved->inside.contains("\"gold\":99999"));
        QVERIFY(QFileInfo::exists(editor.backupPath()));
    }
}

// Dump game files and put them back for an RPG Maker MV game (made here): the encrypted image comes
// out as the PNG it is, and edited files go back in (the image encrypted again); undo puts the game's
// own files back.
void MainWindowTest::rpgMakerFiles() {
    QTemporaryDir dir;
    QTemporaryDir backups;
    qputenv("MMOD_GAME_BACKUP_DIR", backups.path().toUtf8());
    auto write = [](const QString& path, const QByteArray& bytes) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(bytes) == bytes.size();
    };
    auto read = [](const QString& path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    const QByteArray key = QByteArray::fromHex("00112233445566778899aabbccddeeff");
    const QByteArray header = QByteArray::fromHex("5250474D560000000003010000000000");
    auto encrypt = [&](QByteArray plain) {
        for (int i = 0; i < 16 && i < plain.size(); ++i) plain[i] = static_cast<char>(plain[i] ^ key[i]);
        return header + plain;
    };
    QByteArray png;
    {
        QImage image(4, 4, QImage::Format_ARGB32);
        image.fill(Qt::red);
        QBuffer buffer(&png);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");
    }
    const QString game = dir.filePath(QStringLiteral("Game"));
    QVERIFY(write(game + "/Game.exe", "MZ"));
    // No key in System.json: MMOD works it out from the encrypted image.
    QVERIFY(write(game + "/www/data/System.json", "{\"gameTitle\":\"Test\",\"hasEncryptedImages\":true}"));
    QVERIFY(write(game + "/www/data/Actors.json", "[null,{\"id\":1,\"name\":\"Hero\"}]"));
    QVERIFY(write(game + "/www/js/rpg_core.js", "// core"));
    QVERIFY(write(game + "/www/img/pictures/sign.rpgmvp", encrypt(png)));
    const QByteArray gameImage = read(game + "/www/img/pictures/sign.rpgmvp");

    mmod::app::DumpRequest request;
    request.game = game;
    request.output = dir.filePath(QStringLiteral("Dump"));
    request.kinds = mmod::app::dumpKinds();
    const auto dumped = mmod::app::dumpGame(request);
    QVERIFY2(dumped.ok, qPrintable(dumped.text()));
    QCOMPARE(dumped.engine, QStringLiteral("RPG Maker MV"));
    QCOMPARE(read(request.output + "/Textures/img/pictures/sign.png"), png);
    QVERIFY(QFileInfo::exists(request.output + "/Scripts/js/rpg_core.js"));
    QVERIFY(write(request.output + "/Text/data/Actors.json", "[null,{\"id\":1,\"name\":\"Champion\"}]"));
    QImage blue(4, 4, QImage::Format_ARGB32);
    blue.fill(Qt::blue);
    QVERIFY(blue.save(request.output + "/Textures/img/pictures/sign.png", "PNG"));

    const auto put = mmod::app::putBackGameFiles(request.output, {}, false);
    QVERIFY2(put.ok, qPrintable(put.text()));
    QCOMPARE(put.count, 2);
    QVERIFY(read(game + "/www/data/Actors.json").contains("Champion"));
    const QByteArray image = read(game + "/www/img/pictures/sign.rpgmvp");
    QCOMPARE(image.left(16), header);
    QByteArray plain = image.mid(16);
    for (int i = 0; i < 16; ++i) plain[i] = static_cast<char>(plain[i] ^ key[i]);
    QCOMPARE(plain, read(request.output + "/Textures/img/pictures/sign.png"));

    const auto restored = mmod::app::restoreGameFiles(game);
    QVERIFY2(restored.ok, qPrintable(restored.text()));
    QVERIFY(read(game + "/www/data/Actors.json").contains("Hero"));
    QCOMPARE(read(game + "/www/img/pictures/sign.rpgmvp"), gameImage);

    // MZ: the content is next to the .exe, with NW.js and the saves: only the content is dumped, and
    // playing in between (a save written, another file gone) doesn't stop the edited file going back.
    const QString mz = dir.filePath(QStringLiteral("MZ"));
    QVERIFY(write(mz + "/Game.exe", "MZ"));
    QVERIFY(write(mz + "/nw.dll", "runtime"));
    QVERIFY(write(mz + "/save/file1.rmmzsave", "old"));
    QVERIFY(write(mz + "/data/System.json", "{\"encryptionKey\":\"00112233445566778899aabbccddeeff\"}"));
    QVERIFY(write(mz + "/data/Actors.json", "[null,{\"name\":\"Hero\"}]"));
    QVERIFY(write(mz + "/data/Map001.json", "{}"));
    QVERIFY(write(mz + "/js/rmmz_core.js", "// core"));
    request.game = mz;
    request.output = dir.filePath(QStringLiteral("MZ dump"));
    const auto mzDumped = mmod::app::dumpGame(request);
    QVERIFY2(mzDumped.ok, qPrintable(mzDumped.text()));
    QCOMPARE(mzDumped.engine, QStringLiteral("RPG Maker MZ"));
    QVERIFY(!QFileInfo::exists(request.output + "/Files/nw.dll"));
    QVERIFY(!QFileInfo::exists(request.output + "/Files/save/file1.rmmzsave"));
    QVERIFY(!QFileInfo::exists(request.output + "/Files/Game.exe"));
    QVERIFY(write(request.output + "/Text/data/Actors.json", "[null,{\"name\":\"Champion\"}]"));
    QVERIFY(write(mz + "/save/file1.rmmzsave", "new"));
    QVERIFY(QFile::remove(mz + "/data/Map001.json"));
    const auto mzPut = mmod::app::putBackGameFiles(request.output, {}, false);
    QVERIFY2(mzPut.ok, qPrintable(mzPut.text()));
    QVERIFY(read(mz + "/data/Actors.json").contains("Champion"));
    QVERIFY2(mmod::app::restoreGameFiles(mz).ok, "restore");
    QVERIFY(read(mz + "/data/Actors.json").contains("Hero"));
    qunsetenv("MMOD_GAME_BACKUP_DIR");
}

// Dump game files and put them back for a Ren'Py game (made here, its archive written as Ren'Py's own
// archiver writes one, by Python 3's pickle in protocol 5 and in protocol 2): files come out of the
// archive; an edited script goes in loose with its compiled copy taken out of the archive; undo
// takes out what MMOD added (and the .rpyc the game made) and puts the archive back. An archive
// whose index asks to run code isn't read.
void MainWindowTest::renPyFiles() {
    QTemporaryDir dir;
    QTemporaryDir backups;
    qputenv("MMOD_GAME_BACKUP_DIR", backups.path().toUtf8());
    auto write = [](const QString& path, const QByteArray& bytes) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(bytes) == bytes.size();
    };
    auto read = [](const QString& path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    const QByteArray protocol5 = QByteArray::fromHex(
        "5250412d332e3020303030303030303030303030303038622034323432343234320a4d61646520776974682052656e275079"
        "2e6c6162656c2073746172743a0a202020202248656c6c6f2e220a2020202072657475726e0a4d6164652077697468205265"
        "6e2750792e636f6d70696c65644d61646520776974682052656e2750792e89504e472066616b65789c6b609d9ac20001b553"
        "347ab88a938b320b4af48a0a2aa7c44ef12a747272f24a777272726698d23e25b1871b219d0c92d706c97b393939653083a4"
        "79337313d3538bf593d2f50af2d2410a0e801478c31494ea0100f7ed2609");
    const QByteArray protocol2 = QByteArray::fromHex(
        "5250412d332e3020303030303030303030303030303038622034323432343234320a4d61646520776974682052656e275079"
        "2e6c6162656c2073746172743a0a202020202248656c6c6f2e220a2020202072657475726e0a4d6164652077697468205265"
        "6e2750792e636f6d70696c65644d61646520776974682052656e2750792e89504e472066616b65789c6b60aa2d64d088e062"
        "6060284e2eca2c28d12b2aa82c648c2d64f22a747272f24a7772724a8e8f4f2acdcc29c9cc8b8fe74aaa2c492de62a64d60c"
        "2a64692f644d8ce046d19a5cc8165bc8eea50dd2ebe5e4e494c1d25ec89118c1cbc0c090999b989e5aac9f94ae5790975ec8"
        "195bc8e57500a4cc1baa8c3bb1540f0014142aee");
    const QByteArray runsCode = QByteArray::fromHex(
        "5250412d332e3020303030303030303030303030303038622034323432343234320a4d61646520776974682052656e275079"
        "2e6c6162656c2073746172743a0a202020202248656c6c6f2e220a2020202072657475726e0a4d6164652077697468205265"
        "6e2750792e636f6d70696c65644d61646520776974682052656e2750792e89504e472066616b65789c6b604ace2fe62aae2c"
        "2e49cde58a60616060484dcec86f0dd2030065460781");
    for (const QByteArray& archive : {protocol5, protocol2}) {
        const QString game = dir.filePath(archive == protocol5 ? QStringLiteral("Game5") : QStringLiteral("Game2"));
        QVERIFY(QDir().mkpath(game + "/renpy"));
        QVERIFY(write(game + "/game/archive.rpa", archive));
        QVERIFY(write(game + "/game/options.rpy", "define config.name = \"Test\"\n"));
        mmod::app::DumpRequest request;
        request.game = game;
        request.output = game + QStringLiteral(" dump");
        request.kinds = mmod::app::dumpKinds();
        const auto dumped = mmod::app::dumpGame(request);
        QVERIFY2(dumped.ok, qPrintable(dumped.text()));
        QCOMPARE(dumped.engine, QStringLiteral("Ren'Py"));
        QVERIFY(read(request.output + "/Scripts/script.rpy").contains("Hello."));
        QCOMPARE(read(request.output + "/Textures/images/bg.png"), QByteArray("\x89PNG fake"));
        QVERIFY(QFileInfo::exists(request.output + "/Scripts/options.rpy"));
        QVERIFY(write(request.output + "/Scripts/script.rpy", "label start:\n    \"Changed.\"\n    return\n"));

        const auto put = mmod::app::putBackGameFiles(request.output, {}, false);
        QVERIFY2(put.ok, qPrintable(put.text()));
        QCOMPARE(put.count, 1);
        QVERIFY(read(game + "/game/script.rpy").contains("Changed."));
        QVERIFY(read(game + "/game/archive.rpa") != archive);
        // The game compiles the loose script (as Ren'Py does when it starts).
        QVERIFY(write(game + "/game/script.rpyc", "compiled by the game"));
        const auto again = mmod::app::dumpGame({game, game + QStringLiteral(" dump 2"), mmod::app::dumpKinds(), false});
        QVERIFY2(again.ok, qPrintable(again.text()));
        QVERIFY(read(game + QStringLiteral(" dump 2/Files/script.rpyc")) == "compiled by the game");  // the archive's is out

        const auto restored = mmod::app::restoreGameFiles(game);
        QVERIFY2(restored.ok, qPrintable(restored.text()));
        QCOMPARE(read(game + "/game/archive.rpa"), archive);
        QVERIFY(!QFileInfo::exists(game + "/game/script.rpy"));
        QVERIFY(!QFileInfo::exists(game + "/game/script.rpyc"));
    }
    const QString game = dir.filePath(QStringLiteral("Evil"));
    QVERIFY(QDir().mkpath(game + "/renpy"));
    QVERIFY(write(game + "/game/archive.rpa", runsCode));
    QVERIFY(write(game + "/game/options.rpy", "# options\n"));
    const auto dumped = mmod::app::dumpGame({game, game + QStringLiteral(" dump"), mmod::app::dumpKinds(), false});
    QVERIFY2(dumped.ok, qPrintable(dumped.text()));
    QVERIFY2(dumped.notes.join(' ').contains(QStringLiteral("os.system")), qPrintable(dumped.text()));
    qunsetenv("MMOD_GAME_BACKUP_DIR");
}

// Dump game files for a GameMaker game (a data.win made here, as GameMaker lays one out): its strings
// and names as text, a PNG texture page and one in GameMaker's QOI (decoded), a sound by its name;
// the game's loose language file goes back in and undo puts it back.
void MainWindowTest::gameMakerFiles() {
    QTemporaryDir dir;
    QTemporaryDir backups;
    qputenv("MMOD_GAME_BACKUP_DIR", backups.path().toUtf8());
    auto write = [](const QString& path, const QByteArray& bytes) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(bytes) == bytes.size();
    };
    auto read = [](const QString& path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    const QString game = dir.filePath(QStringLiteral("Game"));
    QVERIFY(write(game + "/data.win", QByteArray::fromHex(
        "464f524db002000047454e383c00000001110000780000008500000000000000000000000000000000000000000000000000"
        "0000000000009100000000000000000000000000000000000000535452478c0000000700000074000000810000008d000000"
        "9b000000aa000000b7000000c500000008000000646174612e77696e000700000044656661756c7400090000005465737420"
        "47616d65000a0000007370725f706c617965720008000000736e645f6a756d7000090000006d75735f7469746c6500160000"
        "0048656c6c6f2c20776f726c64210a4c696e652074776f00535052541400000001000000f00000009f000000000000000000"
        "0000534f4e4454000000020000001001000034010000ae000000650000000000000000000000000000000000803f0000803f"
        "0000000000000000bb000000650000000000000000000000000000000000803f0000803f00000000ffffffff434f44450000"
        "0000545854522c01000002000000740100008001000000000000000000000002000000000000000000008002000000000000"
        "0000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "0000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "00000000000000000000000089504e470d0a1a0a0000000d49484452000000010000000108060000001f15c4890000000d49"
        "444154789c63e01291fb0f0001a4013c938b0eb70000000049454e44ae426082000000000000000000000000000000000000"
        "0000000000000000000000000000000000000000000000000000000000000000000000000000000066696f71020002000800"
        "0000ffff0000ff40b4004155444f1c00000001000000a40200001000000052494646240000005741564566616b65")));
    QVERIFY(write(game + "/Game.exe", "MZ"));
    QVERIFY(write(game + "/lang/lang_en.json", "{\"hello\": \"Hello\"}"));
    mmod::app::DumpRequest request;
    request.game = game;
    request.output = dir.filePath(QStringLiteral("Dump"));
    request.kinds = mmod::app::dumpKinds();
    const auto dumped = mmod::app::dumpGame(request);
    QVERIFY2(dumped.ok, qPrintable(dumped.text()));
    QCOMPARE(dumped.engine, QStringLiteral("GameMaker"));
    QVERIFY(read(request.output + "/Text/strings.txt").contains("Hello, world!\\nLine two\n"));
    QCOMPARE(read(request.output + "/Text/names/Sprites.txt"), QByteArray("spr_player\n"));
    QCOMPARE(read(request.output + "/Text/names/Sounds.txt"), QByteArray("snd_jump\nmus_title\n"));
    QVERIFY(read(request.output + "/Audio/snd_jump.wav").startsWith("RIFF"));
    const QImage png(request.output + "/Textures/texture_0.png");
    QCOMPARE(png.size(), QSize(1, 1));
    QCOMPARE(png.pixelColor(0, 0), QColor(10, 20, 30));
    const QImage qoi(request.output + "/Textures/texture_1.png");
    QCOMPARE(qoi.size(), QSize(2, 2));
    QCOMPARE(qoi.pixelColor(0, 0), QColor(255, 0, 0));
    QCOMPARE(qoi.pixelColor(1, 0), QColor(255, 0, 0));  // a run
    QCOMPARE(qoi.pixelColor(0, 1), QColor(254, 1, 0));  // a small difference
    QCOMPARE(qoi.pixelColor(1, 1), QColor(254, 1, 0));  // from the index (its slot now holds this colour)
    QVERIFY2(dumped.notes.join(' ').contains(QStringLiteral("YYC")), qPrintable(dumped.text()));

    const QString lang = request.output + "/Text/Game folder/lang/lang_en.json";
    QVERIFY(write(lang, "{\"hello\": \"Howdy\"}"));
    const auto put = mmod::app::putBackGameFiles(request.output, {}, false);
    QVERIFY2(put.ok, qPrintable(put.text()));
    QCOMPARE(read(game + "/lang/lang_en.json"), QByteArray("{\"hello\": \"Howdy\"}"));
    const auto restored = mmod::app::restoreGameFiles(game);
    QVERIFY2(restored.ok, qPrintable(restored.text()));
    QCOMPARE(read(game + "/lang/lang_en.json"), QByteArray("{\"hello\": \"Hello\"}"));
    qunsetenv("MMOD_GAME_BACKUP_DIR");
}

void MainWindowTest::saveBackups() {
    QTemporaryDir store;
    QTemporaryDir saves;
    qputenv("MMOD_SAVE_BACKUPS_DIR", store.path().toUtf8());
    QSettings().remove(QStringLiteral("saveBackups"));
    auto write = [&](const QString& text) {
        QDir().mkpath(saves.filePath(QStringLiteral("slot1")));
        QFile f(saves.filePath(QStringLiteral("slot1/game.sav")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(text.toUtf8());
    };
    auto read = [&] {
        QFile f(saves.filePath(QStringLiteral("slot1/game.sav")));
        return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
    };
    write(QStringLiteral("day 1"));

    mmod::app::SaveBackups backups;
    backups.setQuietTime(300);
    QString error;
    QVERIFY2(backups.addFolder(saves.path(), &error), qPrintable(error));
    QCOMPARE(backups.backups(saves.path()).size(), 1);  // a first copy right away
    QVERIFY(backups.backUp(saves.path(), false, &error).isEmpty());  // nothing changed: no copy
    QVERIFY(error.isEmpty());

    QSignalSpy copied(&backups, &mmod::app::SaveBackups::backedUp);
    QTest::qWait(1100);  // file times: a different second
    write(QStringLiteral("day 2"));
    QVERIFY(copied.wait(5000));
    QCOMPARE(backups.backups(saves.path()).size(), 2);

    // Put the first copy back: the folder is copied as it is first.
    const QString first = backups.backups(saves.path()).last();
    QVERIFY2(backups.restore(saves.path(), first, &error), qPrintable(error));
    QCOMPARE(read(), QStringLiteral("day 1"));
    QCOMPARE(backups.backups(saves.path()).size(), 3);
    backups.removeFolder(saves.path());
    QVERIFY(backups.folders().isEmpty());
    QSettings().remove(QStringLiteral("saveBackups"));
    qunsetenv("MMOD_SAVE_BACKUPS_DIR");
}

// The Unreal tab's tools on the practice program: Call a function (end to end), Teleport, and
// how the tab looks with them.
void MainWindowTest::unrealTools() {
    QProcess game;
    game.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {});
    QVERIFY(game.waitForStarted(5000));
    QTest::qWait(300);
    mmod::app::MainWindow window;
    window.resize(1440, 900);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto* search = window.findChild<QLineEdit*>(QStringLiteral("searchBox"));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    search->setText(QStringLiteral("MMOD-TestTarget"));
    int row = -1;
    QTRY_VERIFY_WITH_TIMEOUT(
        [&] {
            for (int r = 0; r < processes->model()->rowCount(); ++r) {
                if (processes->model()->index(r, 1).data().toString() == QString::number(game.processId())) row = r;
            }
            return row >= 0;
        }(),
        5000);
    processes->selectRow(row);
    window.findChild<QAction*>(QStringLiteral("attachAction"))->trigger();
    auto* panel = window.findChild<mmod::app::UnrealPanel*>(QStringLiteral("unrealPanel"));
    QTRY_VERIFY_WITH_TIMEOUT(panel->isReady(), 20000);
    {
        // Find a value… looks at the player's fields by name first.
        auto* guide = window.findChild<mmod::app::ScanPanel*>(QStringLiteral("scanPanel"))->openGuide();
        QVERIFY(guide);
        guide->findChild<QLineEdit*>(QStringLiteral("guideName"))->setText(QStringLiteral("health"));
        guide->findChild<QPushButton*>(QStringLiteral("guideGo"))->click();
        auto* named = guide->findChild<QListWidget*>(QStringLiteral("guideNamed"));
        QVERIFY(named->count() >= 1);
        QVERIFY2(named->item(0)->text().startsWith(QStringLiteral("player.Health = 87.5")), qPrintable(named->item(0)->text()));
        auto* list = window.findChild<mmod::app::AddressListModel*>();
        const int before = list ? list->rowCount() : 0;
        guide->findChild<QPushButton*>(QStringLiteral("guideAdd"))->click();
        if (list) QCOMPARE(list->rowCount(), before + 1);
        guide->close();
    }
    window.findChild<QTabWidget*>(QStringLiteral("mainTabs"))->setCurrentWidget(panel);
    panel->showPlayer();
    screenshot(&window, QStringLiteral("unreal-tab"));

    {
        // Photo tools: the lens only with the free camera on; the made-up game has no sun.
        auto* fov = panel->findChild<QSlider*>(QStringLiteral("unrealPhotoFov"));
        QVERIFY(fov && !fov->isEnabled());
        QVERIFY(panel->findChild<QSlider*>(QStringLiteral("unrealSunHeight"))->isEnabled());
        QString photoError;
        QVERIFY(!panel->setLens(60, 0, 2.8, &photoError));
        QVERIFY2(panel->setFreeCamera(true, &photoError), qPrintable(photoError));
        QVERIFY(fov->isEnabled());
        QCOMPARE(fov->value(), 90);  // the camera's own
        QVERIFY2(panel->setLens(60, 350, 2.8, &photoError), qPrintable(photoError));
        QCOMPARE(panel->findChild<QLabel*>(QStringLiteral("unrealPhotoLens"))->text(), QStringLiteral("60°, focus 3.5 m, f/2.8"));
        QVERIFY(panel->setFreeCamera(false, &photoError));
        QVERIFY(!fov->isEnabled());
        QVERIFY(!panel->setSun(30, 90, &photoError));
        QVERIFY2(photoError.contains(QStringLiteral("no sun")), qPrintable(photoError));
        QVERIFY(!panel->findChild<QPushButton*>(QStringLiteral("unrealSunBack"))->isEnabled());
    }
    {
        // Spawn…: a loaded actor class placed in front of the player, then taken out.
        QString spawnError;
        auto* spawnDialog = panel->openSpawn(&spawnError);
        QVERIFY2(spawnDialog, qPrintable(spawnError));
        spawnDialog->findChild<QLineEdit*>(QStringLiteral("spawnSearch"))->setText(QStringLiteral("camera"));
        spawnDialog->findChild<QPushButton*>(QStringLiteral("spawnFind"))->click();
        auto* spawnClasses = spawnDialog->findChild<QListWidget*>(QStringLiteral("spawnClasses"));
        const auto found = spawnClasses->findItems(QStringLiteral("CameraActor"), Qt::MatchExactly);
        QCOMPARE(found.size(), 1);
        spawnClasses->setCurrentItem(found.first());
        spawnDialog->findChild<QPushButton*>(QStringLiteral("spawnPlace"))->click();
        QCOMPARE(panel->spawned().size(), std::size_t{1});
        QCOMPARE(spawnDialog->findChild<QListWidget*>(QStringLiteral("spawnPlaced"))->count(), 1);
        spawnDialog->findChild<QPushButton*>(QStringLiteral("spawnRemoveAll"))->click();
        QVERIFY2(panel->spawned().empty(), qPrintable(spawnDialog->findChild<QLabel*>(QStringLiteral("spawnStatus"))->text()));
        spawnDialog->close();
    }

    QString error;
    const mmod::Address pawn = panel->reader()->player_pawn();
    auto* call = panel->openCallDialog(pawn, &error);
    QVERIFY2(call, qPrintable(error));
    call->setAttribute(Qt::WA_DeleteOnClose, false);
    QVERIFY(call->choose(QStringLiteral("AddHealth")));
    call->setArguments({QStringLiteral("2.5")});
    QVERIFY2(call->call().contains(QStringLiteral("ReturnValue = 90")), qPrintable(call->findChild<QLabel*>(QStringLiteral("unrealCallResult"))->text()));
    screenshot(call, QStringLiteral("unreal-call"));
    delete call;

    QSettings().remove(QStringLiteral("teleport/MMOD-TestTarget.exe"));
    auto* teleport = panel->openTeleport(&error);
    QVERIFY2(teleport, qPrintable(error));
    teleport->setAttribute(Qt::WA_DeleteOnClose, false);
    QVERIFY(teleport->findChild<QLabel*>(QStringLiteral("teleportNow"))->text().contains(QStringLiteral("100.0, 200.0, 300.0")));
    QVERIFY(teleport->saveHere(QStringLiteral("Start"), &error));
    QVERIFY(teleport->moveBy(0, 0, 50, &error));
    teleport->refresh();
    QVERIFY(teleport->findChild<QLabel*>(QStringLiteral("teleportNow"))->text().contains(QStringLiteral("350.0")));
    screenshot(teleport, QStringLiteral("teleport"));
    delete teleport;
    QSettings().remove(QStringLiteral("teleport/MMOD-TestTarget.exe"));

    mmod::app::SaveBackups backups;
    auto* dialog = new mmod::app::SaveBackupsDialog(backups);
    dialog->setAttribute(Qt::WA_DeleteOnClose, false);
    dialog->show();
    screenshot(dialog, QStringLiteral("save-backups"));
    delete dialog;
    game.kill();
    game.waitForFinished(3000);
}

void MainWindowTest::godotTab() {
    QProcess game;
    game.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {QStringLiteral("--godot")});
    QVERIFY(game.waitForStarted(5000));
    QTest::qWait(500);
    auto process = mmod::Process::open(static_cast<std::uint32_t>(game.processId()));
    mmod::app::GodotPanel panel;
    QSignalSpy ready(&panel, &mmod::app::GodotPanel::ready);
    std::vector<std::pair<mmod::PointerPath, QString>> added;
    connect(&panel, &mmod::app::GodotPanel::addPath, this,
            [&added](const mmod::PointerPath& path, mmod::ValueType, int, const QString& description) {
                added.emplace_back(path, description);
            });
    panel.resize(900, 600);
    panel.show();
    panel.setProcess(&process, mmod::ModuleMap(process.modules()));
    QVERIFY(panel.isGodotGame());
    QCOMPARE(ready.count(), 1);
    auto* tree = panel.findChild<QTreeWidget*>(QStringLiteral("godotTree"));
    QCOMPARE(tree->topLevelItemCount(), 2);  // Globals, main
    QTreeWidgetItem* main = tree->topLevelItem(1);
    QCOMPARE(main->text(0), QStringLiteral("main"));
    main->setExpanded(true);
    QTreeWidgetItem* player = childNamed(main, QStringLiteral("Player"));
    QVERIFY(player);
    QCOMPARE(player->text(2), QStringLiteral("Node3D"));
    player->setExpanded(true);
    QTreeWidgetItem* health = childNamed(player, QStringLiteral("health"));
    QVERIFY(health);
    QTRY_COMPARE_WITH_TIMEOUT(health->text(1), QStringLiteral("100"), 2000);
    QCOMPARE(health->text(2), QStringLiteral("int"));
    QCOMPARE(childNamed(player, QStringLiteral("title"))->text(1), QStringLiteral("\"Hero\""));

    // Changing values: an int, a bool; a String is refused.
    QString error;
    QVERIFY2(panel.setValue(health, QStringLiteral("250"), &error), qPrintable(error));
    QCOMPARE(health->text(1), QStringLiteral("250"));
    QVERIFY(panel.setValue(childNamed(player, QStringLiteral("alive")), QStringLiteral("false"), &error));
    QCOMPARE(childNamed(player, QStringLiteral("alive"))->text(1), QStringLiteral("false"));
    QVERIFY(!panel.setValue(childNamed(player, QStringLiteral("title")), QStringLiteral("x"), &error));
    QVERIFY(!panel.setValue(health, QStringLiteral("lots"), &error));

    // Into the address list: a pointer chain that leads to the value.
    tree->setCurrentItem(health);
    panel.findChild<QPushButton*>(QStringLiteral("godotAddButton"))->click();
    QCOMPARE(added.size(), std::size_t{1});
    const auto at = mmod::resolve(process, mmod::ModuleMap(process.modules()), added[0].first);
    QVERIFY(at);
    QCOMPARE(process.read<std::int64_t>(*at).value_or(0), 250);
    QCOMPARE(added[0].second, QStringLiteral("main/Player.health"));

    // Search and paths.
    panel.searchFor(QStringLiteral("enemy"));
    QCOMPARE(tree->topLevelItemCount(), 1);
    QCOMPARE(tree->topLevelItem(0)->text(0), QStringLiteral("main/Enemy"));
    QVERIFY(panel.showPath(QStringLiteral("godot:main/Player.speed"), &error));
    QCOMPARE(tree->currentItem()->text(0), QStringLiteral("speed"));
    panel.setProcess(nullptr, {});
    game.kill();
    game.waitForFinished(5000);
}

void MainWindowTest::liveGame() {
    const QString game = qEnvironmentVariable("MMOD_LIVE_GAME");
    if (game.isEmpty()) QSKIP("Set MMOD_LIVE_GAME to a running Unreal game's process name");

    mmod::app::MainWindow window;
    window.resize(1600, 950);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto* hideSystem = window.findChild<QCheckBox*>(QStringLiteral("hideSystemCheck"));
    auto* processes = window.findChild<QTableView*>(QStringLiteral("processView"));
    auto* search = window.findChild<QLineEdit*>(QStringLiteral("searchBox"));
    auto* attach = window.findChild<QAction*>(QStringLiteral("attachAction"));
    hideSystem->setChecked(false);
    search->setText(game);
    QVERIFY2(processes->model()->rowCount() >= 1, "game not running");
    processes->selectRow(0);
    attach->trigger();

    auto* playerButton = window.findChild<QPushButton*>(QStringLiteral("unrealPlayerButton"));
    auto* status = window.findChild<QLabel*>(QStringLiteral("unrealStatusLabel"));
    auto* tree = window.findChild<QTreeWidget*>(QStringLiteral("unrealTree"));
    QTRY_VERIFY_WITH_TIMEOUT(playerButton->isEnabled(), 60000);
    qInfo().noquote() << "status:" << status->text();
    playerButton->click();
    QCOMPARE(tree->topLevelItemCount(), 1);
    QTreeWidgetItem* pawn = tree->topLevelItem(0);
    qInfo().noquote() << "player:" << pawn->text(0) << "class" << pawn->text(2) << "fields" << pawn->childCount();
    QVERIFY(pawn->childCount() > 10);
    QTest::qWait(700);  // let values refresh
    for (int i = 0; i < pawn->childCount(); ++i) {
        auto* c = pawn->child(i);
        qInfo().noquote() << "  pawn" << c->text(3) << c->text(0) << "|" << c->text(2) << "|" << c->text(1);
    }

    const QString fieldName = qEnvironmentVariable("MMOD_LIVE_FIELD", QStringLiteral("BP_CharacterComponent"));
    if (QTreeWidgetItem* field = childNamed(pawn, fieldName)) {
        field->setExpanded(true);
        tree->scrollToItem(field, QAbstractItemView::PositionAtTop);
        QTest::qWait(1200);  // let values refresh
        for (int i = 0; i < field->childCount() && i < 400; ++i) {
            auto* c = field->child(i);
            qInfo().noquote() << " " << c->text(3) << c->text(0) << "|" << c->text(2) << "|" << c->text(1);
        }
    }
    // Optional: MMOD_LIVE_MAP=Component.MapField expands a map and prints its entries.
    const QString mapSpec = qEnvironmentVariable("MMOD_LIVE_MAP");
    if (!mapSpec.isEmpty()) {
        QTreeWidgetItem* component = childNamed(pawn, mapSpec.section('.', 0, 0));
        QVERIFY(component);
        component->setExpanded(true);
        QTreeWidgetItem* map = childNamed(component, mapSpec.section('.', 1));
        QVERIFY(map);
        map->setExpanded(true);
        QTest::qWait(800);
        qInfo().noquote() << "map" << mapSpec << map->text(1) << "children" << map->childCount();
        for (int i = 0; i < map->childCount(); ++i) {
            qInfo().noquote() << "  " << map->child(i)->text(0) << "=" << map->child(i)->text(1) << map->child(i)->text(2);
        }
        QVERIFY(map->childCount() > 0);
    }
    QTest::qWait(600);
    QCOMPARE(window.findChild<QTabWidget*>(QStringLiteral("mainTabs"))->currentWidget()->objectName(), QStringLiteral("unrealPanel"));
    screenshot(&window, QStringLiteral("live-game"));
}

void MainWindowTest::exportTrainer() {
    using mmod::app::AddressEntry;
    mmod::app::AddressListModel model;
    AddressEntry health;  // a pointer from the EXE, frozen at 250
    health.description = QStringLiteral("Health");
    health.module = QStringLiteral("Game.exe");
    health.offset = 0x1A2B0;
    health.offsets = {0x30};
    health.type = mmod::ValueType::Int32;
    health.length = 4;
    health.frozen = true;
    const std::int32_t v = 250;
    health.frozenBytes = QByteArray(reinterpret_cast<const char*>(&v), 4);
    model.addEntry(health);
    AddressEntry plain;  // a plain address: no use after a restart
    plain.description = QStringLiteral("Somewhere");
    plain.offset = 0x1234;
    model.addEntry(plain);
    AddressEntry gold;  // not frozen: needs a value typed in
    gold.description = QStringLiteral("Gold");
    gold.module = QStringLiteral("Game.exe");
    gold.offset = 0x40;
    gold.type = mmod::ValueType::Double;
    gold.length = 8;
    model.addEntry(gold);
    QList<mmod::app::ScriptsPanel::Script> scripts{{QStringLiteral("Speed"), QStringLiteral("setSpeed(2)"), false, true}};

    mmod::app::ExportTrainerDialog dialog(model, scripts, QStringLiteral("Game.exe"));
    auto* table = dialog.findChild<QTableWidget*>(QStringLiteral("trainerCheats"));
    auto* title = dialog.findChild<QLineEdit*>(QStringLiteral("trainerTitle"));
    QVERIFY(table && title);
    QCOMPARE(title->text(), QStringLiteral("Game trainer"));
    QCOMPARE(table->rowCount(), 4);
    QCOMPARE(table->item(0, 0)->checkState(), Qt::Checked);    // frozen: in
    QCOMPARE(table->item(0, 2)->text(), QStringLiteral("250"));
    QCOMPARE(table->item(0, 3)->text(), QStringLiteral("F1"));
    QCOMPARE(table->item(1, 0)->checkState(), Qt::Unchecked);  // plain address: can't be used
    QVERIFY(!(table->item(1, 0)->flags() & Qt::ItemIsEnabled));
    QCOMPARE(table->item(2, 0)->checkState(), Qt::Unchecked);
    QCOMPARE(table->item(3, 0)->checkState(), Qt::Checked);    // scripts: in

    // Gold ticked with no value, then a bad hotkey, then a hotkey used twice: each refused.
    QString error;
    table->item(2, 0)->setCheckState(Qt::Checked);
    QVERIFY(!dialog.spec(&error));
    QVERIFY2(error.contains(QStringLiteral("value")), qPrintable(error));
    table->item(2, 2)->setText(QStringLiteral("9999.5"));
    table->item(2, 3)->setText(QStringLiteral("Ctrl+Banana"));
    QVERIFY(!dialog.spec(&error));
    QVERIFY2(error.contains(QStringLiteral("Banana")), qPrintable(error));
    table->item(2, 3)->setText(QStringLiteral("f1"));
    QVERIFY(!dialog.spec(&error));
    QVERIFY2(error.contains(QStringLiteral("already")), qPrintable(error));
    table->item(2, 3)->setText(QStringLiteral("G+Control"));
    table->item(3, 3)->setText(QStringLiteral("Ctrl+G"));  // the same keys, written differently
    QVERIFY(!dialog.spec(&error));
    QVERIFY2(error.contains(QStringLiteral("already")), qPrintable(error));
    table->item(3, 3)->setText(QStringLiteral("F4"));
    table->item(2, 3)->setText(QStringLiteral("Ctrl+G"));
    QCOMPARE(dialog.unsupported().size(), 1);  // the trainer has no speedhack
    QVERIFY(dialog.unsupported().front().contains(QStringLiteral("speedhack")));

    const auto spec = dialog.spec(&error);
    QVERIFY2(spec, qPrintable(error));
    QCOMPARE(spec->cheats.size(), std::size_t{3});
    QCOMPARE(spec->cheats[0].values.size(), std::size_t{1});
    QCOMPARE(spec->cheats[0].values[0].path.offsets, std::vector<std::int64_t>{0x30});
    QVERIFY(!spec->cheats[0].values[0].restore);
    QCOMPARE(spec->cheats[1].name, std::string("Gold"));
    QCOMPARE(spec->cheats[1].hotkey, std::string("Ctrl+G"));
    QVERIFY(spec->cheats[2].kind == mmod::trainer::Cheat::Kind::Lua);

    // Values with the same name become one cheat (with the first one's hotkey), each one
    // optionally put back when it's switched off.
    {
        mmod::app::AddressListModel flyModel;
        AddressEntry noFall = health;
        noFall.description = QStringLiteral("Fly");
        noFall.offsets = {0x30, 0xBC};
        flyModel.addEntry(noFall);
        AddressEntry jumps = noFall;
        jumps.description = QStringLiteral("fly ");
        jumps.offsets = {0x30, 0x2A8};
        flyModel.addEntry(jumps);
        AddressEntry other = health;
        other.description = QStringLiteral("Health");
        flyModel.addEntry(other);
        mmod::app::ExportTrainerDialog flyDialog(flyModel, {}, QStringLiteral("Game.exe"));
        auto* flyTable = flyDialog.findChild<QTableWidget*>(QStringLiteral("trainerCheats"));
        QVERIFY(flyTable);
        QCOMPARE(flyTable->item(0, 3)->text(), QStringLiteral("F1"));
        QCOMPARE(flyTable->item(1, 3)->text(), QString());  // joins Fly: no hotkey of its own
        QCOMPARE(flyTable->item(2, 3)->text(), QStringLiteral("F2"));
        flyTable->item(0, 4)->setCheckState(Qt::Checked);
        flyTable->item(1, 3)->setText(QStringLiteral("F9"));  // ignored: Fly has one
        const auto fly = flyDialog.spec(&error);
        QVERIFY2(fly, qPrintable(error));
        QCOMPARE(fly->cheats.size(), std::size_t{2});
        QCOMPARE(fly->cheats[0].name, std::string("Fly"));
        QCOMPARE(fly->cheats[0].hotkey, std::string("F1"));
        QCOMPARE(fly->cheats[0].values.size(), std::size_t{2});
        QVERIFY(fly->cheats[0].values[0].restore);
        QVERIFY(!fly->cheats[0].values[1].restore);
        QCOMPARE(fly->cheats[0].values[1].path.offsets, (std::vector<std::int64_t>{0x30, 0x2A8}));
        QCOMPARE(fly->cheats[1].name, std::string("Health"));
    }

    // Combine and Separate; choices people pick from; values people can type.
    {
        mmod::app::AddressListModel m;
        AddressEntry gravity = health;  // float, frozen
        gravity.description = QStringLiteral("Gravity");
        gravity.type = mmod::ValueType::Float;
        const float g = -500.0f;
        gravity.frozenBytes = QByteArray(reinterpret_cast<const char*>(&g), 4);
        m.addEntry(gravity);
        AddressEntry jumps = health;  // int32 250, frozen
        jumps.description = QStringLiteral("Extra jumps");
        m.addEntry(jumps);
        AddressEntry speed = gravity;
        speed.description = QStringLiteral("Speed");
        speed.offsets = {0x30, 0x7C};
        m.addEntry(speed);
        mmod::app::ExportTrainerDialog d(m, {}, QStringLiteral("Game.exe"));
        auto* t = d.findChild<QTableWidget*>(QStringLiteral("trainerCheats"));
        QVERIFY(t);
        QCOMPARE(t->columnCount(), 6);

        QVERIFY(!d.combine({0}, QStringLiteral("Fly"), &error));  // one value isn't a combination
        QVERIFY(d.combine({0, 1}, QStringLiteral("Fly"), &error));
        QCOMPARE(t->item(1, 0)->text(), QStringLiteral("Fly"));
        QCOMPARE(t->item(0, 3)->text(), QStringLiteral("F1"));
        QCOMPARE(t->item(1, 3)->text(), QString());  // one hotkey for the cheat
        QCOMPARE(d.cheatRows(0), (QList<int>{0, 1}));
        QVERIFY(d.cheatRows(1).isEmpty());  // not the first row of a cheat

        // Choices: one value per row of the cheat, each a value of its type.
        QVERIFY(!d.setChoices(0, {QStringLiteral("Hover")}, {{QStringLiteral("0")}}, &error));
        QVERIFY(!d.setChoices(0, {QStringLiteral("Hover")}, {{QStringLiteral("0"), QStringLiteral("lots")}}, &error));
        QVERIFY2(d.setChoices(0, {QStringLiteral("Hover"), QStringLiteral("Slow fall")},
                              {{QStringLiteral("0"), QStringLiteral("99")}, {QStringLiteral("-60"), QStringLiteral("99")}},
                              &error),
                 qPrintable(error));
        QCOMPARE(t->item(0, 2)->text(), QStringLiteral("0"));  // starts with the first choice
        QVERIFY(d.setChoices(2, {QStringLiteral("2x"), QStringLiteral("5x")}, {{QStringLiteral("2")}, {QStringLiteral("5")}},
                             &error));
        t->item(2, 5)->setCheckState(Qt::Checked);  // Speed: people can type it

        auto made = d.spec(&error);
        QVERIFY2(made, qPrintable(error));
        QCOMPARE(made->cheats.size(), std::size_t{2});
        const auto& flyCheat = made->cheats[0];
        QCOMPARE(flyCheat.name, std::string("Fly"));
        QCOMPARE(flyCheat.values.size(), std::size_t{2});
        QCOMPARE(flyCheat.values[1].label, std::string("Extra jumps"));
        QCOMPARE(flyCheat.choices.size(), std::size_t{2});
        QCOMPARE(flyCheat.choices[1].label, std::string("Slow fall"));
        float slow = 0;
        std::memcpy(&slow, flyCheat.choices[1].bytes[0].data(), 4);
        QCOMPARE(slow, -60.0f);
        float start = 1;
        std::memcpy(&start, flyCheat.values[0].bytes.data(), 4);
        QCOMPARE(start, 0.0f);
        QVERIFY(made->cheats[1].values[0].editable);
        QVERIFY(!flyCheat.values[0].editable);
        QCOMPARE(made->cheats[1].choices.size(), std::size_t{2});

        // Combining Speed in too: Fly's choices were made for two values, so export says so.
        QVERIFY(d.combine({0, 1, 2}, QStringLiteral("Fly"), &error));
        QVERIFY(!d.spec(&error));
        QVERIFY2(error.contains(QStringLiteral("Choices")), qPrintable(error));
        d.separate({2});
        QCOMPARE(t->item(2, 0)->text(), QStringLiteral("Speed"));
        QVERIFY2(d.spec(&error), qPrintable(error));
        QVERIFY(d.setChoices(0, {}, {}, &error));  // no choices
        QVERIFY(d.spec(&error)->cheats[0].choices.empty());

        // Game functions: one set of arguments just runs; several are choices.
        const int give = d.setGameFunction({QStringLiteral("Give gold"), QStringLiteral("Game.GameManager:AddGold"),
                                            {QStringLiteral("Some"), QStringLiteral("Lots")},
                                            {{QStringLiteral("10")}, {QStringLiteral("1000")}}});
        QCOMPARE(t->item(give, 1)->text(), QStringLiteral("Game function"));
        QVERIFY(!t->item(give, 3)->text().isEmpty());  // it gets a hotkey
        const int greet = d.setGameFunction({QStringLiteral("Greet"), QStringLiteral("Game.GameManager:Greet"), {QString()},
                                             {{QStringLiteral("Gnome")}}});
        QCOMPARE(t->item(greet, 2)->text(), QStringLiteral("Greet(Gnome)"));
        made = d.spec(&error);
        QVERIFY2(made, qPrintable(error));
        const auto& giveCheat = made->cheats[made->cheats.size() - 2];
        QVERIFY(giveCheat.kind == mmod::trainer::Cheat::Kind::Call);
        QCOMPARE(giveCheat.method, std::string("Game.GameManager:AddGold"));
        QCOMPARE(giveCheat.arguments, std::vector<std::string>{"10"});
        QCOMPARE(giveCheat.choices.size(), std::size_t{2});
        QCOMPARE(giveCheat.choices[1].label, std::string("Lots"));
        QCOMPARE(giveCheat.choices[1].arguments, std::vector<std::string>{"1000"});
        QVERIFY(made->cheats.back().choices.empty());
        // Changed in place.
        QCOMPARE(d.setGameFunction({QStringLiteral("Greet"), QStringLiteral("Game.GameManager:Greet"), {QString()},
                                    {{QStringLiteral("Elf")}}},
                                   greet),
                 greet);
        QCOMPARE(t->item(greet, 2)->text(), QStringLiteral("Greet(Elf)"));

        // Everything set up here comes back in a new dialog (kept in the project): names (so
        // combined cheats), values, ticks, hotkeys, Put back, Can change, choices, game functions.
        QVERIFY(d.combine({0, 1}, QStringLiteral("Fly"), &error));
        QVERIFY(d.setChoices(0, {QStringLiteral("Hover"), QStringLiteral("Slow fall")},
                             {{QStringLiteral("0"), QStringLiteral("99")}, {QStringLiteral("-60"), QStringLiteral("99")}}, &error));
        t->item(0, 4)->setCheckState(Qt::Checked);  // Put back
        t->item(0, 3)->setText(QStringLiteral("Ctrl+Shift+4"));
        const auto wanted = d.spec(&error);
        QVERIFY2(wanted, qPrintable(error));
        const QJsonObject saved = d.settings();
        mmod::app::ExportTrainerDialog again(m, {}, QStringLiteral("Game.exe"));
        again.applySettings(saved);
        const auto got = again.spec(&error);
        QVERIFY2(got, qPrintable(error));
        QCOMPARE(got->cheats.size(), wanted->cheats.size());
        for (std::size_t i = 0; i < got->cheats.size(); ++i) {
            const auto& a = got->cheats[i];
            const auto& b = wanted->cheats[i];
            QCOMPARE(a.name, b.name);
            QCOMPARE(a.hotkey, b.hotkey);
            QCOMPARE(a.values.size(), b.values.size());
            for (std::size_t v = 0; v < a.values.size(); ++v) {
                QVERIFY(a.values[v].bytes == b.values[v].bytes);
                QCOMPARE(a.values[v].restore, b.values[v].restore);
                QCOMPARE(a.values[v].editable, b.values[v].editable);
            }
            QCOMPARE(a.choices.size(), b.choices.size());
            for (std::size_t k = 0; k < a.choices.size(); ++k) {
                QCOMPARE(a.choices[k].label, b.choices[k].label);
                QVERIFY(a.choices[k].bytes == b.choices[k].bytes);
                QVERIFY(a.choices[k].arguments == b.choices[k].arguments);
            }
            QCOMPARE(a.method, b.method);
        }
        QCOMPARE(again.settings(), saved);

        // An address list entry that's gone takes its settings (and its cheat's choices) with it.
        mmod::app::AddressListModel fewer;
        fewer.addEntry(m.entry(2));  // Speed only
        mmod::app::ExportTrainerDialog third(fewer, {}, QStringLiteral("Game.exe"));
        third.applySettings(saved);
        const auto rest = third.spec(&error);
        QVERIFY2(rest, qPrintable(error));
        QCOMPARE(rest->cheats.front().name, std::string("Speed"));
        QCOMPARE(rest->cheats.front().choices.size(), std::size_t{2});  // Speed's own choices still fit

        // Backup chains: kept in the project and passed on to the trainer.
        mmod::app::AddressListModel withBackups;
        withBackups.addEntry(m.entry(2));
        const QList<mmod::PointerPath> backups{{L"Game.exe", 0x1A2C0, {0x30, 0x7C}}, {L"Other.dll", 0x88, {0x10, -8}, "8B 0D ** ** ** ** 85 C9"}};
        withBackups.setBackups(0, backups);
        mmod::app::AddressListModel loaded;
        QString problem;
        QVERIFY2(loaded.fromJson(withBackups.toJson(), &problem), qPrintable(problem));
        QCOMPARE(loaded.entry(0).backups, backups);  // signatures too
        QCOMPARE(loaded.entry(0).backups[1].signature, std::string("8B 0D ** ** ** ** 85 C9"));
        mmod::app::ExportTrainerDialog fourth(loaded, {}, QStringLiteral("Game.exe"));
        const auto carried = fourth.spec(&error);
        QVERIFY2(carried, qPrintable(error));
        QCOMPARE(carried->cheats.front().values.front().backups.size(), std::size_t{2});
        QVERIFY(carried->cheats.front().values.front().backups[1] == backups[1]);
    }

    // Written as a copy of MMOD-Trainer.exe with the cheats at the end.
    QVERIFY2(QFileInfo::exists(mmod::app::ExportTrainerDialog::runtimePath()), "MMOD-Trainer.exe wasn't built");
    QTemporaryDir dir;
    const QString out = dir.filePath(QStringLiteral("Game trainer.exe"));
    QVERIFY2(dialog.exportTo(out, &error), qPrintable(error));
    std::string problem;
    const auto back = mmod::trainer::embedded_spec(out.toStdWString(), &problem);
    QVERIFY2(back, problem.c_str());
    QCOMPARE(back->title, std::string("Game trainer"));
    QCOMPARE(back->process, std::wstring(L"Game.exe"));
    QCOMPARE(back->cheats.size(), std::size_t{3});
    QVERIFY(QFileInfo(out).size() > QFileInfo(mmod::app::ExportTrainerDialog::runtimePath()).size());

    // A key a script listens for itself (Save spot's F6 and F7) isn't given to a cheat: one press would do
    // both. A script listed later takes its key back; typing it in is refused.
    {
        auto lua = [](const QString& name, const QString& text) {
            return mmod::app::ScriptsPanel::Script{name, text, false, true};
        };
        QList<mmod::app::ScriptsPanel::Script> keyed;
        for (int i = 1; i <= 7; ++i) keyed << lua(QStringLiteral("Cheat %1").arg(i), QStringLiteral("print(1)"));
        keyed << lua(QStringLiteral("Pause"), QStringLiteral("createHotkey('F8', function() end)"))
              << lua(QStringLiteral("Later"), QStringLiteral("createHotkey( \"f2\" , function() end)"));
        mmod::app::AddressListModel none;
        mmod::app::ExportTrainerDialog d(none, keyed, QStringLiteral("Game.exe"));
        auto* t = d.findChild<QTableWidget*>(QStringLiteral("trainerCheats"));
        QVERIFY(t);
        QCOMPARE(t->rowCount(), 9);
        QCOMPARE(t->item(0, 3)->text(), QStringLiteral("F1"));
        QCOMPARE(t->item(1, 3)->text(), QStringLiteral("F10"));  // gave F2 to Later's own key
        QCOMPARE(t->item(6, 3)->text(), QStringLiteral("F7"));
        QCOMPARE(t->item(7, 3)->text(), QStringLiteral("F9"));   // not F8
        QCOMPARE(t->item(8, 3)->text(), QStringLiteral("F11"));
        QString why;
        QVERIFY2(d.spec(&why), qPrintable(why));
        t->item(0, 3)->setText(QStringLiteral("F8"));
        QVERIFY(!d.spec(&why));
        QVERIFY2(why.contains(QStringLiteral("Pause uses the key F8 itself")), qPrintable(why));
    }

    // Ready-made Unreal cheats (Add a ready-made cheat…) become Lua cheats that undo themselves.
    {
        mmod::app::ExportTrainerDialog ready(model, {}, QStringLiteral("Game.exe"));
        ready.addFlyCheat(true);
        ready.addConsoleCheat(QStringLiteral("FPS"), QStringLiteral("stat fps"), QStringLiteral("stat fps"));
        ready.addTeleportCheat(QStringLiteral("Home"), 1.5, -2, 300);
        QString why;
        const auto made = ready.spec(&why);
        QVERIFY2(made, qPrintable(why));
        QStringList scriptsMade;
        for (const auto& c : made->cheats) {
            if (c.kind == mmod::trainer::Cheat::Kind::Lua) scriptsMade << QString::fromStdString(c.script);
        }
        QCOMPARE(scriptsMade.size(), 3);
        QVERIFY(scriptsMade[0].contains(QStringLiteral("unreal.fly(true, true)")) && scriptsMade[0].contains(QStringLiteral("onDisable")));
        QVERIFY(scriptsMade[1].contains(QStringLiteral("unreal.console(\"stat fps\")")));
        QVERIFY(scriptsMade[2].contains(QStringLiteral("unreal.teleport(1.5, -2, 300)")));
        QVERIFY(ready.unsupported().isEmpty());
        // Kept with the trainer's setup: the next export has them again.
        mmod::app::ExportTrainerDialog next(model, {}, QStringLiteral("Game.exe"));
        next.applySettings(ready.settings());
        const auto again = next.spec(&why);
        QVERIFY2(again, qPrintable(why));
        int lua = 0;
        for (const auto& c : again->cheats) lua += c.kind == mmod::trainer::Cheat::Kind::Lua ? 1 : 0;
        QCOMPARE(lua, 3);
        // A teleport spot from a level checks the level first.
        next.addTeleportCheat(QStringLiteral("Cave"), 1, 2, 3, QStringLiteral("Map_Cave"));
        const auto withLevel = next.spec(&why);
        QVERIFY(withLevel);
        QVERIFY(QString::fromStdString(withLevel->cheats.back().script).contains(QStringLiteral("unreal.level() ~= \"Map_Cave\"")));
    }
}

void MainWindowTest::cleanupTestCase() {
    if (target_.state() != QProcess::NotRunning) {
        target_.kill();
        target_.waitForFinished(5000);
    }
}

void MainWindowTest::screenshot(QWidget* widget, const QString& name) {
    const QString dir = qEnvironmentVariable("MMOD_SCREENSHOT_DIR");
    if (dir.isEmpty()) return;
    QDir().mkpath(dir);
    QTest::qWait(150);  // let pending paints finish
    QVERIFY(widget->grab().save(QDir(dir).filePath(name + QStringLiteral(".png"))));
}

namespace {

double luminance(QColor c) {
    auto channel = [](double v) { v /= 255.0; return v <= 0.03928 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
    return 0.2126 * channel(c.red()) + 0.7152 * channel(c.green()) + 0.0722 * channel(c.blue());
}

// Contrast (WCAG ratio, 1 to 21) between the most common colour in `rect` (the background) and
// the colour that differs most from it (the text).
double textContrast(const QImage& image, QRect rect) {
    rect &= image.rect();
    QHash<QRgb, int> counts;
    for (int y = rect.top(); y <= rect.bottom(); ++y) {
        for (int x = rect.left(); x <= rect.right(); ++x) ++counts[image.pixel(x, y) | 0xFF000000u];
    }
    QRgb background = 0;
    int most = 0;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        if (it.value() > most) {
            most = it.value();
            background = it.key();
        }
    }
    const double lb = luminance(QColor::fromRgb(background));
    double best = 1;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        const double lt = luminance(QColor::fromRgb(it.key()));
        best = std::max(best, (std::max(lb, lt) + 0.05) / (std::min(lb, lt) + 0.05));
    }
    return best;
}

}  // namespace

// The item under the mouse in drop-down lists and menus stays readable in every theme.
void MainWindowTest::hoveredItemsReadable() {
    for (const QString id : {"fusion-dark", "fusion-light", "midnight", "ember"}) {
        mmod::app::applyTheme(id);
        QComboBox combo;
        combo.addItems({QStringLiteral("Exact value"), QStringLiteral("Bigger than"), QStringLiteral("Unknown value")});
        combo.resize(220, 30);
        combo.show();
        QVERIFY(QTest::qWaitForWindowExposed(&combo));
        combo.showPopup();
        auto* view = combo.view();
        QTRY_VERIFY(view->isVisible());
        const QModelIndex hovered = view->model()->index(1, 0);
        view->setCurrentIndex(hovered);
        QTest::mouseMove(view->viewport(), view->visualRect(hovered).center());
        QTest::qWait(50);
        const double comboContrast = textContrast(view->viewport()->grab().toImage(), view->visualRect(hovered));
        QVERIFY2(comboContrast >= 3.0, qPrintable(QStringLiteral("%1 drop-down: contrast %2").arg(id).arg(comboContrast)));
        combo.hidePopup();

        QMenu menu;
        menu.addAction(QStringLiteral("Open project"));
        QAction* active = menu.addAction(QStringLiteral("Save project"));
        menu.addAction(QStringLiteral("Quit"));
        menu.popup(QPoint(100, 100));
        QTRY_VERIFY(menu.isVisible());
        menu.setActiveAction(active);
        QTest::qWait(50);
        const double menuContrast = textContrast(menu.grab().toImage(), menu.actionGeometry(active));
        QVERIFY2(menuContrast >= 3.0, qPrintable(QStringLiteral("%1 menu: contrast %2").arg(id).arg(menuContrast)));
        menu.close();
    }
    mmod::app::applyTheme(mmod::app::defaultThemeId());
}

QTEST_MAIN(MainWindowTest)
#include "test_main_window.moc"
