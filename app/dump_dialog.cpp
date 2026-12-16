#include "dump_dialog.hpp"

#include "class_outlines.hpp"
#include "game_dump.hpp"
#include "mono_link.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrent>

namespace mmod::app {

namespace {

// Documents\MMOD Dumps\<the game's folder name>, or the folder used last time's parent.
QString defaultOutput(const QString& game) {
    QString root = QSettings().value(QStringLiteral("dump/root")).toString();
    if (root.isEmpty()) {
        root = QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).filePath(QStringLiteral("MMOD Dumps"));
    }
    QString name = QFileInfo(game).fileName();
    if (QFileInfo(game).isFile()) name = QFileInfo(game).completeBaseName();
    return QDir::toNativeSeparators(name.isEmpty() ? root : QDir(root).filePath(name));
}

}  // namespace

DumpDialog::DumpDialog(const QString& gameFolder, std::uint32_t pid, QWidget* parent)
    : QDialog(parent), dump_(new GameDump(this)), pid_(pid), gameFolder_(gameFolder) {
    setWindowTitle(tr("Dump game files"));
    setObjectName(QStringLiteral("dumpDialog"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(640, 560);

    auto* intro = new QLabel(tr("Copies what's in a game's files out into a folder, in forms you can open: its C# code as "
                                "C# projects, textures as PNG, 3D models as OBJ, sounds as OGG/WAV/MP3, and its text, "
                                "fonts and videos (Unity, Godot, GameMaker, RPG Maker MV/MZ and Ren'Py games; for Unreal games, the files in their .pak and "
                                ".utoc containers listed and the readable ones copied out). Only the files on disk are read: the game "
                                "itself isn't touched (it can be running or not), and nothing is written into its "
                                "folder (Tools > Put edited files back into a game does that, for files you change "
                                "here). Big games can come to many gigabytes. For your own modding and study only: "
                                "what's dumped belongs to the game's makers."));
    intro->setWordWrap(true);

    game_ = new QLineEdit(QDir::toNativeSeparators(gameFolder));
    game_->setObjectName(QStringLiteral("dumpGameFolder"));
    game_->setPlaceholderText(tr("The folder the game's .exe is in"));
    auto* browseGame = new QPushButton(tr("Browse…"));
    browseGame->setObjectName(QStringLiteral("dumpGameBrowse"));
    output_ = new QLineEdit(gameFolder.isEmpty() ? QString() : defaultOutput(gameFolder));
    output_->setObjectName(QStringLiteral("dumpOutputFolder"));
    output_->setPlaceholderText(tr("A new or empty folder"));
    auto* browseOutput = new QPushButton(tr("Browse…"));
    browseOutput->setObjectName(QStringLiteral("dumpOutputBrowse"));
    space_ = new QLabel;
    space_->setObjectName(QStringLiteral("dumpSpace"));

    auto* gameRow = new QHBoxLayout;
    gameRow->addWidget(game_, 1);
    gameRow->addWidget(browseGame);
    auto* outputRow = new QHBoxLayout;
    outputRow->addWidget(output_, 1);
    outputRow->addWidget(browseOutput);
    auto* form = new QFormLayout;
    form->addRow(tr("Game:"), gameRow);
    form->addRow(tr("Into:"), outputRow);
    form->addRow(QString(), space_);

    auto* kindsBox = new QGroupBox(tr("What to dump"));
    auto* kindsGrid = new QGridLayout(kindsBox);
    const QStringList kinds = dumpKinds();
    const QStringList ticked = QSettings().value(QStringLiteral("dump/kinds"), kinds).toStringList();
    for (int i = 0; i < kinds.size(); ++i) {
        auto* box = new QCheckBox(dumpKindLabel(kinds[i]));
        box->setObjectName(QStringLiteral("dumpKind_") + kinds[i]);
        box->setChecked(ticked.contains(kinds[i]));
        kinds_[kinds[i]] = box;
        kindsGrid->addWidget(box, i / 2, i % 2);
    }
    kinds_[QStringLiteral("scripts")]->setToolTip(
        tr("Unity (Mono) games: each of the game's assemblies as a C# project (ILSpy's decompiler); IL2CPP games have no "
           "C# left in their files: connected in the Unity tab, outlines of their classes come from the running game. Godot games: their GDScript (compiled scripts turned back into text, without "
           "comments), or a C# game's code as C# projects. RPG Maker MV/MZ games: the engine's and the plugins' JavaScript. Ren'Py games: their .rpy scripts (scripts "
           "kept only compiled, as .rpyc, are copied as they are)."));
    kinds_[QStringLiteral("textures")]->setToolTip(tr("Every texture, sprite sheet and font atlas, as a PNG (copies once)."));
    kinds_[QStringLiteral("models")]->setToolTip(tr("Every mesh, as an OBJ file with its UVs and normals (no materials or bones)."));
    kinds_[QStringLiteral("audio")]->setToolTip(tr("Every sound and music track: OGG (Vorbis), WAV or MP3, as the game has it."));
    kinds_[QStringLiteral("text")]->setToolTip(tr("Text assets: data tables, dialogue, JSON, and binary data files the game reads (RPG Maker: the "
                                                          "database, maps and events in data/; GameMaker: every string in "
                                                          "data.win and lists of its sprites, sounds, objects, rooms and code)."));
    kinds_[QStringLiteral("other")]->setToolTip(
        tr("Unity games: fonts and videos. Godot games: every file in the game's pack as it is. RPG Maker games: "
           "the rest of the game's files (fonts, videos)."));
    allAssemblies_ = new QCheckBox(tr("Also Unity's and .NET's own assemblies"));
    allAssemblies_->setObjectName(QStringLiteral("dumpAllAssemblies"));
    allAssemblies_->setToolTip(tr("Unity (Mono) games: normally only the game's own code (and its plugins) is decompiled."));
    kindsGrid->addWidget(allAssemblies_, (kinds.size() + 1) / 2, 0, 1, 2);

    progress_ = new QProgressBar;
    progress_->setObjectName(QStringLiteral("dumpProgress"));
    progress_->setRange(0, 1);
    progress_->setValue(0);
    status_ = new QLabel;
    status_->setObjectName(QStringLiteral("dumpStatus"));
    status_->setWordWrap(true);
    log_ = new QPlainTextEdit;
    log_->setObjectName(QStringLiteral("dumpLog"));
    log_->setReadOnly(true);

    start_ = new QPushButton(tr("Dump"));
    start_->setObjectName(QStringLiteral("dumpStart"));
    start_->setDefault(true);
    open_ = new QPushButton(tr("Open the folder"));
    open_->setObjectName(QStringLiteral("dumpOpenFolder"));
    open_->setEnabled(false);
    close_ = new QPushButton(tr("Close"));
    auto* buttons = new QHBoxLayout;
    buttons->addWidget(open_);
    buttons->addStretch(1);
    buttons->addWidget(start_);
    buttons->addWidget(close_);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(intro);
    layout->addLayout(form);
    layout->addWidget(kindsBox);
    layout->addWidget(progress_);
    layout->addWidget(status_);
    layout->addWidget(log_, 1);
    layout->addLayout(buttons);

    connect(browseGame, &QPushButton::clicked, this, [this] {
        const QString folder = QFileDialog::getExistingDirectory(this, tr("The game's folder (where its .exe is)"), game_->text());
        if (folder.isEmpty()) return;
        game_->setText(QDir::toNativeSeparators(folder));
        output_->setText(defaultOutput(folder));
    });
    connect(browseOutput, &QPushButton::clicked, this, [this] {
        const QString folder = QFileDialog::getExistingDirectory(this, tr("Dump into"), output_->text());
        if (!folder.isEmpty()) output_->setText(QDir::toNativeSeparators(folder));
    });
    connect(output_, &QLineEdit::textChanged, this, &DumpDialog::updateSpace);
    connect(start_, &QPushButton::clicked, this, &DumpDialog::startOrStop);
    connect(open_, &QPushButton::clicked, this, [this] { QDesktopServices::openUrl(QUrl::fromLocalFile(output_->text())); });
    connect(close_, &QPushButton::clicked, this, &QDialog::close);

    connect(dump_, &GameDump::engineFound, this, [this](const QString& engine) { log_->appendPlainText(tr("The game: %1").arg(engine)); });
    connect(dump_, &GameDump::progress, this, [this](int done, int total, const QString& what) {
        progress_->setRange(0, std::max(total, 1));
        progress_->setValue(done);
        if (done < total) log_->appendPlainText(tr("%1 (%2 of %3)…").arg(what).arg(done + 1).arg(total));
    });
    connect(dump_, &GameDump::wrote, this, [this](const QString&, const QString& file) {
        ++written_;
        lastFile_ = file;
        status_->setText(tr("%n file(s) written; the latest: %1", nullptr, static_cast<int>(written_)).arg(file));
    });
    connect(dump_, &GameDump::note, this, [this](const QString& text) { log_->appendPlainText(text); });
    connect(dump_, &GameDump::finished, this, &DumpDialog::finished);
    updateSpace();
}

void DumpDialog::updateSpace() {
    // The nearest folder that's there says which drive it's on.
    QDir dir(output_->text());
    while (!dir.exists() && dir.cdUp()) {}
    const QStorageInfo drive(dir);
    space_->setText(drive.isValid() ? tr("%1 free on %2").arg(QLocale().formattedDataSize(drive.bytesAvailable()), drive.rootPath())
                                    : QString());
}

void DumpDialog::setRunning(bool running) {
    start_->setText(running ? tr("Stop") : tr("Dump"));
    game_->setEnabled(!running);
    output_->setEnabled(!running);
    for (auto* box : kinds_) box->setEnabled(!running);
    allAssemblies_->setEnabled(!running);
    close_->setEnabled(!running);
}

void DumpDialog::startOrStop() {
    if (dump_->running()) {
        dump_->cancel();
        return;
    }
    if (outlining_) {
        stopOutlines_ = true;
        return;
    }
    DumpRequest request;
    request.game = game_->text().trimmed();
    request.output = output_->text().trimmed();
    for (auto it = kinds_.begin(); it != kinds_.end(); ++it) {
        if (it.value()->isChecked()) request.kinds << it.key();
    }
    request.allAssemblies = allAssemblies_->isChecked();
    if (request.game.isEmpty() || request.output.isEmpty()) {
        QMessageBox::information(this, windowTitle(), tr("Choose the game's folder and a folder to dump into."));
        return;
    }
    if (request.kinds.isEmpty()) {
        QMessageBox::information(this, windowTitle(), tr("Tick at least one kind of file to dump."));
        return;
    }
    const QDir out(request.output);
    if (out.exists() && !out.isEmpty()) {
        const auto answer = QMessageBox::question(
            this, windowTitle(),
            tr("%1 already has files in it. Dump into it anyway? Files of the same name are replaced; others are left.")
                .arg(QDir::toNativeSeparators(request.output)));
        if (answer != QMessageBox::Yes) return;
    }
    QSettings().setValue(QStringLiteral("dump/kinds"), request.kinds);
    QSettings().setValue(QStringLiteral("dump/root"), QFileInfo(request.output).absolutePath());
    QString error;
    log_->clear();
    written_ = 0;
    status_->clear();
    progress_->setRange(0, 0);  // busy until it says how far it is
    if (!dump_->start(request, &error)) {
        progress_->setRange(0, 1);
        QMessageBox::warning(this, windowTitle(), error);
        return;
    }
    open_->setEnabled(false);
    setRunning(true);
}

void DumpDialog::finished(const DumpSummary& summary) {
    // IL2CPP: no C# in the files, but outlines of its classes from the running game, when connected.
    if (summary.ok && summary.engine.contains(QStringLiteral("IL2CPP")) && kinds_[QStringLiteral("scripts")]->isChecked()) {
        const bool same = !gameFolder_.isEmpty() &&
                          QDir::cleanPath(gameFolder_).compare(QDir::cleanPath(game_->text().trimmed()), Qt::CaseInsensitive) == 0;
        if (!same || !pid_ || !MonoLink::instance().client(pid_)) {
            log_->appendPlainText(tr("To also get outlines of its C# classes (fields, methods, where their code is), attach to the "
                                     "running game, connect in the Unity tab, and dump again."));
        } else {
            log_->appendPlainText(tr("Writing outlines of the game's C# classes, from the running game…"));
            outlining_ = true;
            stopOutlines_ = false;
            const QString folder = QDir(output_->text().trimmed()).filePath(QStringLiteral("Scripts"));
            const bool all = allAssemblies_->isChecked();
            const std::uint32_t pid = pid_;
            QPointer<DumpDialog> self(this);
            auto progress = [self](int done, int total, const QString&) {
                QMetaObject::invokeMethod(qApp, [self, done, total] {
                    if (!self) return;
                    self->progress_->setRange(0, std::max(total, 1));
                    self->progress_->setValue(done);
                });
            };
            auto* watcher = new QFutureWatcher<OutlineSummary>(this);
            connect(watcher, &QFutureWatcher<OutlineSummary>::finished, this, [this, watcher, summary] {
                const OutlineSummary outlines = watcher->result();
                watcher->deleteLater();
                outlining_ = false;
                log_->appendPlainText(outlines.text());
                done(outlines.ok, outlines.ok ? summary.text().section('\n', 0, 0) + ' ' + outlines.text().section('\n', 0, 0)
                                              : outlines.text());
            });
            watcher->setFuture(QtConcurrent::run([pid, folder, all, progress, stop = &stopOutlines_] {
                return writeClassOutlinesOf(pid, folder, all, stop, progress);
            }));
            return;
        }
    }
    done(summary.ok, summary.ok ? summary.text().section('\n', 0, 0) : summary.error);
}

void DumpDialog::done(bool ok, const QString& text) {
    setRunning(false);
    progress_->setRange(0, 1);
    progress_->setValue(ok ? 1 : 0);
    status_->setText(text);
    if (ok) log_->appendPlainText(tr("Done."));
    open_->setEnabled(QDir(output_->text()).exists());
    updateSpace();
}

}  // namespace mmod::app
