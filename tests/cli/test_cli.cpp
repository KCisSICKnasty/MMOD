// mmod-cli and its MCP server, run as real processes against MMOD-TestTarget.exe (with its fake
// Unreal player). Uses its own pipe name so it never touches a service the user is running.

#include <QFileInfo>
#include <QImage>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest>

#include <mmod/core/trainer.hpp>
#include <mmod/core/mono.hpp>
#include <mmod/core/pointer.hpp>
#include <mmod/core/process.hpp>

#include "ai/toolbox.hpp"
#include <mmod/core/helper.hpp>

#include "service/session.hpp"

namespace {

struct Run {
    int exit = -1;
    QString out;
    QString err;
};

Run cli(const QStringList& args) {
    QProcess p;
    p.start(QStringLiteral(MMOD_CLI_PATH), args);
    p.waitForFinished(120000);
    return {p.exitCode(), QString::fromUtf8(p.readAllStandardOutput()).trimmed(),
            QString::fromUtf8(p.readAllStandardError()).trimmed()};
}

QSet<QString> names(const QJsonArray& tools) {
    QSet<QString> out;
    for (const auto& t : tools) out.insert(t.toObject().value("name").toString());
    return out;
}

}  // namespace

class CliTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void offlineCommandsAndParity();
    void sessionAcrossCommands();
    void serviceLeavesOutputAlone();
    void stopHungerDraining();
    void usageAndErrors();
    void pointerChains();
    void unityGame();
    void unityIl2cppGame();
    void godotGame();
    void crashReport();
    void dumpGame();
    void programFiles();
    void putBackGameFiles();
    void modFolders();
    void mcpServer();
    void exportTrainer();  // last: it leaves a session of its own
    void cleanupTestCase();

private:
    QProcess target_;
    std::uint32_t pid_ = 0;
    QTemporaryDir backups_;  // MMOD's backups of game files (MMOD_GAME_BACKUP_DIR), not the user's
    mmod::Address unrealHealthAt_ = 0;
    mmod::Address hungerAt_ = 0;
    mmod::Address hungerCode_ = 0;
};

void CliTest::initTestCase() {
    qputenv("MMOD_PIPE", QStringLiteral("mmod-test-%1").arg(QCoreApplication::applicationPid()).toUtf8());
    qputenv("MMOD_HEADLESS", "1");  // these tests cover the hidden service; test_agent_window covers the window
    QVERIFY(backups_.isValid());
    qputenv("MMOD_GAME_BACKUP_DIR", QDir::toNativeSeparators(backups_.path()).toUtf8());
    qputenv("MMOD_MODS_DIR", QDir::toNativeSeparators(backups_.filePath("Mods")).toUtf8());
    target_.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {});
    QVERIFY(target_.waitForStarted(5000));
    pid_ = static_cast<std::uint32_t>(target_.processId());
    const QRegularExpression line(QStringLiteral(R"(unreal health \(float\)\s+[\d.]+\s+at 0x([0-9A-Fa-f]+))"));
    QString output;
    for (int i = 0; i < 50 && !line.match(output).hasMatch(); ++i) {
        target_.waitForReadyRead(100);
        output += QString::fromLocal8Bit(target_.readAllStandardOutput());
    }
    const auto match = line.match(output);
    QVERIFY2(match.hasMatch(), qPrintable(output));
    unrealHealthAt_ = static_cast<mmod::Address>(match.captured(1).toULongLong(nullptr, 16));
    const auto hunger = QRegularExpression(QStringLiteral(R"(hunger\s+\(int32\)\s+-?\d+\s+at 0x([0-9A-Fa-f]+).*code at 0x([0-9A-Fa-f]+))"))
                            .match(output);
    QVERIFY2(hunger.hasMatch(), qPrintable(output));
    hungerAt_ = static_cast<mmod::Address>(hunger.captured(1).toULongLong(nullptr, 16));
    hungerCode_ = static_cast<mmod::Address>(hunger.captured(2).toULongLong(nullptr, 16));
}

