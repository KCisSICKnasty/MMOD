#include "put_back_dialog.hpp"

#include "game_dump.hpp"

#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

namespace mmod::app {

namespace {
enum What { Check = 0, PutBack = 1, Restore = 2 };
}

PutBackDialog::PutBackDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Put edited files back into a game"));
    setObjectName(QStringLiteral("putBackDialog"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(620, 480);

    auto* intro = new QLabel(
        tr("Pick a folder you dumped a game's files into (Tools > Dump game files) and changed some of them in. The files "
           "you changed go back into the game: files as they were in the game, textures (save them as PNG) and scripts. "
           "Godot 4 games, RPG Maker MV/MZ games (images and sounds encrypted again where the game's are), Ren'Py games "
           "(as loose files in its game folder, which Ren'Py reads first), and Unity "
           "games' text assets and textures (not yet those in asset bundles). Close the game first. The game's own files are backed up first (outside its folder), "
           "and Undo puts them back. For your own single-player modding only; games with anti-cheat are left alone."));
    intro->setWordWrap(true);

    folder_ = new QLineEdit(QSettings().value(QStringLiteral("putBack/folder")).toString());
    folder_->setObjectName(QStringLiteral("putBackFolder"));
    folder_->setPlaceholderText(tr("A folder MMOD dumped a game's files into"));
    auto* browse = new QPushButton(tr("Browse…"));
    browse->setObjectName(QStringLiteral("putBackBrowse"));
    auto* folderRow = new QHBoxLayout;
    folderRow->addWidget(folder_, 1);
    folderRow->addWidget(browse);
    game_ = new QLabel;
    game_->setObjectName(QStringLiteral("putBackGame"));
    game_->setWordWrap(true);
    game_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto* form = new QFormLayout;
    form->addRow(tr("Dump folder:"), folderRow);
    form->addRow(tr("Game:"), game_);

    list_ = new QListWidget;
    list_->setObjectName(QStringLiteral("putBackList"));
    status_ = new QLabel;
    status_->setObjectName(QStringLiteral("putBackStatus"));
    status_->setWordWrap(true);
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);

    check_ = new QPushButton(tr("See what changed"));
    check_->setObjectName(QStringLiteral("putBackCheck"));
    apply_ = new QPushButton(tr("Put back into the game"));
    apply_->setObjectName(QStringLiteral("putBackApply"));
    apply_->setEnabled(false);
    restore_ = new QPushButton(tr("Undo: put the game's own files back"));
    restore_->setObjectName(QStringLiteral("putBackRestore"));
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    buttons->addButton(check_, QDialogButtonBox::ActionRole);
    buttons->addButton(apply_, QDialogButtonBox::ActionRole);
    buttons->addButton(restore_, QDialogButtonBox::ResetRole);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(intro);
    layout->addLayout(form);
    layout->addWidget(new QLabel(tr("Changed since the dump:")));
    layout->addWidget(list_, 1);
    layout->addWidget(status_);
    layout->addWidget(buttons);

    connect(browse, &QPushButton::clicked, this, [this] {
        const QString dir = QFileDialog::getExistingDirectory(this, tr("Choose the dump folder"), folder_->text());
        if (!dir.isEmpty()) folder_->setText(QDir::toNativeSeparators(dir));
    });
    connect(folder_, &QLineEdit::textChanged, this, &PutBackDialog::folderChanged);
    connect(check_, &QPushButton::clicked, this, [this] { run(Check); });
    connect(apply_, &QPushButton::clicked, this, [this] { run(PutBack); });
    connect(restore_, &QPushButton::clicked, this, [this] { run(Restore); });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    folderChanged();
}

void PutBackDialog::folderChanged() {
    list_->clear();
    apply_->setEnabled(false);
    status_->clear();
    const QString folder = folder_->text().trimmed();
    const QString game = folder.isEmpty() ? QString() : dumpedGameFolder(folder);
    if (folder.isEmpty()) game_->setText(tr("(pick the dump folder)"));
    else if (game.isEmpty()) game_->setText(tr("This folder has no mmod-dump.json: dump the game into a new folder to make one."));
    else game_->setText(game);
    check_->setEnabled(!busy_ && !game.isEmpty());
    restore_->setEnabled(!busy_ && !game.isEmpty());
}

void PutBackDialog::run(int what) {
    if (busy_) return;
    const QString folder = folder_->text().trimmed();
    const QString game = dumpedGameFolder(folder);
    if (game.isEmpty()) return;
    QSettings().setValue(QStringLiteral("putBack/folder"), folder);
    setBusy(true);
    status_->setText(what == Check     ? tr("Looking for changed files…")
                     : what == PutBack ? tr("Putting the files back into the game (big games take a while)…")
                                       : tr("Putting the game's own files back…"));
    auto* watcher = new QFutureWatcher<PutBackSummary>(this);
    connect(watcher, &QFutureWatcher<PutBackSummary>::finished, this, [this, watcher, what] {
        watcher->deleteLater();
        finished(what, watcher->result());
    });
    watcher->setFuture(QtConcurrent::run([what, folder, game] {
        if (what == Restore) return restoreGameFiles(game);
        return putBackGameFiles(folder, QString(), what == Check);
    }));
}

void PutBackDialog::finished(int what, const PutBackSummary& summary) {
    setBusy(false);
    QStringList lines;
    if (!summary.ok) lines << summary.error;
    if (what != Restore && summary.ok) {
        list_->clear();
        for (const QString& file : summary.changed) list_->addItem(QDir::toNativeSeparators(file));
        for (const QString& file : summary.skipped) {
            auto* item = new QListWidgetItem(tr("%1 (can't go back yet)").arg(QDir::toNativeSeparators(file)));
            item->setForeground(palette().color(QPalette::Disabled, QPalette::Text));
            list_->addItem(item);
        }
    }
    if (summary.ok) {
        if (what == Check) {
            lines << (summary.changed.isEmpty() ? tr("Nothing to put back.")
                                                : tr("%n file(s) will go back into the game.", nullptr, int(summary.changed.size())));
        } else if (what == PutBack) {
            lines << tr("Done: %n file(s) put back into the game. Undo puts the game's own files back.", nullptr, summary.count);
        } else {
            lines << tr("Done: %n of the game's own file(s) put back.", nullptr, summary.count);
        }
    }
    lines << summary.notes;
    status_->setText(lines.join('\n'));
    apply_->setEnabled(summary.ok && what == Check && !summary.changed.isEmpty());
}

void PutBackDialog::setBusy(bool busy) {
    busy_ = busy;
    const bool known = !dumpedGameFolder(folder_->text().trimmed()).isEmpty();
    check_->setEnabled(!busy && known);
    restore_->setEnabled(!busy && known);
    folder_->setEnabled(!busy);
    if (busy) apply_->setEnabled(false);
}

}  // namespace mmod::app