// The whole "stop hunger from draining" flow an agent would run: watch, read the code, disable
// the instruction, check, undo.
void CliTest::stopHungerDraining() {
    auto process = mmod::Process::open(pid_);
    auto drains = [&] {
        const auto a = process.read<std::int32_t>(hungerAt_).value_or(0);
        QTest::qWait(250);
        return process.read<std::int32_t>(hungerAt_).value_or(0) < a;
    };
    const QString hunger = QString::number(hungerAt_, 16);
    cli({"stop"});  // a fresh session: earlier tests left a project with a frozen value open
    QVERIFY(cli({"attach", QString::number(pid_)}).exit == 0);

    Run r = cli({"read_memory", hunger, "length=16"});
    QVERIFY2(r.exit == 0 && r.out.contains("16 bytes at"), qPrintable(r.out + r.err));

    // The data dissector: an Unreal object by its fields; a plain address guessed, and watched.
    r = cli({"dissect", "player"});
    QVERIFY2(r.exit == 0 && r.out.contains("layout: BP_TestCharacter_C") && r.out.contains("0x0400 Health: FloatProperty = ") &&
                 r.out.contains("0x0440 Speeds: MapProperty = 3 items"),
             qPrintable(r.out + r.err));
    r = cli({"dissect", "world.OwningGameInstance"});  // an object field: the object it points to
    QVERIFY2(r.exit == 0 && r.out.contains("layout: GameInstance") && r.out.contains("LocalPlayers"), qPrintable(r.out + r.err));
    r = cli({"watch_changes", hunger, "seconds=1", "size=16"});
    QVERIFY2(r.exit == 0 && r.out.contains("1 field(s) changed") && r.out.contains("0x0000 field_0x0:"), qPrintable(r.out + r.err));

    // Assembler and scripts: assemble, template, check, run (enable), undo (runs [DISABLE]).
    r = cli({"assemble", "mov dword ptr [rcx], #100\nret"});
    QVERIFY2(r.exit == 0 && r.out.contains("7 bytes at") && r.out.contains("C7 01 64 00 00 00 C3"), qPrintable(r.out + r.err));
    r = cli({"injection_template", QString::number(hungerCode_, 16)});
    QVERIFY2(r.exit == 0 && r.out.contains("[ENABLE]") && r.out.contains("dealloc(newmem)"), qPrintable(r.out + r.err));
    QString script = r.out;
    script.replace("// Your code here: it runs before the original code.", "mov dword ptr [rcx], #4242");
    r = cli({"check_script", script});
    QVERIFY2(r.exit == 0 && r.out.startsWith("OK."), qPrintable(r.out + r.err));
    QVERIFY(drains());
    r = cli({"check_script", "alloc(m, 10)\nm:\n  jmp nowhere\n"});
    QVERIFY2(r.exit == 1 && r.err.contains("Line 3"), qPrintable(r.out + r.err));
    r = cli({"run_script", script, "Pin hunger", "Testing an injection"});
    QVERIFY2(r.exit == 0 && r.out.contains("part of \"Pin hunger\" ran"), qPrintable(r.out + r.err));
    QTest::qWait(100);
    QCOMPARE(process.read<std::int32_t>(hungerAt_).value_or(0), 4241);
    QVERIFY(!drains());
    r = cli({"undo"});
    QVERIFY2(r.exit == 0 && r.out.contains("Pin hunger"), qPrintable(r.out + r.err));
    QVERIFY(drains());

    // A value changed by Blueprint script: watch_access names the Blueprint function.
    r = cli({"unreal_find_objects", "BP_Survival_C_0"});
    const auto object = QRegularExpression(QStringLiteral(R"((object:\d+)\s+\S*BP_Survival_C_0)")).match(r.out);
    QVERIFY2(object.hasMatch(), qPrintable(r.out + r.err));
    r = cli({"watch_access", object.captured(1) + ".Thirst", "seconds=1"});
    QVERIFY2(r.exit == 0 && r.out.contains("Blueprint: BP_Survival_C.UpdateThirst"), qPrintable(r.out + r.err));

    // Game speed (Unreal time dilation): set, shown in the context, undone.
    r = cli({"set_game_speed", "2", "Testing the speed"});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    const Run context = cli({"get_context"});
    QVERIFY2(context.out.contains("Game speed: 2x"), qPrintable(context.out + context.err));
    QVERIFY(cli({"undo"}).exit == 0);
    QVERIFY(cli({"get_context"}).out.contains("Game speed: 1x"));
    // Only the character's speed.
    r = cli({"set_game_speed", "2", "Testing the character's speed", "method=character"});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    const Run characterContext = cli({"get_context"});
    QVERIFY2(characterContext.out.contains("Character speed: 2x") && characterContext.out.contains("Game speed: 1x"),
             qPrintable(characterContext.out + characterContext.err));
    QVERIFY(cli({"undo"}).exit == 0);
    QVERIFY(cli({"get_context"}).out.contains("Character speed: 1x"));

    // The anti-cheat check is in the context, and the in-game helper loads, answers and goes again.
    QVERIFY(cli({"get_context"}).out.contains("Anti-cheat: None found."));
    r = cli({"test_helper", "Testing the in-game helper"});
    QVERIFY2(r.exit == 0 && r.out.contains(QStringLiteral("answered (pong %1 ").arg(mmod::kHelperProtocol)), qPrintable(r.out + r.err));

    // The speedhack: set, shown in the context, undone.
    r = cli({"set_game_speed", "2", "Testing the speedhack", "method=clock"});
    QVERIFY2(r.exit == 0 && r.out.contains("clocks run at 2x"), qPrintable(r.out + r.err));
    QVERIFY(cli({"get_context"}).out.contains("Game clock (speedhack): 2x"));
    r = cli({"undo"});
    QVERIFY2(r.exit == 0 && r.out.contains("game clock speed 2x"), qPrintable(r.out + r.err));
    QVERIFY(cli({"get_context"}).out.contains("Game clock (speedhack): 1x"));

    // Lua: checked, run (its output comes back; its timer keeps running between commands), undone.
    r = cli({"check_lua", "print(1)\nif then"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("Line 2"), qPrintable(r.out + r.err));
    QVERIFY(cli({"check_lua", "print(1)"}).out.contains("syntax is fine"));
    const QString healthBefore = cli({"read_value", "player.Health"}).out.trimmed();
    r = cli({"run_lua",
             "print('health', unreal.read('player.Health'))\n"
             "createTimer(10, function() unreal.object('player').Health = 5 end)",
             "Lua test", "Testing Lua"});
    QVERIFY2(r.exit == 0 && r.out.contains("Output:") && r.out.contains("health\t") &&r.out.contains("keep running"), qPrintable(r.out + r.err));
    QTest::qWait(200);
    QVERIFY2(cli({"read_value", "player.Health"}).out.contains("= 5 (float)"), qPrintable(cli({"read_value", "player.Health"}).out));
    QVERIFY(cli({"get_context"}).out.contains("Lua scripts with timers or hotkeys running: Lua test"));
    r = cli({"run_lua", "local x = 1\nerror('on purpose')", "Lua error", "Testing errors"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("at line 2: on purpose"), qPrintable(r.out + r.err));
    r = cli({"undo"});
    QVERIFY2(r.exit == 0 && r.out.contains("Lua script Lua test"), qPrintable(r.out + r.err));
    QCOMPARE(cli({"read_value", "player.Health"}).out.trimmed(), healthBefore);
    QVERIFY(!cli({"get_context"}).out.contains("Lua scripts with timers"));

    // A script that fails after enabling an Auto Assembler script can still be undone.
    r = cli({"run_lua",
             "assert(autoAssemble('[ENABLE]\\nalloc(clilua, 16)\\nregistersymbol(clilua)\\n"
             "[DISABLE]\\nunregistersymbol(clilua)\\ndealloc(clilua)'))\nerror('oops')",
             "Lua AA", "Testing undo after an error"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("puts back what it changed"), qPrintable(r.out + r.err));
    QVERIFY2(cli({"undo"}).out.contains("Lua script Lua AA"), "no undo entry for the failed script");
    r = cli({"run_lua", "print('symbol', getAddress('clilua'))", "Lua check", "Checking the symbol is gone"});
    QVERIFY2(r.out.contains("symbol\tnil"), qPrintable(r.out));
    QVERIFY(cli({"undo"}).exit == 0);

    // Address list changes from Lua are undone too.
    r = cli({"run_lua", "addressList.add('player.Health', '', 'Lua HP')\naddressList.setFrozen('Lua HP', true)",
             "Lua list", "Testing address list undo"});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    QVERIFY(cli({"get_context"}).out.contains("Lua HP"));
    QVERIFY(cli({"undo"}).exit == 0);
    QVERIFY(!cli({"get_context"}).out.contains("Lua HP"));

    r = cli({"disassemble", QString::number(hungerCode_, 16), "count=12"});
    QVERIFY2(r.exit == 0 && r.out.contains("MMOD-TestTarget.exe+0x") && r.out.contains("dword ptr [rcx]"), qPrintable(r.out + r.err));

    QVERIFY(drains());
    r = cli({"watch_access", hunger, "seconds=1"});
    QVERIFY2(r.exit == 0 && r.out.contains("from 1 instruction"), qPrintable(r.out + r.err));
    // "  0x... (MMOD-TestTarget.exe+0x1234)  50x  mov dword ptr [rcx], eax"
    const auto hit = QRegularExpression(QStringLiteral(R"(\((MMOD-TestTarget\.exe\+0x[0-9A-F]+)\)\s+\d+x)")).match(r.out);
    QVERIFY2(hit.hasMatch(), qPrintable(r.out));
    QVERIFY(drains());  // the watch detached cleanly

    // Strings, and the code that uses one (the window title).
    r = cli({"find_strings", "text=MMOD test target"});
    const auto titleLine = QRegularExpression(QStringLiteral(R"(\((MMOD-TestTarget\.exe\+0x[0-9A-F]+)\)  L"MMOD test target")")).match(r.out);
    QVERIFY2(r.exit == 0 && titleLine.hasMatch(), qPrintable(r.out + r.err));
    r = cli({"find_references", titleLine.captured(1)});
    QVERIFY2(r.exit == 0 && r.out.contains("address  lea"), qPrintable(r.out + r.err));
    // Code outside every module (here the hunger value on the heap) can't be searched for callers.
    r = cli({"find_references", hunger});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("isn't in any module"), qPrintable(r.out + r.err));
    // Who calls the hunger code.
    r = cli({"find_references", hit.captured(1)});
    QVERIFY2(r.exit != 0 || r.out.contains("refer to") || r.out.contains("No code"), qPrintable(r.out + r.err));

    // A name for it, used by decompile and in addresses.
    r = cli({"name_function", hit.captured(1), "DrainHunger", "note=takes 1 off hunger"});
    QVERIFY2(r.exit == 0 && r.out.contains("\"DrainHunger\""), qPrintable(r.out + r.err));

    // The code that writes, decompiled: one line that takes 1 off.
    r = cli({"decompile", hit.captured(1)});
    QVERIFY2(r.exit == 0 && r.out.contains("+ -1;") && r.out.contains("starting at") && r.out.contains("DrainHunger(") &&
                 r.out.contains("// Note: takes 1 off hunger"),
             qPrintable(r.out + r.err));

    r = cli({"disable_instruction", hit.captured(1), "Stop hunger draining"});
    QVERIFY2(r.exit == 0 && r.out.contains("is disabled"), qPrintable(r.out + r.err));
    QVERIFY(!drains());
    r = cli({"disassemble", hit.captured(1), "count=1"});
    QVERIFY2(r.out.contains("nop"), qPrintable(r.out));

    QCOMPARE(cli({"undo"}).exit, 0);
    QVERIFY(drains());
    QCOMPARE(cli({"detach"}).exit, 0);
    cli({"stop"});
}

void CliTest::offlineCommandsAndParity() {
    // `tools --json` lists exactly the session's tools, which include every assistant tool.
    const Run tools = cli({"tools", "--json"});
    QCOMPARE(tools.exit, 0);
    const QJsonArray listed = QJsonDocument::fromJson(tools.out.toUtf8()).array();
    QCOMPARE(names(listed), names(mmod::app::service::Session::allToolDefinitions()));
    for (const QString& n : names(mmod::app::ai::Toolbox::definitions())) {
        QVERIFY2(names(listed).contains(n), qPrintable("assistant tool missing from the CLI: " + n));
    }
    for (const auto& t : listed) {
        const QJsonObject o = t.toObject();
        QVERIFY2(!o.value("description").toString().isEmpty(), qPrintable(o.value("name").toString()));
        QCOMPARE(o.value("input_schema").toObject().value("type").toString(), QStringLiteral("object"));
    }

    const Run help = cli({"help"});
    QCOMPARE(help.exit, 0);
    QVERIFY(help.out.contains("mmod-cli unreal_describe <path>"));
    const Run toolHelp = cli({"help", "describe"});
    QCOMPARE(toolHelp.exit, 0);
    QVERIFY(toolHelp.out.contains("filter (string)"));

    const Run docs = cli({"docs"});
    QCOMPARE(docs.exit, 0);
    for (const QString& n : names(listed)) QVERIFY2(docs.out.contains("### " + n), qPrintable(n));
}

// export_trainer: a trainer EXE from a .lua file (named and given a hotkey by its comments) and a
// value cheat given as JSON (a game path, kept as a pointer chain).
void CliTest::exportTrainer() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString lua = dir.filePath(QStringLiteral("godmode.lua"));
    {
        QFile f(lua);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("-- name: God mode\n-- hotkey: F5\nunreal.write('player.Health', 100)\n");
    }
    const QString exe = dir.filePath(QStringLiteral("TestTarget trainer.exe"));
    cli({"stop"});  // a fresh session
    Run r = cli({"attach", QString::number(pid_)});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    r = cli({"export_trainer", exe, "Testing the trainer export", "lua_files=" + lua,
             QStringLiteral("cheats=[{\"name\":\"Infinite ammo\",\"hotkey\":\"F6\",\"target\":\"player.Ammo\",\"value\":\"99\"}]")});
    QVERIFY2(r.exit == 0 && r.out.contains("God mode (F5)") && r.out.contains("Infinite ammo (F6)"), qPrintable(r.out + r.err));
    QVERIFY(QFileInfo::exists(exe));
    std::string error;
    const auto spec = mmod::trainer::embedded_spec(exe.toStdWString(), &error);
    QVERIFY2(spec.has_value(), error.c_str());
    QCOMPARE(spec->process, std::wstring(L"MMOD-TestTarget.exe"));
    QCOMPARE(static_cast<int>(spec->cheats.size()), 2);
    QCOMPARE(spec->cheats[0].kind, mmod::trainer::Cheat::Kind::Value);
    QCOMPARE(spec->cheats[0].hotkey, std::string("F6"));
    QVERIFY(spec->cheats[0].values.at(0).path.module.size() > 0);  // a chain from the game, not an address
    QCOMPARE(spec->cheats[1].kind, mmod::trainer::Cheat::Kind::Lua);
    QCOMPARE(spec->cheats[1].name, std::string("God mode"));
    QCOMPARE(spec->cheats[1].hotkey, std::string("F5"));
    // The cheat library: listed, each of MMOD's own runs in the game (and stops again), and a
    // trainer takes them by name.
    r = cli({"cheat_library"});
    QVERIFY2(r.exit == 0 && r.out.contains("Super jump") && r.out.contains("Slow motion"), qPrintable(r.out + r.err));
    for (const QString& name : {QStringLiteral("Fly"), QStringLiteral("Slow motion"), QStringLiteral("Double speed"),
                                QStringLiteral("Fast character"), QStringLiteral("Super jump"), QStringLiteral("Gravity"),
                                QStringLiteral("Many jumps"), QStringLiteral("No damage"), QStringLiteral("Save spot and go back"),
                                QStringLiteral("Show FPS")}) {
        r = cli({"cheat_library", "name=" + name});
        QVERIFY2(r.exit == 0, qPrintable(name + ": " + r.out + r.err));
        const QString script = r.out.section('\n', 1);
        r = cli({"run_lua", script, name, "Testing the cheat library"});
        QVERIFY2(r.exit == 0 && !r.out.contains("error", Qt::CaseInsensitive), qPrintable(name + ": " + r.out + r.err));
        QVERIFY2(cli({"undo"}).exit == 0, qPrintable(name));
    }
    // Each put back what it changed (No damage: only its own bit of the byte).
    r = cli({"run_lua",
             "print(unreal.read('player.CharacterMovement.GravityScale'), unreal.read('player.JumpMaxCount'), "
             "unreal.read('player.bCanBeDamaged'))",
             "Put back", "Testing the cheat library"});
    QVERIFY2(r.exit == 0 && r.out.contains("1.0\t1\ttrue"), qPrintable(r.out + r.err));
    const QString fromLibrary = dir.filePath(QStringLiteral("library trainer.exe"));
    r = cli({"export_trainer", fromLibrary, "Testing", "library=Super jump", "library=Gravity"});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    const auto librarySpec = mmod::trainer::embedded_spec(fromLibrary.toStdWString(), &error);
    QVERIFY(librarySpec && librarySpec->cheats.size() == 2);

    // An existing file isn't overwritten; no cheats is refused.
    r = cli({"export_trainer", exe, "Again", "lua_files=" + lua});
    QVERIFY(r.exit != 0 && (r.out + r.err).contains("already there"));
    r = cli({"export_trainer", dir.filePath(QStringLiteral("empty.exe")), "Nothing"});
    QVERIFY(r.exit != 0 && (r.out + r.err).contains("No cheats"));
    QVERIFY(cli({"detach"}).exit == 0);
}

// mmod-cli started from a shell that reads its output to the end (a pipe): when it starts MMOD's
// service, the service (which keeps running) mustn't hold that pipe, or the shell waits forever.
void CliTest::serviceLeavesOutputAlone() {
    const QByteArray pipe = qgetenv("MMOD_PIPE");
    qputenv("MMOD_PIPE", pipe + "-fresh");  // a service of its own, started by this command
    QProcess shell;
    shell.setProgram(QStringLiteral("cmd.exe"));
    shell.setNativeArguments(QStringLiteral("/d /c \"\"%1\" status | more\"").arg(QDir::toNativeSeparators(QStringLiteral(MMOD_CLI_PATH))));
    shell.start();
    const bool finished = shell.waitForFinished(20000);
    if (!finished) shell.kill();
    const QString out = QString::fromUtf8(shell.readAllStandardOutput());
    cli({"stop"});
    qputenv("MMOD_PIPE", pipe);
    QVERIFY2(finished, "mmod-cli's output was still held open after it finished");
    QVERIFY2(out.contains("Not attached"), qPrintable(out));
}

void CliTest::sessionAcrossCommands() {
    auto process = mmod::Process::open(pid_);
    QVERIFY(process.write<float>(unrealHealthAt_, 87.5f));

    Run r = cli({"attach", QString::number(pid_)});
    QVERIFY2(r.exit == 0 && r.out.contains("Unreal Engine 5"), qPrintable(r.out + r.err));
    r = cli({"status"});
    QVERIFY2(r.out.contains("Attached to MMOD-TestTarget.exe") && r.out.contains("BP_TestCharacter_C_0"), qPrintable(r.out));
    QVERIFY(r.out.contains("apply directly"));

    // Diagnose: what works here and why not.
    r = cli({"diagnose"});
    QVERIFY2(r.exit == 0 && r.out.contains("Works here:") && r.out.contains("Fly, Through walls") &&
                 r.out.contains("Calling the engine (ProcessEvent found)") && r.out.contains("Anti-cheat: None"),
             qPrintable(r.out + r.err));

    // What changed: a snapshot, a change in the game, and the comparison.
    r = cli({"unreal_changes", "snapshot"});
    QVERIFY2(r.exit == 0 && r.out.contains("Snapshot taken"), qPrintable(r.out + r.err));
    QVERIFY(process.write<float>(unrealHealthAt_, 60.0f));
    r = cli({"unreal_changes", "compare"});
    QVERIFY2(r.exit == 0 && r.out.contains("player.Health: 87.5 -> 60"), qPrintable(r.out + r.err));
    QVERIFY(process.write<float>(unrealHealthAt_, 87.5f));

    r = cli({"describe", "player", "filter=health"});
    QVERIFY2(r.exit == 0 && r.out.contains("Health: Float = 87.5"), qPrintable(r.out + r.err));
    r = cli({"read", "player.Health"});
    QVERIFY2(r.out.contains("player.Health = 87.5"), qPrintable(r.out));
    r = cli({"read", "player.Health", "--json"});
    const QJsonObject json = QJsonDocument::fromJson(r.out.toUtf8()).object();
    QVERIFY(json.value("ok").toBool());
    QVERIFY(!json.value("is_error").toBool());
    QVERIFY(json.value("result").toString().contains("87.5"));

    // Writes apply directly; undo reverts.
    r = cli({"write", "player.Health", "250", "Testing"});
    QVERIFY2(r.exit == 0 && r.out.startsWith("Done:"), qPrintable(r.out + r.err));
    QCOMPARE(process.read<float>(unrealHealthAt_).value_or(-1), 250.0f);
    r = cli({"undo"});
    QCOMPARE(r.exit, 0);
    QCOMPARE(process.read<float>(unrealHealthAt_).value_or(-1), 87.5f);

    // A true/false in one bit of a byte (bGodMode, bit 1 of the byte 0x14 after Health; the other
    // bits are other bools): only its bit changes, held while frozen, and undo puts back only it.
    const mmod::Address godByte = unrealHealthAt_ + 0x14;
    const std::uint8_t godBefore = process.read<std::uint8_t>(godByte).value_or(0);
    QVERIFY(process.write<std::uint8_t>(godByte, 0x05));
    r = cli({"write", "player.bGodMode", "true", "Testing"});
    QVERIFY2(r.exit == 0 && r.out.contains("false") && r.out.contains("true"), qPrintable(r.out + r.err));
    QCOMPARE(process.read<std::uint8_t>(godByte).value_or(0), std::uint8_t{0x07});
    QVERIFY(process.write<std::uint8_t>(godByte, 0x0F));  // the game sets bit 3 meanwhile
    QCOMPARE(cli({"undo"}).exit, 0);
    QCOMPARE(process.read<std::uint8_t>(godByte).value_or(0), std::uint8_t{0x0D});
    r = cli({"freeze", "player.bGodMode", "God mode", "Testing", "value=true"});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    QVERIFY(process.write<std::uint8_t>(godByte, 0x08));  // the game clears it (and the others)
    QTRY_COMPARE_WITH_TIMEOUT(process.read<std::uint8_t>(godByte).value_or(0), std::uint8_t{0x0A}, 2000);
    QCOMPARE(cli({"undo"}).exit, 0);  // removes the frozen entry and puts its bit back (off)
    QCOMPARE(process.read<std::uint8_t>(godByte).value_or(0), std::uint8_t{0x08});
    QVERIFY(process.write<std::uint8_t>(godByte, godBefore));

    // Freezes are held by the service between commands.
    r = cli({"freeze", "player.Ammo", "Ammo", "Infinite ammo", "value=77"});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    const mmod::ModuleMap modules(process.modules());
    r = cli({"status"});
    QVERIFY2(r.out.contains("Ammo") && r.out.contains("frozen"), qPrintable(r.out));

    // Scans keep their results between commands too.
    r = cli({"scan_first", "int32", "exact", "value=77"});
    QVERIFY2(r.exit == 0 && QRegularExpression(R"(^[1-9]\d* matches)").match(r.out).hasMatch(), qPrintable(r.out + r.err));
    r = cli({"scan_next", "unchanged"});
    QVERIFY2(r.exit == 0 && r.out.contains("matches"), qPrintable(r.out + r.err));
    r = cli({"scan_results", "max_results=3"});
    QVERIFY2(r.out.contains(" = 77"), qPrintable(r.out));

    // Group scans: several values near each other; bad input is an error, not a crash.
    r = cli({"scan_first", "int32", "group", "value=4:77 4:78", "within=64"});
    QVERIFY2(r.exit == 0 && r.out.contains("matches"), qPrintable(r.out + r.err));
    r = cli({"scan_first", "int32", "group", "value=x:1 4:2"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("Unknown type"), qPrintable(r.out + r.err));
    r = cli({"scan_first", "int32", "group", "value=4:77"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("at least two"), qPrintable(r.out + r.err));
    r = cli({"scan_first", "int32", "exact", "value=77"});  // back to the scan the next checks use
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));

    // Unreal console commands run through the engine; online ones are refused; the missing
    // console is made (once).
    r = cli({"unreal_console", "command=stat fps", "reason=Test the console"});
    QVERIFY2(r.exit == 0 && r.out.contains("ran \"stat fps\""), qPrintable(r.out + r.err));
    r = cli({"unreal_console", "command=open 10.0.0.1", "reason=Test the refusal"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("single-player"), qPrintable(r.out + r.err));
    r = cli({"unreal_unlock_console", "reason=Test making the console"});
    QVERIFY2(r.exit == 0 && r.out.contains("Made the game's console"), qPrintable(r.out + r.err));
    r = cli({"unreal_unlock_console", "reason=Again"});
    QVERIFY2(r.exit == 0 && r.out.contains("has its console"), qPrintable(r.out + r.err));

    // Spawning: the classes that can be placed, one placed in front of the player, undo takes it out.
    r = cli({"unreal_spawn_classes", "filter=camera"});
    QVERIFY2(r.exit == 0 && r.out.contains("CameraActor"), qPrintable(r.out + r.err));
    r = cli({"unreal_spawn_classes", "filter=camera", "all=true"});
    QVERIFY2(r.exit == 0 && r.out.contains("CameraActor") && r.out.contains("couldn't be read"), qPrintable(r.out + r.err));
    r = cli({"unreal_spawn", "NoSuchClass", "Test the refusal"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("no loaded class"), qPrintable(r.out + r.err));
    r = cli({"unreal_spawn", "CameraActor", "Test spawning", "distance=2"});
    QVERIFY2(r.exit == 0 && r.out.contains("a CameraActor is in the world"), qPrintable(r.out + r.err));
    r = cli({"undo"});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));

    // The game's mappings file.
    {
        QTemporaryDir usmapDir;
        const QString usmapPath = usmapDir.filePath(QStringLiteral("Test.usmap"));
        r = cli({"unreal_save_usmap", usmapPath});
        QVERIFY2(r.exit == 0 && r.out.contains("classes and structs"), qPrintable(r.out + r.err));
        QFile usmapFile(usmapPath);
        QVERIFY(usmapFile.open(QIODevice::ReadOnly) && usmapFile.read(2) == QByteArray("\xC4\x30", 2));
    }

    // Find the frozen ammo through the project file, then check the freeze holds.
    QTemporaryDir dir;
    {
        // A Cheat Engine table opens without MMOD's window too (values only; its scripts need the window).
        const QString table = dir.filePath("game.ct");
        QFile ct(table);
        QVERIFY(ct.open(QIODevice::WriteOnly));
        ct.write(R"(<CheatTable><CheatEntries>
<CheatEntry><Description>"Gold"</Description><VariableType>4 Bytes</VariableType><Address>MMOD-TestTarget.exe+10</Address></CheatEntry>
<CheatEntry><Description>"God mode"</Description><VariableType>Auto Assembler Script</VariableType><AssemblerScript>[ENABLE]
[DISABLE]
</AssemblerScript></CheatEntry>
</CheatEntries></CheatTable>)");
        ct.close();
        auto opened = cli({"save_project", dir.filePath("before.mmod")});  // keep the list to put back
        QVERIFY2(opened.exit == 0, qPrintable(opened.out + opened.err));
        opened = cli({"open_project", table});
        QVERIFY2(opened.exit == 0 && opened.out.contains("Cheat Engine table") && opened.out.contains("1 values"),
                 qPrintable(opened.out + opened.err));
        QVERIFY2(opened.out.contains("need MMOD's window"), qPrintable(opened.out));
        opened = cli({"open_project", dir.filePath("before.mmod")});
        QVERIFY2(opened.exit == 0, qPrintable(opened.out + opened.err));
    }
    const QString file = dir.filePath("cli.mmod");
    r = cli({"save_project", file});
    QVERIFY2(r.exit == 0 && QFile::exists(file), qPrintable(r.out + r.err));
    QFile saved(file);
    QVERIFY(saved.open(QIODevice::ReadOnly));
    const QJsonObject project = QJsonDocument::fromJson(saved.readAll()).object();
    QCOMPARE(project.value("format").toString(), QStringLiteral("mmod-project"));
    const QJsonArray entries = project.value("entries").toArray();
    QCOMPARE(entries.size(), 1);
    QVERIFY(entries[0].toObject().value("frozen").toBool());
    // Ammo is 0x10 after Health in the fake player.
    const mmod::Address ammoAt = unrealHealthAt_ + 0x10;
    QCOMPARE(process.read<std::int32_t>(ammoAt).value_or(-1), 77);
    QVERIFY(process.write<std::int32_t>(ammoAt, 1));
    QTRY_COMPARE_WITH_TIMEOUT(process.read<std::int32_t>(ammoAt).value_or(-1), 77, 2000);

    // Writes can be switched off for the session.
    r = cli({"allow_writes", "false"});
    QCOMPARE(r.exit, 0);
    r = cli({"write", "player.Health", "1", "x"});
    QVERIFY2(r.exit == 1 && r.err.contains("switched off"), qPrintable(r.err));
    QCOMPARE(process.read<float>(unrealHealthAt_).value_or(-1), 87.5f);
    QCOMPARE(cli({"allow_writes", "true"}).exit, 0);

    // A fresh service can open the project; stopping releases the freeze.
    QCOMPARE(cli({"stop"}).exit, 0);
    QVERIFY(process.write<std::int32_t>(ammoAt, 30));
    QTest::qWait(300);
    QCOMPARE(process.read<std::int32_t>(ammoAt).value_or(-1), 30);
    r = cli({"open_project", file});
    QVERIFY2(r.exit == 0 && r.out.contains("1 entries"), qPrintable(r.out + r.err));
    r = cli({"detach"});
    QCOMPARE(r.exit, 0);
}

// A Unity (Mono) game: the practice program with its fake Mono runtime. Connect, find classes,
// follow paths, change a value and undo, compiled methods, and the helper leaves on detach.
// A Godot 4 game: the practice program's fake one. Its tree, a variable read, changed and put back,
// and godot: paths where any address goes (watching what writes it).
// When MMOD crashes it leaves a crash report (a text file and a minidump) for a bug report.
// Dumping a game's files (MMOD-Dump.exe) without attaching: a Unity Mono game's C# as projects,
// an IL2CPP game (nothing to dump, said why), a Unity game's assets, a Godot game's pack, and the
// folders it refuses.
void CliTest::dumpGame() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString game = dir.filePath("Game");
    QVERIFY(QDir().mkpath(game + "/Fake_Data/Managed"));
    const QString bin = QFileInfo(QStringLiteral(MMOD_CLI_PATH)).absolutePath();
    QVERIFY(QFile::copy(bin + "/fake_mono/Assembly-CSharp.dll", game + "/Fake_Data/Managed/Assembly-CSharp.dll"));
    // Unity asset files (tools/dump_sample): a texture, a text asset, a mesh and a sound.
    for (const QString& file : {"sharedassets0.assets", "sharedassets0.resource"}) {
        QVERIFY(QFile::copy(bin + "/fake_unity/Fake_Data/" + file, game + "/Fake_Data/" + file));
    }
    const QString out = dir.filePath("Out");
    Run r = cli({"dump_game", out, "game=" + game, "kinds=scripts"});
    QVERIFY2(r.exit == 0 && r.out.contains("Unity (Mono)") && r.out.contains("C# code and scripts"), qPrintable(r.out + r.err));
    QFile manager(out + "/Scripts/Assembly-CSharp/Game/GameManager.cs");
    QVERIFY2(manager.open(QIODevice::ReadOnly), qPrintable(r.out));
    QVERIFY(QString::fromUtf8(manager.readAll()).contains("public const int MaxPlayers = 4;"));
    QVERIFY(QFileInfo::exists(out + "/Scripts/Assembly-CSharp/Assembly-CSharp.csproj"));
    // Everything else: the texture (the right way up: Unity keeps the bottom row first), the text,
    // the mesh (x turned round for OBJ, and the triangle's winding with it) and the sound.
    const QString all = dir.filePath("All");
    r = cli({"dump_game", all, "game=" + game, "kinds=textures,models,audio,text,other"});
    QVERIFY2(r.exit == 0 && r.out.contains("4 files written"), qPrintable(r.out + r.err));
    const QImage checker(all + "/Textures/Checker.png");
    QCOMPARE(checker.size(), QSize(4, 4));
    QCOMPARE(checker.pixelColor(0, 0), QColor(255, 0, 0));
    QCOMPARE(checker.pixelColor(0, 3), QColor(0, 0, 255));
    QFile items(all + "/Text/items.txt");
    QVERIFY(items.open(QIODevice::ReadOnly));
    QCOMPARE(items.readAll(), QByteArray("{\"sword\": 12, \"shield\": 7}"));
    QFile tri(all + "/Models/Tri.obj");
    QVERIFY(tri.open(QIODevice::ReadOnly));
    const QString obj = QString::fromUtf8(tri.readAll());
    QVERIFY2(obj.contains("v -1 0 0") && obj.contains("v 0 2 0") && obj.contains("f 1 3 2"), qPrintable(obj));
    QFile beep(all + "/Audio/Beep.wav");
    QVERIFY(beep.open(QIODevice::ReadOnly));
    const QByteArray wav = beep.readAll();
    QVERIFY(wav.startsWith("RIFF") && wav.mid(8, 4) == "WAVE" && wav.size() == 44 + 200);

    // A Godot game's pack (tools/dump_sample): its compiled script as GDScript again (indented with
    // spaces in the game; its blocks come back as tabs), and its texture, each under the name the
    // game's .remap or .import file gives it.
    const QString godot = dir.filePath("Godot");
    QVERIFY(QDir().mkpath(godot));
    QVERIFY(QFile::copy(bin + "/fake_godot/Fake.pck", godot + "/Fake.pck"));
    // A Godot .NET game's code: its assemblies next to it (Godot's own left out).
    QVERIFY(QDir().mkpath(godot + "/data_Fake_windows_x86_64"));
    QVERIFY(QFile::copy(bin + "/fake_mono/Assembly-CSharp.dll", godot + "/data_Fake_windows_x86_64/Fake.dll"));
    QVERIFY(QFile::copy(bin + "/fake_mono/Assembly-CSharp.dll", godot + "/data_Fake_windows_x86_64/GodotSharp.dll"));
    const QString godotOut = dir.filePath("GodotOut");
    r = cli({"dump_game", godotOut, "game=" + godot, "kinds=scripts,textures,text"});
    QVERIFY2(r.exit == 0 && r.out.contains("Godot 4.5.0"), qPrintable(r.out + r.err));
    QFile player(godotOut + "/Scripts/player.gd");
    QVERIFY2(player.open(QIODevice::ReadOnly), qPrintable(r.out));
    const QString script = QString::fromUtf8(player.readAll());
    QVERIFY2(script.contains("extends Node\nvar speed: int = 5\nfunc _ready():\n\tif speed > 1:\n\t\tprint(\"hi\")\n\tspeed = 2\n"),
             qPrintable(script));
    const QImage icon(godotOut + "/Textures/icon.png");
    QCOMPARE(icon.size(), QSize(2, 2));
    QCOMPARE(icon.pixelColor(0, 0), QColor(255, 0, 0));
    QCOMPARE(icon.pixelColor(0, 1), QColor(0, 0, 255));
    // A texture imported lossless as PNG: the PNG file without the "PNG " Godot puts before it.
    const QImage logo(godotOut + "/Textures/logo.png");
    QCOMPARE(logo.size(), QSize(2, 1));
    QCOMPARE(logo.pixelColor(0, 0), QColor(0, 255, 0));
    QCOMPARE(logo.pixelColor(1, 0), QColor(255, 255, 255));
    // A normal map compressed with green in alpha (DXT5_RA_AS_RG): green back, blue made from the
    // two (x = 1 leaves none), not see-through.
    const QImage bump(godotOut + "/Textures/bump.png");
    QCOMPARE(bump.size(), QSize(4, 4));
    QCOMPARE(bump.pixelColor(3, 3), QColor(255, 200, 128, 255));
    QVERIFY2(QFileInfo::exists(godotOut + "/Scripts/Fake/Game/GameManager.cs") &&
                 !QFileInfo::exists(godotOut + "/Scripts/GodotSharp"),
             qPrintable(r.out));
    QFile json(godotOut + "/Text/data/items.json");
    QVERIFY(json.open(QIODevice::ReadOnly));
    QCOMPARE(json.readAll(), QByteArray("{\"sword\": 12}"));
    // Its sounds and model, under the names they were imported from.
    const QString godotMedia = dir.filePath("GodotMedia");
    r = cli({"dump_game", godotMedia, "game=" + godot, "kinds=audio,models"});
    QVERIFY2(r.exit == 0 && !r.out.contains("couldn't"), qPrintable(r.out + r.err));
    QFile shot(godotMedia + "/Audio/sounds/shot.wav");
    QVERIFY2(shot.open(QIODevice::ReadOnly), qPrintable(r.out));
    const QByteArray shotWav = shot.readAll();
    QVERIFY(shotWav.startsWith("RIFF") && shotWav.size() == 44 + 40);
    QCOMPARE(qFromLittleEndian<quint32>(shotWav.constData() + 24), quint32(22050));
    for (int i = 0; i < 20; ++i) QCOMPARE(qFromLittleEndian<qint16>(shotWav.constData() + 44 + i * 2), qint16(1));
    QFile music(godotMedia + "/Audio/sounds/music.ogg");
    QVERIFY(music.open(QIODevice::ReadOnly));
    const QByteArray ogg = music.readAll();
    // Pages: the first header, the other two, then the big packet over two (the second goes on with it).
    QList<qsizetype> pages;
    for (qsizetype at = ogg.indexOf("OggS"); at >= 0; at = ogg.indexOf("OggS", at + 4)) pages << at;
    QCOMPARE(pages.size(), 4);
    QCOMPARE(int(quint8(ogg[pages[0] + 5])), 2);  // the stream's start
    QCOMPARE(int(quint8(ogg[pages[3] + 5])), 1 | 4);  // goes on from the page before; the stream's end
    QCOMPARE(qFromLittleEndian<qint64>(ogg.constData() + pages[2] + 6), qint64(-1));
    QCOMPARE(qFromLittleEndian<qint64>(ogg.constData() + pages[3] + 6), qint64(4410));
    QCOMPARE(ogg.size(), 4 * 27 + 1 + 2 + 255 + 20 + 30 + 10 + 20 + 70000);
    QFile box(godotMedia + "/Models/models/box/Box.obj");
    QVERIFY2(box.open(QIODevice::ReadOnly), qPrintable(r.out));
    const QString boxObj = QString::fromUtf8(box.readAll()).remove(QLatin1Char('\r'));
    QVERIFY2(boxObj.contains("v 1 0 0\nv 0 2 0\n") && boxObj.contains("vt 1 1\n") && boxObj.contains("g Wood\nf 1/1/1 2/2/2 3/3/3"),
             qPrintable(boxObj));
    QVERIFY(QDir(godotMedia + "/Models/models/box").entryList(QDir::Files).size() == 1);  // not the shadow copy

    // A Godot 3.5 game: its compiled script as text, its textures (raw and PNG) and text files.
    const QString godot3 = dir.filePath("Godot3");
    QVERIFY(QDir().mkpath(godot3));
    QVERIFY(QFile::copy(bin + "/fake_godot/Fake.v1.pck", godot3 + "/Fake.pck"));
    const QString godot3Out = dir.filePath("Godot3Out");
    r = cli({"dump_game", godot3Out, "game=" + godot3, "kinds=scripts,textures,text"});
    QVERIFY2(r.exit == 0 && r.out.contains("Godot 3.5.2") && !r.out.contains("couldn't"), qPrintable(r.out + r.err));
    QFile player3(godot3Out + "/Scripts/player.gd");
    QVERIFY2(player3.open(QIODevice::ReadOnly), qPrintable(r.out));
    const QString player3Text = QString::fromUtf8(player3.readAll());
    QVERIFY2(player3Text.endsWith("extends Node2D\n\nexport(int) var health = 100\nonready var label = $Label\n\n"
                                  "func take_damage(amount):\n\thealth -= amount\n\tif health <= 0:\n\t\tprint(\"dead\")\n"
                                  "\treturn clamp(health, 0, 100)\n"),
             qPrintable(player3Text));
    const QImage icon3(godot3Out + "/Textures/icon.png");
    QCOMPARE(icon3.size(), QSize(2, 2));
    QCOMPARE(icon3.pixelColor(0, 0), QColor(255, 0, 0));
    QCOMPARE(icon3.pixelColor(0, 1), QColor(0, 0, 255));
    const QImage logo3(godot3Out + "/Textures/logo.png");
    QCOMPARE(logo3.size(), QSize(2, 1));
    QCOMPARE(logo3.pixelColor(0, 0), QColor(0, 255, 0));
    QFile json3(godot3Out + "/Text/data/items.json");
    QVERIFY(json3.open(QIODevice::ReadOnly));
    QCOMPARE(json3.readAll(), QByteArray("{\"sword\": 3}"));

    // Unreal (tools/dump_sample): a .pak's files listed and copied out (one stored, one zlib), an
    // IoStore container's listed.
    const QString unreal = dir.filePath("Unreal");
    for (const QString& file : {"pakchunk0-Windows.pak", "pakchunk0-Windows.utoc"}) {
        QVERIFY(QDir().mkpath(unreal + "/Fake/Content/Paks"));
        QVERIFY(QFile::copy(bin + "/fake_unreal/Fake/Content/Paks/" + file, unreal + "/Fake/Content/Paks/" + file));
    }
    QVERIFY(QDir().mkpath(unreal + "/Fake/Binaries/Win64"));
    const QString unrealOut = dir.filePath("UnrealOut");
    r = cli({"dump_game", unrealOut, "game=" + unreal + "/Fake/Binaries/Win64"});  // (the .exe's folder picked)
    QVERIFY2(r.exit == 0 && r.out.contains("Unreal Engine") && r.out.contains("listed only"), qPrintable(r.out + r.err));
    QFile ini(unrealOut + "/Files/Fake/Config/Game.ini");
    QVERIFY(ini.open(QIODevice::ReadOnly));
    QCOMPARE(ini.readAll(), QByteArray("[/Script/Fake]\nSpeed=600\n"));
    QFile big(unrealOut + "/Files/Fake/Config/Big.txt");
    QVERIFY(big.open(QIODevice::ReadOnly));
    QCOMPARE(big.readAll(), QByteArray("all work and no play ").repeated(200));
    QFile pakList(unrealOut + "/Unreal file lists/pakchunk0-Windows.pak.txt");
    QVERIFY(pakList.open(QIODevice::ReadOnly));
    QVERIFY(QString::fromUtf8(pakList.readAll()).contains("4200\tzlib\t../../../Fake/Config/Big.txt"));
    QFile tocList(unrealOut + "/Unreal file lists/pakchunk0-Windows.utoc.txt");
    QVERIFY(tocList.open(QIODevice::ReadOnly));
    const QString toc = QString::fromUtf8(tocList.readAll());
    QVERIFY2(toc.contains("100\tIoStore\t../../../Fake/A.uasset") && toc.contains("200\tIoStore\t../../../Fake/Maps/B.umap"),
             qPrintable(toc));

    // Not again into the same folder, not into the game's, nor from a folder that isn't a game.
    r = cli({"dump_game", out, "game=" + game});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("already has files"), qPrintable(r.out + r.err));
    r = cli({"dump_game", game + "/Dumped", "game=" + game});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("outside the game's folder"), qPrintable(r.out + r.err));
    r = cli({"dump_game", dir.filePath("Out2"), "game=" + out});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("doesn't recognise"), qPrintable(r.out + r.err));
    r = cli({"dump_game", dir.filePath("Out3"), "game=" + game, "kinds=scripts,maps"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("Unknown kind maps"), qPrintable(r.out + r.err));
    // IL2CPP: no C# in the files, and it says so.
    QVERIFY(QDir().mkpath(dir.filePath("Il2cpp/Fake_Data/il2cpp_data")));
    r = cli({"dump_game", dir.filePath("Out4"), "game=" + dir.filePath("Il2cpp"), "kinds=scripts"});
    QVERIFY2(r.exit == 0 && r.out.contains("Unity (IL2CPP)") && r.out.contains("compiled to machine code"), qPrintable(r.out + r.err));
}

// Programs from disk, without running them: the practice program (64-bit and 32-bit) gone
// through whole, its functions, strings, references, decompiled code, names and an export.
void CliTest::programFiles() {
    const QString exe = QStringLiteral(MMOD_TEST_TARGET_PATH);
    Run r = cli({"file_functions", "file=" + exe, "max_results=5000"});
    QVERIFY2(r.exit == 0 && r.out.contains("64-bit") && r.out.contains("(entry point)") && r.out.contains("callers "),
             qPrintable(r.out + r.err));
    r = cli({"file_functions", "file=" + exe, "sort=callers", "max_results=3"});
    QVERIFY2(r.exit == 0 && r.out.contains("3 listed of"), qPrintable(r.out + r.err));

    // The window title and the function that uses it.
    r = cli({"file_strings", "file=" + exe, "text=MMOD test target"});
    const auto user = QRegularExpression(QStringLiteral(R"(L"MMOD test target"  used by (\S+?)(,|$|\n))")).match(r.out);
    QVERIFY2(r.exit == 0 && user.hasMatch(), qPrintable(r.out + r.err));
    const QString setsTitle = user.captured(1);
    r = cli({"file_decompile", "file=" + exe, "target=" + setsTitle});
    QVERIFY2(r.exit == 0 && r.out.contains("SetConsoleTitleW") && r.out.contains("// Strings: ") && r.out.contains("found by its"),
             qPrintable(r.out + r.err));
    r = cli({"file_references", "file=" + exe, "target=Sleep"});
    QVERIFY2(r.exit == 0 && r.out.contains("refer to KERNEL32.dll!Sleep"), qPrintable(r.out + r.err));
    r = cli({"file_references", "file=" + exe, "target=" + setsTitle});
    QVERIFY2(r.exit == 0 && r.out.contains(" calls: ") && r.out.contains("It uses the strings: "), qPrintable(r.out + r.err));

    // Searching the decompiled code (of that one function: the whole program would be slow here).
    r = cli({"file_search_code", "file=" + exe, "text=SetConsoleTitleW", "filter=" + setsTitle});
    QVERIFY2(r.exit == 0 && r.out.contains(" line ") && r.out.contains("SetConsoleTitleW"), qPrintable(r.out + r.err));

    // A name for it, used everywhere.
    r = cli({"file_name_function", "file=" + exe, "target=" + setsTitle, "name=SetsTheTitle", "note=calls SetConsoleTitleW"});
    QVERIFY2(r.exit == 0 && r.out.contains("\"SetsTheTitle\""), qPrintable(r.out + r.err));
    r = cli({"file_functions", "file=" + exe, "filter=SetsTheTitle"});
    QVERIFY2(r.exit == 0 && r.out.contains("1 listed:") && r.out.contains("SetsTheTitle"), qPrintable(r.out + r.err));
    r = cli({"file_decompile", "file=" + exe, "target=SetsTheTitle"});
    QVERIFY2(r.exit == 0 && r.out.contains("SetsTheTitle(") && r.out.contains("// Note: calls SetConsoleTitleW"), qPrintable(r.out + r.err));

    // Your types and a signature for it.
    r = cli({"define_types", "c=struct Broken { NoSuchType x; };"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("Not defined") && (r.out + r.err).contains("struct Broken"), qPrintable(r.out + r.err));
    r = cli({"define_types", "c=struct Title {\n    int length;   // 0x10\n};\nenum Mode { Quiet, Loud = 3 };"});
    QVERIFY2(r.exit == 0 && r.out.contains("struct Title, enum Mode"), qPrintable(r.out + r.err));
    // A struct another one uses can be defined again (both are checked as they'd be).
    QVERIFY(cli({"define_types", "c=struct Holder { Title title; int mode; };"}).exit == 0);
    r = cli({"define_types", "c=struct Title { int length; // 0x10\n int capacity; // 0x14\n };"});
    QVERIFY2(r.exit == 0 && r.out.contains("Defined struct Title."), qPrintable(r.out + r.err));
    r = cli({"set_function_signature", "target=SetsTheTitle", "signature=void SetsTheTitle(Title *title, NoSuchType x)", "file=" + exe});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("doesn't read as C"), qPrintable(r.out + r.err));
    r = cli({"set_function_signature", "target=SetsTheTitle", "signature=void SetsTheTitle(Title *title)", "file=" + exe});
    QVERIFY2(r.exit == 0 && r.out.contains("the signature void SetsTheTitle(Title *title)"), qPrintable(r.out + r.err));
    r = cli({"file_decompile", "file=" + exe, "target=SetsTheTitle"});
    QVERIFY2(r.exit == 0 && r.out.contains("void SetsTheTitle(Title *title)"), qPrintable(r.out + r.err));
    r = cli({"list_types"});
    QVERIFY2(r.exit == 0 && r.out.contains("struct Title {") && r.out.contains("MMOD-TestTarget.exe+") &&
                 r.out.contains("void SetsTheTitle(Title *title)"),
             qPrintable(r.out + r.err));
    QVERIFY(cli({"set_function_signature", "target=SetsTheTitle", "signature=", "file=" + exe}).exit == 0);
    QVERIFY(cli({"define_types", "c=", "replace=true"}).exit == 0);
    QVERIFY(cli({"list_types"}).out.contains("No types"));

    // Export as C: that function's file, the index, calls and strings.
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString out = dir.filePath("C");
    r = cli({"export_decompiled", "file=" + exe, "output=" + out, "filter=SetsTheTitle"});
    QVERIFY2(r.exit == 0 && r.out.contains("Wrote 1 function(s) as C"), qPrintable(r.out + r.err));
    QFile c(out + "/functions/SetsTheTitle.c");
    QVERIFY2(c.open(QIODevice::ReadOnly), qPrintable(r.out));
    const QString code = QString::fromUtf8(c.readAll());
    QVERIFY2(code.contains("SetConsoleTitleW") && code.contains("// Called by: "), qPrintable(code.left(800)));
    QFile index(out + "/index.tsv");
    QVERIFY(index.open(QIODevice::ReadOnly));
    QVERIFY(QString::fromUtf8(index.readAll()).contains("\tSetsTheTitle\tfunctions/SetsTheTitle.c\t"));
    QFile strings(out + "/strings.tsv");
    QVERIFY(strings.open(QIODevice::ReadOnly));
    QVERIFY(QString::fromUtf8(strings.readAll()).contains("L\"MMOD test target\"\tSetsTheTitle"));
    QVERIFY(QFileInfo::exists(out + "/calls.tsv"));
    r = cli({"export_decompiled", "file=" + exe, "output=" + out});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("already has files"), qPrintable(r.out + r.err));
    QVERIFY(cli({"file_name_function", "file=" + exe, "target=SetsTheTitle", "name="}).exit == 0);

    // A 32-bit program: no function table, its functions found by following the code.
    const QString exe32 = QFileInfo(exe).absolutePath() + "/x86/MMOD-TestTarget.exe";
    if (QFileInfo::exists(exe32)) {
        r = cli({"file_functions", "file=" + exe32, "max_results=5000"});
        const auto entry = QRegularExpression(QStringLiteral(R"((0x[0-9A-F]+)  \S+  callers \d+, calls \d+, \d+ instr \(entry point\))")).match(r.out);
        QVERIFY2(r.exit == 0 && r.out.contains("32-bit") && entry.hasMatch(), qPrintable(r.out + r.err));
        r = cli({"file_decompile", "file=" + exe32, "target=" + entry.captured(1)});
        QVERIFY2(r.exit == 0 && r.out.contains("found by its entry point"), qPrintable(r.out + r.err));
        r = cli({"file_strings", "file=" + exe32, "text=MMOD test target"});
        QVERIFY2(r.exit == 0 && r.out.contains("used by "), qPrintable(r.out + r.err));
    }

    // Mistakes.
    r = cli({"file_functions", "file=C:/nowhere/Game.exe"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("There's no file"), qPrintable(r.out + r.err));
    r = cli({"file_decompile", "file=" + exe, "target=NoSuchFunctionHere"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("Nothing in MMOD-TestTarget.exe is called"), qPrintable(r.out + r.err));
    r = cli({"file_decompile", "file=" + exe, "target=Sleep"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("KERNEL32.dll!Sleep is an import"), qPrintable(r.out + r.err));
    r = cli({"file_decompile", "file=" + exe, "target=0x10000"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("isn't inside"), qPrintable(r.out + r.err));
}

// Putting edited files back into a game (a copy of the fake Godot game's pack): only the files
// changed since the dump go back (a text file, a decompiled script as text in place of the compiled
// one, a texture from a PNG), converted sounds don't, the rest of the pack stays as it was, and undo
// puts the game's own pack back exactly. Refused: two dumped files for one game file, a dump made
// from another version of the pack, a pack inside the .exe, and a game with anti-cheat.
// Tools > Mods through agents: mods added from a zip (unwrapped) and a folder, switched on (the
// game's own file backed up and replaced, a new file added, folders made) and off (all put back
// exactly, made folders taken out), two mods with the same file refused, a file changed since
// (a game update) kept, places outside the game refused, and games with anti-cheat left alone.
void CliTest::modFolders() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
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
    QVERIFY(write(game + "/Data/config.ini", "original"));
    // A zip with the mod inside a folder named like it, as mods usually come.
    QVERIFY(write(dir.filePath("src/BetterConfig/Data/config.ini"), "modded"));
    QVERIFY(write(dir.filePath("src/BetterConfig/Data/new.txt"), "new"));
    const QString zip = dir.filePath("BetterConfig.zip");
    QProcess tar;
    tar.setWorkingDirectory(dir.filePath("src"));
    tar.start(QDir(qEnvironmentVariable("SystemRoot")).filePath("System32/tar.exe"),
              {"-a", "-c", "-f", QDir::toNativeSeparators(zip), "BetterConfig"});
    QVERIFY(tar.waitForFinished(30000) && tar.exitCode() == 0);
    QVERIFY(write(dir.filePath("Other/Data/config.ini"), "other"));
    QVERIFY(write(dir.filePath("Plugin/plugin.dll"), "plugin"));

    // save_values: a save's named values, read-only.
    QVERIFY(write(dir.filePath("slot.sav"), "{\"player\": {\"gold\": 250, \"name\": \"Gnome\"}}"));
    Run r = cli({"save_values", dir.filePath("slot.sav"), "filter=gold"});
    QVERIFY2(r.exit == 0 && r.out.contains("JSON, 1 value(s)") && r.out.contains("player.gold = 250 (whole number)"),
             qPrintable(r.out + r.err));
    QVERIFY(write(dir.filePath("packed.sav"), QByteArray("\x01\x02\x00\xFF", 4)));
    r = cli({"save_values", dir.filePath("packed.sav")});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("no named values"), qPrintable(r.out + r.err));

    r = cli({"mods_list", game});
    QVERIFY2(r.exit == 0 && r.out.contains("No mods yet"), qPrintable(r.out + r.err));
    r = cli({"mods_add", game, zip});
    QVERIFY2(r.exit == 0 && r.out.contains("Added \"BetterConfig\" (2 file(s)"), qPrintable(r.out + r.err));
    r = cli({"mods_add", game, dir.filePath("Other")});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    r = cli({"mods_add", game, dir.filePath("Plugin"), "install_to=../Elsewhere"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("isn't a place inside the game's folder"), qPrintable(r.out + r.err));
    r = cli({"mods_add", game, dir.filePath("Plugin"), "install_to=BepInEx/plugins"});
    QVERIFY2(r.exit == 0 && r.out.contains("BepInEx/plugins"), qPrintable(r.out + r.err));
    r = cli({"mods_add", game, dir.filePath("Other")});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("already a mod called"), qPrintable(r.out + r.err));
    r = cli({"mods_list", game, "mod=BetterConfig"});
    QVERIFY2(r.exit == 0 && r.out.contains("Data/config.ini") && r.out.contains("Data/new.txt"), qPrintable(r.out + r.err));

    // On: the game's own file is replaced (and kept), the new one added.
    r = cli({"mods_switch", game, "BetterConfig", "true", "Testing"});
    QVERIFY2(r.exit == 0 && r.out.contains("is on"), qPrintable(r.out + r.err));
    QCOMPARE(read(game + "/Data/config.ini"), QByteArray("modded"));
    QCOMPARE(read(game + "/Data/new.txt"), QByteArray("new"));
    r = cli({"mods_switch", game, "Other", "true", "Testing"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("Data/config.ini (from \"BetterConfig\")"), qPrintable(r.out + r.err));
    QCOMPARE(read(game + "/Data/config.ini"), QByteArray("modded"));
    r = cli({"mods_switch", game, "Plugin", "true", "Testing"});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    QCOMPARE(read(game + "/BepInEx/plugins/plugin.dll"), QByteArray("plugin"));
    r = cli({"mods_list", game});
    QVERIFY2(r.out.contains("BetterConfig: on") && r.out.contains("Other: off") && r.out.contains("Plugin: on"),
             qPrintable(r.out + r.err));

    // Off: exactly as before, folders the mod needed taken out again.
    r = cli({"mods_switch", game, "BetterConfig", "false", "Testing"});
    QVERIFY2(r.exit == 0 && r.out.contains("is off"), qPrintable(r.out + r.err));
    QCOMPARE(read(game + "/Data/config.ini"), QByteArray("original"));
    QVERIFY(!QFileInfo::exists(game + "/Data/new.txt"));
    r = cli({"mods_switch", game, "Plugin", "false", "Testing"});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    QVERIFY(!QFileInfo::exists(game + "/BepInEx"));
    QVERIFY(QFileInfo::exists(game + "/Data"));

    // A file the game changed after the mod went in (an update) is kept.
    r = cli({"mods_switch", game, "Other", "true", "Testing"});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    QVERIFY(write(game + "/Data/config.ini", "updated by the game"));
    r = cli({"mods_switch", game, "Other", "false", "Testing"});
    QVERIFY2(r.exit == 0 && r.out.contains("left as they are"), qPrintable(r.out + r.err));
    QCOMPARE(read(game + "/Data/config.ini"), QByteArray("updated by the game"));

    // Games with anti-cheat: their files aren't changed.
    QVERIFY(QDir().mkpath(game + "/EasyAntiCheat"));
    r = cli({"mods_switch", game, "BetterConfig", "true", "Testing"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("anti-cheat"), qPrintable(r.out + r.err));
    QCOMPARE(read(game + "/Data/config.ini"), QByteArray("updated by the game"));
}

void CliTest::putBackGameFiles() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString bin = QFileInfo(QStringLiteral(MMOD_CLI_PATH)).absolutePath();
    const QString game = dir.filePath("Game");
    QVERIFY(QDir().mkpath(game));
    const QString pack = game + "/Fake.pck";
    QVERIFY(QFile::copy(bin + "/fake_godot/Fake.pck", pack));
    auto read = [](const QString& path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    auto write = [](const QString& path, const QByteArray& bytes) {
        QFile f(path);
        return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(bytes) == bytes.size();
    };
    const QByteArray original = read(pack);
    const QString dump = dir.filePath("Dump");
    Run r = cli({"dump_game", dump, "game=" + game});
    QVERIFY2(r.exit == 0 && QFileInfo::exists(dump + "/mmod-dump.json"), qPrintable(r.out + r.err));

    // Nothing changed yet.
    r = cli({"put_back_game_files", dump, "Testing"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("nothing to put back"), qPrintable(r.out + r.err));

    QVERIFY(write(dump + "/Text/data/items.json", "{\"sword\": 99}"));
    QVERIFY(write(dump + "/Scripts/player.gd", "extends Node\nfunc _ready():\n\tprint(\"edited\")\n"));
    QImage red(3, 2, QImage::Format_RGBA8888);
    red.fill(QColor(255, 0, 0));
    QVERIFY(red.save(dump + "/Textures/icon.png"));
    const QByteArray shot = read(dump + "/Audio/sounds/shot.wav");
    QVERIFY(write(dump + "/Audio/sounds/shot.wav", shot + QByteArray(2, '\0')));
    // The same file under Text and under Files: which one is meant isn't guessed.
    const QByteArray items = read(dump + "/Files/data/items.json");
    QVERIFY(write(dump + "/Files/data/items.json", "{\"sword\": 1}"));
    r = cli({"put_back_game_files", dump, "Testing"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("are both the game's data/items.json"), qPrintable(r.out + r.err));
    QVERIFY(write(dump + "/Files/data/items.json", items));
    QCOMPARE(read(pack), original);

    r = cli({"put_back_game_files", dump, "Testing"});
    QVERIFY2(r.exit == 0 && (r.out + r.err).contains("put 3 file(s) back") && (r.out + r.err).contains("Can't go back yet: Audio/sounds/shot.wav"),
             qPrintable(r.out + r.err));
    QVERIFY(read(pack) != original);
    QVERIFY(!QFileInfo::exists(pack + ".mmod-new"));
    // Read back from the game: the edits, and the rest as it was.
    const QString again = dir.filePath("Again");
    r = cli({"dump_game", again, "game=" + game});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    QCOMPARE(read(again + "/Text/data/items.json"), QByteArray("{\"sword\": 99}"));
    QCOMPARE(read(again + "/Scripts/player.gd"), QByteArray("extends Node\nfunc _ready():\n\tprint(\"edited\")\n"));
    QVERIFY(!QFileInfo::exists(again + "/Scripts/player_2.gd"));  // the compiled one is gone
    QCOMPARE(QImage(again + "/Textures/icon.png").convertToFormat(QImage::Format_RGBA8888), red);
    QCOMPARE(read(again + "/Audio/sounds/shot.wav"), shot);
    QCOMPARE(read(again + "/Audio/sounds/music.ogg"), read(dump + "/Audio/sounds/music.ogg"));
    QCOMPARE(read(again + "/Models/models/box/Box.obj"), read(dump + "/Models/models/box/Box.obj"));
    // A dump of the changed game isn't put back over the game's own pack.
    QVERIFY(write(again + "/Text/data/items.json", "{}"));
    r = cli({"put_back_game_files", again, "Testing"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("different version of the game's files"), qPrintable(r.out + r.err));
    // Putting back again starts from the game's own pack: an edit undone in the dump is undone in the game.
    QVERIFY(write(dump + "/Text/data/items.json", items));
    r = cli({"put_back_game_files", dump, "Testing"});
    QVERIFY2(r.exit == 0 && (r.out + r.err).contains("put 2 file(s) back"), qPrintable(r.out + r.err));

    r = cli({"restore_game_files", game, "Testing"});
    QVERIFY2(r.exit == 0 && (r.out + r.err).contains("1 of the game's own files put back"), qPrintable(r.out + r.err));
    QCOMPARE(read(pack), original);
    r = cli({"restore_game_files", game, "Testing"});
    QVERIFY2(r.exit == 0 && (r.out + r.err).contains("hasn't changed this game's files"), qPrintable(r.out + r.err));

    // The other pack formats (2: Godot 4.0 to 4.3, the directory before the files; 4: Godot 4.6 and
    // newer), with a PNG texture this time: the same, and undo gives the game's own pack back.
    for (const QString& format : {QStringLiteral("v2"), QStringLiteral("v4")}) {
        const QString other = dir.filePath("Game_" + format);
        QVERIFY(QDir().mkpath(other));
        QVERIFY(QFile::copy(bin + "/fake_godot/Fake." + format + ".pck", other + "/Fake.pck"));
        const QByteArray own = read(other + "/Fake.pck");
        const QString otherDump = dir.filePath("Dump_" + format);
        r = cli({"dump_game", otherDump, "game=" + other, "kinds=text,textures"});
        QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
        QVERIFY(write(otherDump + "/Text/data/items.json", "{\"sword\": 7}"));
        QImage blue(4, 4, QImage::Format_RGBA8888);
        blue.fill(QColor(0, 0, 255));
        QVERIFY(blue.save(otherDump + "/Textures/logo.png"));
        r = cli({"put_back_game_files", otherDump, "Testing"});
        QVERIFY2(r.exit == 0 && (r.out + r.err).contains("put 2 file(s) back"), qPrintable(format + r.out + r.err));
        const QString otherAgain = dir.filePath("Again_" + format);
        r = cli({"dump_game", otherAgain, "game=" + other, "kinds=text,textures"});
        QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
        QCOMPARE(read(otherAgain + "/Text/data/items.json"), QByteArray("{\"sword\": 7}"));
        QCOMPARE(QImage(otherAgain + "/Textures/logo.png").convertToFormat(QImage::Format_RGBA8888), blue);
        QCOMPARE(read(otherAgain + "/Textures/icon.png"), read(otherDump + "/Textures/icon.png"));
        r = cli({"restore_game_files", other, "Testing"});
        QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
        QCOMPARE(read(other + "/Fake.pck"), own);
    }

    // A Unity game: a text asset and a texture go back into its .assets file; the sound stays as it was.
    {
        const QString unity = dir.filePath("Unity");
        QVERIFY(QDir().mkpath(unity + "/Fake_Data"));
        for (const QString& file : {"sharedassets0.assets", "sharedassets0.resource"}) {
            QVERIFY(QFile::copy(bin + "/fake_unity/Fake_Data/" + file, unity + "/Fake_Data/" + file));
        }
        const QByteArray own = read(unity + "/Fake_Data/sharedassets0.assets");
        const QString unityDump = dir.filePath("UnityDump");
        r = cli({"dump_game", unityDump, "game=" + unity, "kinds=text,textures,audio"});
        QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
        QVERIFY(write(unityDump + "/Text/items.txt", "{\"sword\": 99}"));
        QImage yellow(8, 4, QImage::Format_RGBA8888);
        yellow.fill(QColor(0, 200, 0));
        for (int x = 0; x < 8; ++x) yellow.setPixelColor(x, 0, QColor(255, 255, 0));
        QVERIFY(yellow.save(unityDump + "/Textures/Checker.png"));
        r = cli({"put_back_game_files", unityDump, "Testing"});
        QVERIFY2(r.exit == 0 && (r.out + r.err).contains("put 2 file(s) back"), qPrintable(r.out + r.err));
        const QString unityAgain = dir.filePath("UnityAgain");
        r = cli({"dump_game", unityAgain, "game=" + unity, "kinds=text,textures,audio"});
        QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
        QCOMPARE(read(unityAgain + "/Text/items.txt"), QByteArray("{\"sword\": 99}"));
        QCOMPARE(QImage(unityAgain + "/Textures/Checker.png").convertToFormat(QImage::Format_RGBA8888), yellow);
        QCOMPARE(read(unityAgain + "/Audio/Beep.wav"), read(unityDump + "/Audio/Beep.wav"));
        r = cli({"restore_game_files", unity, "Testing"});
        QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
        QCOMPARE(read(unity + "/Fake_Data/sharedassets0.assets"), own);
    }

    // A pack inside the game's .exe (at its end) is dumped, but not written.
    const QString inExe = dir.filePath("InExe");
    QVERIFY(QDir().mkpath(inExe));
    QByteArray size(8, '\0');
    qToLittleEndian<qint64>(original.size(), size.data());
    QVERIFY(write(inExe + "/Fake.exe", QByteArray("MZ") + QByteArray(62, '\0') + original + size + "GDPC"));
    const QString exeDump = dir.filePath("ExeDump");
    r = cli({"dump_game", exeDump, "game=" + inExe, "kinds=text"});
    QVERIFY2(r.exit == 0 && (r.out + r.err).contains("Godot"), qPrintable(r.out + r.err));
    QVERIFY(write(exeDump + "/Text/data/items.json", "{}"));
    r = cli({"put_back_game_files", exeDump, "Testing"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("inside its .exe"), qPrintable(r.out + r.err));

    // A game with anti-cheat files in its folder.
    QVERIFY(write(game + "/start_protected_game.exe", "MZ"));
    r = cli({"put_back_game_files", dump, "Testing"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("anti-cheat"), qPrintable(r.out + r.err));
    QCOMPARE(read(pack), original);
}

void CliTest::crashReport() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QProcess app;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("MMOD_CRASH_DIR"), dir.path());
    env.insert(QStringLiteral("MMOD_TEST_CRASH"), QStringLiteral("1"));
    env.insert(QStringLiteral("MMOD_PIPE"), QStringLiteral("mmod-crash-test"));  // never the user's MMOD
    app.setProcessEnvironment(env);
    app.start(QStringLiteral(MMOD_APP_PATH), {});
    QVERIFY(app.waitForStarted(10000));
    QVERIFY(app.waitForFinished(30000));
    QVERIFY(app.exitCode() != 0);
    const auto texts = QDir(dir.path()).entryInfoList({QStringLiteral("MMOD-*.txt")}, QDir::Files);
    const auto dumps = QDir(dir.path()).entryInfoList({QStringLiteral("MMOD-*.dmp")}, QDir::Files);
    QCOMPARE(texts.size(), 1);
    QCOMPARE(dumps.size(), 1);
    QVERIFY(dumps.front().size() > 1000);
    QFile text(texts.front().absoluteFilePath());
    QVERIFY(text.open(QIODevice::ReadOnly));
    const QString report = QString::fromUtf8(text.readAll());
    QVERIFY2(report.contains(QStringLiteral("MMOD " MMOD_VERSION " crashed")) && report.contains(QStringLiteral("0xC0000005")) &&
                 report.contains(QStringLiteral("MMOD.exe+0x")),
             qPrintable(report));
}

void CliTest::godotGame() {
    QProcess game;
    game.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {QStringLiteral("--godot")});
    QVERIFY(game.waitForStarted(5000));
    QTest::qWait(500);
    const auto pid = static_cast<std::uint32_t>(game.processId());
    cli({"stop"});
    Run r = cli({"attach", QString::number(pid)});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    r = cli({"godot_tree"});
    QVERIFY2(r.exit == 0 && r.out.contains("Player"), qPrintable(r.out + r.err));
    const QString health = QStringLiteral("godot:main/Player.health");
    r = cli({"read_value", health});
    QVERIFY2(r.exit == 0 && r.out.contains("= 100"), qPrintable(r.out + r.err));
    r = cli({"write_value", health, "250", "Testing a Godot write"});
    QVERIFY2(r.exit == 0 && r.out.contains("changed from 100 to 250"), qPrintable(r.out + r.err));
    QVERIFY(cli({"undo"}).exit == 0);
    QVERIFY(cli({"read_value", health}).out.contains("= 100"));
    r = cli({"watch_access", health, "seconds=1"});
    QVERIFY2(r.exit == 0 && r.out.contains("Watched"), qPrintable(r.out + r.err));
    QVERIFY(cli({"detach"}).exit == 0);
    game.kill();
    game.waitForFinished(5000);
}

void CliTest::unityGame() {
    QProcess game;
    game.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {QStringLiteral("--mono")});
    QVERIFY(game.waitForStarted(5000));
    QString output;
    for (int i = 0; i < 50 && !output.contains(QStringLiteral("[q] quit")); ++i) {
        game.waitForReadyRead(100);
        output += QString::fromLocal8Bit(game.readAllStandardOutput());
    }
    QVERIFY2(output.contains(QStringLiteral("mono player (Game.PlayerStats)")), qPrintable(output));
    const auto pid = static_cast<std::uint32_t>(game.processId());
    cli({"stop"});
    Run r = cli({"attach", QString::number(pid)});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    QVERIFY2(cli({"get_context"}).out.contains("Unity game (Mono): call mono_connect"), qPrintable(cli({"get_context"}).out));
    r = cli({"mono_find_classes", "Player"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("call mono_connect first"), qPrintable(r.out + r.err));
    r = cli({"read_value", "mono:Game.GameManager.instance.level"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("mono_connect"), qPrintable(r.out + r.err));

    r = cli({"mono_connect", "Testing the Unity tools"});
    QVERIFY2(r.exit == 0 && r.out.contains("connected to the game's C# code (mono-2.0-bdwgc.dll, 3 assemblies)"),
             qPrintable(r.out + r.err));
    QVERIFY(cli({"get_context"}).out.contains("Unity game (Mono): connected"));
    // The scene view works the same in Mono games.
    r = cli({"unity_scene"});
    QVERIFY2(r.exit == 0 && r.out.contains("Scene MonoLevel:") && r.out.contains("-2001  Player  children 1  position 1.5,0,-2") &&
                 r.out.contains("-2003  Secret (inactive)"),
             qPrintable(r.out + r.err));
    r = cli({"unity_scene", "object=-2001"});
    QVERIFY2(r.exit == 0 && r.out.contains("-2002  Hat"), qPrintable(r.out + r.err));
    // By name too.
    r = cli({"unity_scene", "object=Player"});
    QVERIFY2(r.exit == 0 && r.out.contains("-2002  Hat"), qPrintable(r.out + r.err));
    r = cli({"unity_scene", "object=Nobody"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("No game object called \"Nobody\""), qPrintable(r.out + r.err));
    // Materials: this game has no renderers or materials, so it says what it tried.
    r = cli({"unity_material", "Player"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("isn't a Renderer or Material"), qPrintable(r.out + r.err));
    // JSON input (--input) gives the same.
    r = cli({"unity_scene", "--input", "{\"object\": -2001}"});
    QVERIFY2(r.exit == 0 && r.out.contains("-2002  Hat"), qPrintable(r.out + r.err));
    r = cli({"unity_scene_set", "object=-2001", "field=position", "value=7,8,9", "reason=Test moving in a Mono game"});
    QVERIFY2(r.exit == 0 && r.out.contains("was 1.5,0,-2"), qPrintable(r.out + r.err));
    QVERIFY(cli({"undo"}).exit == 0);
    QVERIFY(cli({"unity_scene", "object=-2001"}).out.contains("position 1.5,0,-2"));
    r = cli({"mono_find_classes", "Player"});
    QVERIFY2(r.exit == 0 && r.out.contains("Game.PlayerStats  (Assembly-CSharp)"), qPrintable(r.out + r.err));
    r = cli({"mono_describe", "Game.GameManager"});
    QVERIFY2(r.exit == 0 && r.out.contains("instance: Game.GameManager = -> object at") &&
                 r.out.contains("difficulty: Game.Difficulty = 2") && r.out.contains("MaxPlayers: System.Int32 = (constant)") &&
                 r.out.contains("player: Game.PlayerStats  (+0x10)") && r.out.contains("Update() -> System.Void") &&
                 r.out.contains("spawn: Game.Vec2 = (x="),  // a struct's numbers
             qPrintable(r.out + r.err));
    r = cli({"mono_describe", "mono:Game.GameManager.instance.player", "filter=o"});
    QVERIFY2(r.exit == 0 && r.out.contains("gold: System.Int32 = 250") && r.out.contains("inventory: Game.Inventory = -> object") &&
                 !r.out.contains("health:"),
             qPrintable(r.out + r.err));
    r = cli({"mono_describe", "mono:Game.GameManager.instance.player.name"});
    QVERIFY2(r.exit == 0 && r.out.contains("\"Gnome\""), qPrintable(r.out + r.err));
    r = cli({"mono_find_objects", "PlayerStats"});
    QVERIFY2(r.exit == 0 && r.out.contains("2 object(s) of Game.PlayerStats") && r.out.contains("mono:object:"),
             qPrintable(r.out + r.err));

    const QString gold = QStringLiteral("mono:Game.GameManager.instance.player.gold");
    r = cli({"read_value", gold});
    QVERIFY2(r.exit == 0 && r.out.contains("= 250 (int32)"), qPrintable(r.out + r.err));
    r = cli({"write_value", gold, "999", "Testing a Mono write"});
    QVERIFY2(r.exit == 0 && r.out.contains("changed from 250 to 999"), qPrintable(r.out + r.err));
    QVERIFY(cli({"read_value", gold}).out.contains("= 999"));
    QVERIFY(cli({"undo"}).exit == 0);
    QVERIFY(cli({"read_value", gold}).out.contains("= 250"));

    // The game's functions: static ones (a list argument given by repeating it, or as JSON), and
    // methods of an object.
    r = cli({"mono_call", "Game.GameManager:AddGold", "Testing a call", "arguments=5"});
    QVERIFY2(r.exit == 0 && r.out.contains("ran on the game's main thread"), qPrintable(r.out + r.err));
    QVERIFY(cli({"read_value", gold}).out.contains("= 255"));
    r = cli({"mono_call", "Game.GameManager:Greet", "Testing a call", "arguments=[\"Gnome\"]"});
    QVERIFY2(r.exit == 0 && r.out.contains("returned Hello Gnome"), qPrintable(r.out + r.err));
    // A setter with a getter: the value before is read, and undo sets it back.
    const QString level = QStringLiteral("mono:Game.GameManager.instance.level");
    r = cli({"mono_call", "Game.GameManager:SetLevel", "Testing a setter", "arguments=9"});
    QVERIFY2(r.exit == 0 && r.out.contains("it was 3; undo sets that back"), qPrintable(r.out + r.err));
    QVERIFY(cli({"read_value", level}).out.contains("= 9"));
    QVERIFY(cli({"undo"}).exit == 0);
    QVERIFY(cli({"read_value", level}).out.contains("= 3"));

    r = cli({"mono_call", "Game.PlayerStats:TakeDamage", "Testing a call on an object", "arguments=10",
             "on=mono:Game.GameManager.instance.player"});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    QVERIFY(cli({"read_value", "mono:Game.GameManager.instance.player.health"}).out.contains("= 90"));
    // On an object as mono_find_objects writes it (mono:object:<hex>).
    {
        const auto found = QRegularExpression("(mono:object:[0-9A-F]+)").match(cli({"mono_find_objects", "PlayerStats"}).out);
        QVERIFY(found.hasMatch());
        r = cli({"mono_call", "Game.PlayerStats:TakeDamage", "Testing a call on a found object", "arguments=0", "on=" + found.captured(1)});
        QVERIFY2(r.exit == 0 && r.out.contains("ran on the game's main thread"), qPrintable(r.out + r.err));
    }
    r = cli({"mono_call", "Game.PlayerStats:TakeDamage", "Testing a call", "arguments=-10"});
    QVERIFY2(r.exit == 1 && r.err.contains("belongs to an object"), qPrintable(r.out + r.err));
    // Changes switched off: refused.
    QVERIFY(cli({"allow_writes", "false"}).exit == 0);
    r = cli({"mono_call", "Game.GameManager:AddGold", "Testing a call", "arguments=1"});
    QVERIFY2(r.exit == 1 && r.err.contains("switched off"), qPrintable(r.out + r.err));
    QVERIFY(cli({"allow_writes", "true"}).exit == 0);
    QVERIFY(cli({"read_value", gold}).out.contains("= 255"));
    QVERIFY(cli({"mono_call", "Game.PlayerStats:TakeDamage", "Putting health back", "arguments=-10",
                 "on=mono:Game.GameManager.instance.player"}).exit == 0);

    r = cli({"mono_method", "Game.PlayerStats:TakeDamage"});
    QVERIFY2(r.exit == 0 && r.out.contains("is compiled at"), qPrintable(r.out + r.err));
    r = cli({"disassemble", "mono:Game.PlayerStats:TakeDamage", "count=2"});
    QVERIFY2(r.exit == 0 && r.out.contains("(C# Game.PlayerStats.TakeDamage+0x0)"), qPrintable(r.out + r.err));
    // The game's own C# (ILSpy), from its assembly on disk: a method, and a whole class.
    r = cli({"csharp_source", "Game.PlayerStats", "method=TakeDamage"});
    QVERIFY2(r.exit == 0 && r.out.contains("public void TakeDamage(float amount)") && r.out.contains("health -= amount;"),
             qPrintable(r.out + r.err));
    r = cli({"csharp_source", "GameManager"});
    QVERIFY2(r.exit == 0 && r.out.contains("public class GameManager") && r.out.contains("public const int MaxPlayers = 4;"),
             qPrintable(r.out + r.err));
    r = cli({"csharp_source", "Game.PlayerStats", "method=Fly"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("has no method or property Fly"), qPrintable(r.out + r.err));
    // A property's getter by its own name (as mono_describe lists it).
    r = cli({"csharp_source", "Game.PlayerStats", "method=get_Health"});
    QVERIFY2(r.exit == 0 && r.out.contains("Health"), qPrintable(r.out + r.err));

    // Decompiled with the class's layout and the method's signature.
    r = cli({"decompile", "mono:Game.PlayerStats:TakeDamage"});
    QVERIFY2(r.exit == 0 && r.out.contains("Game_PlayerStats_TakeDamage(Game_PlayerStats *this,float amount)") &&
                 r.out.contains("this->health = this->health - amount;"),
             qPrintable(r.out + r.err));
    r = cli({"decompile", "mono:Game.GameManager:Update"});
    // (Release builds of the fake game inline TakeDamage; debug builds call it, by name.)
    QVERIFY2(r.exit == 0 && (r.out.contains("this->player->health") ||
                             r.out.contains("Game_PlayerStats_TakeDamage(this->player")),
             qPrintable(r.out + r.err));
    r = cli({"check_script", "[ENABLE]\n\"mono:Game.PlayerStats:TakeDamage\":\ndb 90\n[DISABLE]"});
    QVERIFY2(r.exit == 0 && r.out.contains("C# Game.PlayerStats.TakeDamage"), qPrintable(r.out + r.err));

    // Detaching takes the helper out of the game.
    auto process = mmod::Process::open(pid);
    QVERIFY(mmod::helper_loaded(process));
    QVERIFY(cli({"detach"}).exit == 0);
    QTRY_VERIFY_WITH_TIMEOUT(!mmod::helper_loaded(process), 5000);
    QVERIFY(game.state() == QProcess::Running);
    game.kill();
    game.waitForFinished(5000);
}

// The same tools on an IL2CPP game (the practice program with its fake GameAssembly.dll):
// paths are written il2cpp: (mono: works too).
void CliTest::unityIl2cppGame() {
    QProcess game;
    game.start(QStringLiteral(MMOD_TEST_TARGET_PATH), {QStringLiteral("--il2cpp")});
    QVERIFY(game.waitForStarted(5000));
    QString output;
    for (int i = 0; i < 50 && !output.contains(QStringLiteral("[q] quit")); ++i) {
        game.waitForReadyRead(100);
        output += QString::fromLocal8Bit(game.readAllStandardOutput());
    }
    const auto pid = static_cast<std::uint32_t>(game.processId());
    cli({"stop"});
    QVERIFY(cli({"attach", QString::number(pid)}).exit == 0);
    QVERIFY2(cli({"get_context"}).out.contains("Unity game (IL2CPP): call mono_connect"), qPrintable(cli({"get_context"}).out));
    Run r = cli({"mono_connect", "Testing the Unity tools on IL2CPP"});
    QVERIFY2(r.exit == 0 && r.out.contains("(GameAssembly.dll, 3 assemblies)"), qPrintable(r.out + r.err));

    // Outlines of the game's classes, written from the running game (no C# is left in its files).
    {
        QTemporaryDir outlines;
        QVERIFY(outlines.isValid());
        r = cli({"mono_outline_classes", outlines.filePath("Out")});
        QVERIFY2(r.exit == 0 && r.out.contains("Wrote outlines of"), qPrintable(r.out + r.err));
        QFile stats(outlines.filePath("Out/Assembly-CSharp/Game/PlayerStats.cs"));
        QVERIFY2(stats.open(QIODevice::ReadOnly), qPrintable(r.out));
        const QString text = QString::fromUtf8(stats.readAll());
        QVERIFY2(text.contains("namespace Game") && text.contains("class PlayerStats") && text.contains("TakeDamage(") &&
                     text.contains("// Code: GameAssembly.dll+0x") && text.contains("// 0x"),
                 qPrintable(text));
        r = cli({"mono_outline_classes", outlines.filePath("Out")});
        QVERIFY2(r.exit != 0 && (r.out + r.err).contains("already has files"), qPrintable(r.out + r.err));
    }

    // The scene view: the loaded scene's objects, their children, and changes that undo puts back.
    r = cli({"unity_scene"});
    QVERIFY2(r.exit == 0 && r.out.contains("Scene FakeLevel:") && r.out.contains("-1001  Player  children 1  position 1.5,0,-2") &&
                 r.out.contains("-1004  Secret (inactive)"),
             qPrintable(r.out + r.err));
    r = cli({"unity_scene", "object=-1001"});
    QVERIFY2(r.exit == 0 && r.out.contains("Children:") && r.out.contains("-1002  Hat  children 0  position 1.5,1.79999995"),
             qPrintable(r.out + r.err));
    // The inspector: an object's components, whose fields mono_describe shows.
    QVERIFY2(r.out.contains("Components") && r.out.contains("Transform  il2cpp:object:") && r.out.contains("PlayerHealth  il2cpp:object:"),
             qPrintable(r.out));
    {
        const auto m = QRegularExpression(QStringLiteral(R"(PlayerHealth  (il2cpp:object:[0-9a-f]+))")).match(r.out);
        QVERIFY(m.hasMatch());
        const Run health = cli({"mono_describe", m.captured(1)});
        QVERIFY2(health.exit == 0 && health.out.contains("health: System.Single = 75"), qPrintable(health.out + health.err));
    }
    r = cli({"unity_scene", "object=12345"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("no object with that ID"), qPrintable(r.out + r.err));
    r = cli({"unity_scene_set", "object=-1001", "field=position", "value=3,4.25,-5", "reason=Test moving the player"});
    QVERIFY2(r.exit == 0 && r.out.contains("was 1.5,0,-2"), qPrintable(r.out + r.err));
    QVERIFY2(cli({"unity_scene", "object=-1001"}).out.contains("position 3,4.25,-5"), "the player didn't move");
    r = cli({"unity_scene_set", "object=-1004", "field=active", "value=true", "reason=Test showing a hidden object"});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    QVERIFY(!cli({"unity_scene"}).out.contains("Secret (inactive)"));
    r = cli({"unity_scene_set", "object=-1003", "field=scale", "value=2,2", "reason=Bad value"});
    QVERIFY2(r.exit != 0, qPrintable(r.out + r.err));
    QVERIFY(cli({"undo"}).exit == 0);  // shows Secret again -> hidden
    QVERIFY(cli({"undo"}).exit == 0);  // the player's position
    r = cli({"unity_scene"});
    QVERIFY2(r.out.contains("-1001  Player  children 1  position 1.5,0,-2") && r.out.contains("Secret (inactive)"),
             qPrintable(r.out));
    // Spawning: the loaded prefabs, a copy where the camera looks (approved), and undo taking it out.
    r = cli({"unity_prefabs"});
    QVERIFY2(r.exit == 0 && r.out.contains("-2001  Crate") && !r.out.contains("Lid") && !r.out.contains("Player"),
             qPrintable(r.out + r.err));
    r = cli({"unity_spawn", "object=-2001", "reason=Test spawning a crate"});
    QVERIFY2(r.exit == 0 && r.out.contains("a copy of Crate (ID -2001) is at 0,0,-2"), qPrintable(r.out + r.err));
    QVERIFY2(cli({"unity_scene"}).out.contains("Crate(Clone)"), "the copy isn't in the scene");
    QVERIFY(cli({"undo"}).exit == 0);
    QVERIFY2(!cli({"unity_scene"}).out.contains("Crate(Clone)"), "undo didn't take the copy out");
    r = cli({"unity_spawn", "object=12345", "reason=No such object"});
    QVERIFY2(r.exit != 0, qPrintable(r.out + r.err));
    // The map's walk: every shown object in one call, the top first; hidden ones left out.
    r = cli({"run_lua", "for _, n in ipairs(unity.all()) do print(n.id .. '=' .. n.name) end", "Scene walk", "Test the scene walk"});
    QVERIFY2(r.exit == 0 && r.out.contains("-1001=Player") && r.out.contains("-1002=Hat") && !r.out.contains("Secret") &&
                 r.out.indexOf("-1001=Player") < r.out.indexOf("-1002=Hat"),
             qPrintable(r.out + r.err));

    r = cli({"mono_describe", "Game.GameManager"});
    QVERIFY2(r.exit == 0 && r.out.contains("(il2cpp:Game.GameManager.instance)") && r.out.contains("difficulty: Game.Difficulty = 2"),
             qPrintable(r.out + r.err));
    r = cli({"mono_describe", "il2cpp:Game.GameManager.instance.player"});
    QVERIFY2(r.exit == 0 && r.out.contains("gold: System.Int32 = 250") && r.out.contains("name: System.String = \"Gnome\""),
             qPrintable(r.out + r.err));
    r = cli({"mono_find_objects", "Game.PlayerStats"});
    QVERIFY2(r.exit == 0 && r.out.contains("2 object(s)") && r.out.contains("il2cpp:object:"), qPrintable(r.out + r.err));
    QVERIFY(cli({"read_value", "il2cpp:Game.GameManager.instance.player.inventory.coins"}).out.contains("= 42"));
    QVERIFY(cli({"read_value", "mono:Game.GameManager.instance.level"}).out.contains("= 3"));
    r = cli({"mono_method", "Game.PlayerStats:TakeDamage"});
    QVERIFY2(r.exit == 0 && r.out.contains("\"il2cpp:Game.PlayerStats:TakeDamage\""), qPrintable(r.out + r.err));
    r = cli({"csharp_source", "Game.PlayerStats"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("IL2CPP game"), qPrintable(r.out + r.err));
    r = cli({"decompile", "il2cpp:Game.PlayerStats:TakeDamage"});
    QVERIFY2(r.exit == 0 && r.out.contains("(Game_PlayerStats *this,float amount,MethodInfo *method)") &&
                 r.out.contains("this->health = this->health - amount;"),
             qPrintable(r.out + r.err));
    // Code shared by two methods (Inventory.get_Weight is PlayerStats.get_Health's code): once
    // MMOD has indexed the game's methods, it says so, names a method asked for as that one, and
    // gives calls to it no single method's signature.
    QTRY_VERIFY_WITH_TIMEOUT(cli({"disassemble", "il2cpp:Game.Inventory:get_Weight", "count=1"}).out.contains("code shared with 1+ other method)"), 10000);
    r = cli({"decompile", "il2cpp:Game.Inventory:get_Weight"});
    QVERIFY2(r.exit == 0 && r.out.contains("Game_Inventory_get_Weight(Game_Inventory *this,MethodInfo *method)") &&
                 r.out.contains("this code is also 1+ other C# method"),
             qPrintable(r.out + r.err));
    r = cli({"decompile", "il2cpp:Game.GameManager:Update"});
    QVERIFY2(r.exit == 0 && r.out.contains("_and_1_more(") && r.out.contains("Game_PlayerStats_TakeDamage("),
             qPrintable(r.out + r.err));
    r = cli({"disassemble", "il2cpp:Game.PlayerStats:TakeDamage", "count=2"});
    QVERIFY2(r.exit == 0 && r.out.contains("(C# Game.PlayerStats.TakeDamage+0x0)"), qPrintable(r.out + r.err));

    // An obfuscated class: stand-ins, renamed, saved with the project, back again.
    r = cli({"mono_describe", "Class_SDM0EEAA"});
    QVERIFY2(r.exit == 0 && r.out.contains("class Ns_PJCZG692.Class_SDM0EEAA") && r.out.contains("rename_csharp"),
             qPrintable(r.out + r.err));
    QVERIFY(cli({"rename_csharp", "Class_SDM0EEAA", "Ghost"}).out.contains("Renamed the class"));
    const QString value = QStringLiteral("float_") + QString::fromStdString(mmod::mono::name_code("\xE0\xB4\xA4"));
    r = cli({"rename_csharp", "Ghost." + value, "speed"});
    QVERIFY2(r.exit == 0, qPrintable(r.out + r.err));
    r = cli({"rename_csharp", "Game.PlayerStats", "Hero"});
    QVERIFY2(r.exit != 0 && (r.out + r.err).contains("isn't obfuscated"), qPrintable(r.out + r.err));
    r = cli({"mono_describe", "Ghost"});
    QVERIFY2(r.exit == 0 && r.out.contains("class Ns_PJCZG692.Ghost") && r.out.contains("speed: System.Single"),
             qPrintable(r.out + r.err));
    QTemporaryDir names;
    const QString namesFile = names.filePath("names.mmod");
    QVERIFY(cli({"save_project", namesFile}).exit == 0);
    QFile namesSaved(namesFile);
    QVERIFY(namesSaved.open(QIODevice::ReadOnly));
    const QJsonObject renamed = QJsonDocument::fromJson(namesSaved.readAll()).object().value("names").toObject();
    QCOMPARE(renamed.value("Ns_PJCZG692.Class_SDM0EEAA").toString(), QStringLiteral("Ghost"));
    QCOMPARE(renamed.value("Ns_PJCZG692.Class_SDM0EEAA." + value).toString(), QStringLiteral("speed"));
    QVERIFY(cli({"rename_csharp", "Ghost", ""}).out.contains("again"));
    r = cli({"suggest_csharp_names", "Class_SDM0EEAA"});
    QVERIFY2(r.exit == 0 && r.out.contains("-> Ghost") && r.out.contains("-> Instance") && r.out.contains("Game.GameManager.ghost"),
             qPrintable(r.out + r.err));
    QVERIFY(cli({"mono_describe", "Class_SDM0EEAA"}).out.contains("speed: System.Single"));  // the field keeps its name

    // The cheat library's Unity cheats run in the game, and undoing them puts things back.
    for (const QString& name : {QStringLiteral("Slow motion (Unity)"), QStringLiteral("Double speed (Unity)"),
                                QStringLiteral("Gravity (Unity)"), QStringLiteral("Save spot and go back (Unity)"),
                                QStringLiteral("Free mouse (Unity)"),
                                QStringLiteral("Field of view (Unity)")}) {
        r = cli({"cheat_library", "name=" + name});
        QVERIFY2(r.exit == 0, qPrintable(name + ": " + r.out + r.err));
        const QString script = r.out.section('\n', 1);
        r = cli({"run_lua", script, name, "Testing the cheat library"});
        QVERIFY2(r.exit == 0 && !r.out.contains("error", Qt::CaseInsensitive), qPrintable(name + ": " + r.out + r.err));
        QVERIFY2(cli({"undo"}).exit == 0, qPrintable(name));
    }
    r = cli({"run_lua",
             "print(mono.call('UnityEngine.Time:get_timeScale'), mono.call('UnityEngine.Physics:get_gravity'))",
             "Speed and gravity", "Testing the cheat library"});
    QVERIFY2(r.exit == 0 && r.out.contains("1\t(0.00, -9.81, 0.00)"), qPrintable(r.out + r.err));
    r = cli({"run_lua",
             "local _, cam = mono.call('UnityEngine.Camera:get_main')\n"
             "print(mono.call('UnityEngine.Cursor:get_lockState'), mono.call('UnityEngine.Cursor:get_visible'), "
             "mono.callOn(cam, 'UnityEngine.Camera:get_fieldOfView'))",
             "Mouse and view", "Testing the cheat library"});
    QVERIFY2(r.exit == 0 && r.out.contains("1\t0\t"), qPrintable(r.out + r.err));  // held and hidden again
    auto process = mmod::Process::open(pid);
    QVERIFY(cli({"detach"}).exit == 0);
    QTRY_VERIFY_WITH_TIMEOUT(!mmod::helper_loaded(process), 5000);
    QVERIFY(game.state() == QProcess::Running);
    game.kill();
    game.waitForFinished(5000);
}

// Hunger is on the heap and the EXE points to it (g_survival): pointer_scan finds that chain,
// pointer_rescan keeps it, and the chain reads the value.
void CliTest::pointerChains() {
    cli({"stop"});
    QVERIFY(cli({"attach", QString::number(pid_)}).exit == 0);
    QTemporaryDir dir;
    const QString file = dir.filePath(QStringLiteral("hunger.mmodptr"));
    const QString hunger = QString::number(hungerAt_, 16);
    Run r = cli({"pointer_scan", hunger, "max_depth=2", "file=" + file});
    QVERIFY2(r.exit == 0 && r.out.contains("Found") && r.out.contains("Saved to"), qPrintable(r.out + r.err));
    const auto chain = QRegularExpression(QStringLiteral(R"((MMOD-TestTarget\.exe\+0x[0-9A-F]+ → 0)\b)")).match(r.out);
    QVERIFY2(chain.hasMatch(), qPrintable(r.out));
    QVERIFY(QFileInfo::exists(file));
    r = cli({"pointer_rescan", hunger, "file=" + file});
    QVERIFY2(r.exit == 0 && r.out.contains("still lead to") && r.out.contains(chain.captured(1)), qPrintable(r.out + r.err));
    r = cli({"read_value", chain.captured(1), "type=int32"});
    QVERIFY2(r.exit == 0 && r.out.contains("(int32)"), qPrintable(r.out + r.err));
    // Into the address list with backup chains (repeat backups= for each).
    r = cli({"add_to_address_list", chain.captured(1), "Hunger", "type=int32", "backups=" + chain.captured(1),
             "backups=" + chain.captured(1)});
    QVERIFY2(r.exit == 0 && r.out.contains("with 2 backup chain(s)"), qPrintable(r.out + r.err));
    QVERIFY2(cli({"get_context"}).out.contains("(+2 backups)"), qPrintable(cli({"get_context"}).out));
    // Nothing to rescan in a fresh session without a file.
    cli({"stop"});
    QVERIFY(cli({"attach", QString::number(pid_)}).exit == 0);
    r = cli({"pointer_rescan", hunger});
    QVERIFY2(r.exit == 1 && r.err.contains("pointer_scan first"), qPrintable(r.out + r.err));
}

void CliTest::usageAndErrors() {
    Run r = cli({"frobnicate"});
    QCOMPARE(r.exit, 2);
    QVERIFY(r.err.contains("Unknown command"));
    r = cli({"describe"});
    QCOMPARE(r.exit, 2);
    QVERIFY(r.err.contains("Missing path"));
    r = cli({"scan_results", "max_results=lots"});
    QCOMPARE(r.exit, 2);
    r = cli({"attach", "no-such-program-xyz"});
    QCOMPARE(r.exit, 1);
    QVERIFY(r.err.contains("No running program"));
    r = cli({"read", "player.Health"});  // not attached
    QCOMPARE(r.exit, 1);
    QVERIFY(r.err.contains("Use attach"));
    QCOMPARE(cli({}).exit, 2);
}

void CliTest::mcpServer() {
    QProcess mcp;
    mcp.start(QStringLiteral(MMOD_CLI_PATH), {"mcp"});
    QVERIFY(mcp.waitForStarted(5000));
    int nextId = 1;
    auto rpc = [&](const QString& method, const QJsonObject& params) {
        const int id = nextId++;
        const QJsonObject message{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}};
        mcp.write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
        QByteArray line;
        while (!line.endsWith('\n') && mcp.waitForReadyRead(60000)) line += mcp.readLine();
        const QJsonObject reply = QJsonDocument::fromJson(line).object();
        [&] { QCOMPARE(reply.value("id").toInt(), id); }();
        return reply;
    };
    auto callText = [&](const QString& name, const QJsonObject& arguments, bool* isError = nullptr) {
        const QJsonObject result = rpc("tools/call", {{"name", name}, {"arguments", arguments}}).value("result").toObject();
        if (isError) *isError = result.value("isError").toBool();
        return result.value("content").toArray()[0].toObject().value("text").toString();
    };

    const QJsonObject init = rpc("initialize", {{"protocolVersion", "2025-06-18"}, {"capabilities", QJsonObject{}},
                                                {"clientInfo", QJsonObject{{"name", "test"}, {"version", "1"}}}});
    QCOMPARE(init.value("result").toObject().value("protocolVersion").toString(), QStringLiteral("2025-06-18"));
    QCOMPARE(init.value("result").toObject().value("serverInfo").toObject().value("name").toString(), QStringLiteral("mmod"));
    mcp.write(R"({"jsonrpc":"2.0","method":"notifications/initialized"})" "\n");  // no reply expected

    const QJsonArray tools = rpc("tools/list", {}).value("result").toObject().value("tools").toArray();
    QCOMPARE(names(tools), names(mmod::app::service::Session::allToolDefinitions()));
    for (const auto& t : tools) {
        const QJsonObject o = t.toObject();
        QVERIFY(o.contains("inputSchema"));
        if (o.value("name").toString() == "read_value") QVERIFY(o.value("annotations").toObject().value("readOnlyHint").toBool());
        if (o.value("name").toString() == "write_value") QVERIFY(!o.value("annotations").toObject().value("readOnlyHint").toBool());
    }

    bool isError = true;
    QVERIFY(callText("attach", {{"target", QString::number(pid_)}}, &isError).contains("Unreal Engine 5"));
    QVERIFY(!isError);
    QVERIFY(callText("read_value", {{"target", "player.Ammo"}}).contains("player.Ammo = 30"));

    // Every assistant tool is reachable through MCP (it may need arguments, but it must be known).
    for (const QString& n : names(mmod::app::ai::Toolbox::definitions())) {
        if (n == "write_value" || n == "freeze_value") continue;  // covered above; don't change the game here
        const QString text = callText(n, {});
        QVERIFY2(!text.contains("Unknown tool"), qPrintable(n + ": " + text));
    }

    QCOMPARE(rpc("no/such/method", {}).value("error").toObject().value("code").toInt(), -32601);
    callText("detach", {});
    mcp.closeWriteChannel();  // EOF ends the server
    QVERIFY(mcp.waitForFinished(5000));
    QCOMPARE(mcp.exitCode(), 0);
}

void CliTest::cleanupTestCase() {
    cli({"stop"});
    if (target_.state() != QProcess::NotRunning) {
        target_.kill();
        target_.waitForFinished(5000);
    }
}

QTEST_GUILESS_MAIN(CliTest)
#include "test_cli.moc"
