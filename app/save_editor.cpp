#include "save_editor.hpp"

#include <QCloseEvent>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHash>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollBar>
#include <QSettings>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>

#include <cmath>
#include <cstring>
#include <stdexcept>

namespace mmod::app {
namespace {

constexpr int kBytesPerRow = 16;
constexpr int kMaxRowsShown = 2000;
constexpr qsizetype kMaxResults = 1'000'000;
constexpr qsizetype kMaxStructured = 64 << 20;  // named values for files up to 64 MB

QString kindName(SaveField::Kind kind) {
    switch (kind) {
    case SaveField::Kind::Whole: return SaveEditor::tr("Whole number");
    case SaveField::Kind::Number: return SaveEditor::tr("Number");
    case SaveField::Kind::Text: return SaveEditor::tr("Text");
    case SaveField::Kind::TrueFalse: return SaveEditor::tr("True/false");
    case SaveField::Kind::Numbers: return SaveEditor::tr("Numbers");
    case SaveField::Kind::Other: break;
    }
    return SaveEditor::tr("Other");
}

struct TypeChoice {
    mmod::ValueType type;
    const char* label;
};
const TypeChoice kTypes[] = {
    {mmod::ValueType::Int32, QT_TRANSLATE_NOOP("SaveEditor", "4 Bytes")},
    {mmod::ValueType::Int16, QT_TRANSLATE_NOOP("SaveEditor", "2 Bytes")},
    {mmod::ValueType::Int8, QT_TRANSLATE_NOOP("SaveEditor", "Byte")},
    {mmod::ValueType::Int64, QT_TRANSLATE_NOOP("SaveEditor", "8 Bytes")},
    {mmod::ValueType::Float, QT_TRANSLATE_NOOP("SaveEditor", "Float")},
    {mmod::ValueType::Double, QT_TRANSLATE_NOOP("SaveEditor", "Double")},
    {mmod::ValueType::Text, QT_TRANSLATE_NOOP("SaveEditor", "Text")},
    {mmod::ValueType::Text16, QT_TRANSLATE_NOOP("SaveEditor", "Text (UTF-16)")},
    {mmod::ValueType::Bytes, QT_TRANSLATE_NOOP("SaveEditor", "Bytes")},
    {mmod::ValueType::Bool, QT_TRANSLATE_NOOP("SaveEditor", "True/false")},
};

bool matches(const mmod::ParsedValue& v, const char* p) {
    if (v.type == mmod::ValueType::Float) {
        float f;
        std::memcpy(&f, p, 4);
        return std::abs(static_cast<double>(f) - v.real) <= v.tolerance;
    }
    if (v.type == mmod::ValueType::Double) {
        double d;
        std::memcpy(&d, p, 8);
        return std::abs(d - v.real) <= v.tolerance;
    }
    for (std::size_t i = 0; i < v.bytes.size(); ++i) {
        if (!v.mask.empty() && !v.mask[i]) continue;
        if (static_cast<char>(v.bytes[i]) != p[i]) return false;
    }
    return true;
}

}  // namespace

// ---- FileHexView ---------------------------------------------------------------------------

FileHexView::FileHexView(QWidget* parent) : QAbstractScrollArea(parent) {
    setObjectName(QStringLiteral("saveHexView"));
    setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    verticalScrollBar()->setSingleStep(1);
}

int FileHexView::lineHeight() const { return fontMetrics().height() + 2; }
int FileHexView::charWidth() const { return fontMetrics().horizontalAdvance(QLatin1Char('0')); }

QSize FileHexView::sizeHint() const {
    return {charWidth() * (10 + kBytesPerRow * 3 + 2 + kBytesPerRow) + 30, lineHeight() * 24};
}

void FileHexView::setData(const QByteArray* data) {
    data_ = data;
    updateScroll();
    viewport()->update();
}

void FileHexView::updateScroll() {
    const qint64 rows = data_ ? (data_->size() + kBytesPerRow - 1) / kBytesPerRow : 0;
    const int visible = std::max(1, viewport()->height() / lineHeight());
    verticalScrollBar()->setRange(0, static_cast<int>(std::max<qint64>(0, rows - visible)));
    verticalScrollBar()->setPageStep(visible);
}

void FileHexView::resizeEvent(QResizeEvent* event) {
    QAbstractScrollArea::resizeEvent(event);
    updateScroll();
}

void FileHexView::select(qint64 offset, int length) {
    selected_ = offset;
    selectedLength_ = std::max(1, length);
    const int row = static_cast<int>(offset / kBytesPerRow);
    const int top = verticalScrollBar()->value();
    const int visible = std::max(1, viewport()->height() / lineHeight());
    if (row < top || row >= top + visible) verticalScrollBar()->setValue(std::max(0, row - visible / 3));
    viewport()->update();
}

void FileHexView::mousePressEvent(QMouseEvent* event) {
    if (!data_) return;
    const int cw = charWidth();
    const int row = verticalScrollBar()->value() + static_cast<int>(event->position().y()) / lineHeight();
    const int x = static_cast<int>(event->position().x()) - 4 - cw * 10;
    int column = -1;
    if (x >= 0 && x < cw * kBytesPerRow * 3) column = x / (cw * 3);
    const int textX = x - cw * (kBytesPerRow * 3 + 2);
    if (textX >= 0 && textX < cw * kBytesPerRow) column = textX / cw;
    if (column < 0) return;
    const qint64 offset = static_cast<qint64>(row) * kBytesPerRow + column;
    if (offset >= data_->size()) return;
    select(offset, selectedLength_);
    emit selectionChanged(offset);
}

void FileHexView::paintEvent(QPaintEvent*) {
    QPainter p(viewport());
    const QPalette pal = palette();
    p.fillRect(viewport()->rect(), pal.base());
    if (!data_) return;
    const int cw = charWidth();
    const int lh = lineHeight();
    const int ascent = fontMetrics().ascent();
    const int first = verticalScrollBar()->value();
    const int rows = viewport()->height() / lh + 1;
    QColor muted = pal.text().color();
    muted.setAlphaF(0.55);
    QColor mark = pal.link().color();
    mark.setAlphaF(0.30);
    for (int r = 0; r < rows; ++r) {
        const qint64 start = static_cast<qint64>(first + r) * kBytesPerRow;
        if (start >= data_->size()) break;
        const int y = r * lh;
        p.setPen(muted);
        p.drawText(4, y + ascent + 1, QStringLiteral("%1").arg(start, 8, 16, QLatin1Char('0')).toUpper());
        for (int c = 0; c < kBytesPerRow && start + c < data_->size(); ++c) {
            const qint64 at = start + c;
            const auto byte = static_cast<unsigned char>(data_->at(at));
            const int hx = 4 + cw * (10 + c * 3);
            const int tx = 4 + cw * (10 + kBytesPerRow * 3 + 2 + c);
            const bool inSelection = selected_ >= 0 && at >= selected_ && at < selected_ + selectedLength_;
            if (inSelection || marks_.contains(at)) {
                const QColor fill = inSelection ? pal.highlight().color() : mark;
                p.fillRect(hx - 1, y, cw * 2 + 2, lh, fill);
                p.fillRect(tx, y, cw, lh, fill);
            }
            p.setPen(inSelection ? pal.highlightedText().color() : pal.text().color());
            p.drawText(hx, y + ascent + 1, QStringLiteral("%1").arg(byte, 2, 16, QLatin1Char('0')).toUpper());
            p.drawText(tx, y + ascent + 1, byte >= 32 && byte < 127 ? QString(QLatin1Char(static_cast<char>(byte))) : QStringLiteral("."));
        }
    }
}

// ---- SaveEditor ----------------------------------------------------------------------------

SaveEditor::SaveEditor(QWidget* parent) : QDialog(parent) {
    setObjectName(QStringLiteral("saveEditor"));
    setAttribute(Qt::WA_DeleteOnClose);
    auto* layout = new QHBoxLayout(this);
    auto* splitter = new QSplitter;
    hex_ = new FileHexView;
    hex_->setData(&data_);
    // Named values (saves with structure) and the bytes.
    views_ = new QTabWidget;
    views_->setObjectName(QStringLiteral("saveViews"));
    auto* valuesPage = new QWidget;
    auto* valuesColumn = new QVBoxLayout(valuesPage);
    fieldsNote_ = new QLabel;
    fieldsNote_->setObjectName(QStringLiteral("saveFieldsNote"));
    fieldsNote_->setWordWrap(true);
    valuesColumn->addWidget(fieldsNote_);
    fieldFilter_ = new QLineEdit;
    fieldFilter_->setObjectName(QStringLiteral("saveFieldFilter"));
    fieldFilter_->setPlaceholderText(tr("Show only names or values containing…"));
    fieldFilter_->setClearButtonEnabled(true);
    valuesColumn->addWidget(fieldFilter_);
    fieldsTable_ = new QTableWidget(0, 3);
    fieldsTable_->setObjectName(QStringLiteral("saveFieldsTable"));
    fieldsTable_->setHorizontalHeaderLabels({tr("Name"), tr("Value"), tr("Kind")});
    fieldsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    fieldsTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    fieldsTable_->setColumnWidth(0, 280);
    fieldsTable_->verticalHeader()->hide();
    fieldsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    fieldsTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    fieldsTable_->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed |
                                  QAbstractItemView::AnyKeyPressed);
    fieldsTable_->setToolTip(tr("Double-click a value to change it. Save writes the file."));
    valuesColumn->addWidget(fieldsTable_, 1);
    views_->addTab(valuesPage, tr("Values"));
    views_->addTab(hex_, tr("Bytes"));
    splitter->addWidget(views_);

    auto* side = new QWidget;
    auto* column = new QVBoxLayout(side);
    fileLabel_ = new QLabel(tr("No file open."));
    fileLabel_->setObjectName(QStringLiteral("saveFileLabel"));
    fileLabel_->setWordWrap(true);
    column->addWidget(fileLabel_);
    auto* note = new QLabel(tr("Many games check or pack their saves, so a changed save may not load. MMOD keeps "
                               "a backup of the original the first time you save."));
    note->setWordWrap(true);
    column->addWidget(note);
    auto* fileButtons = new QHBoxLayout;
    auto* open = new QPushButton(tr("Open…"));
    auto* compare = new QPushButton(tr("Compare with…"));
    compare->setObjectName(QStringLiteral("saveCompareButton"));
    compare->setToolTip(tr("List the bytes that differ from another save (save once, play, save again)"));
    saveButton_ = new QPushButton(tr("Save"));
    saveButton_->setObjectName(QStringLiteral("saveWriteButton"));
    fileButtons->addWidget(open);
    fileButtons->addWidget(compare);
    fileButtons->addWidget(saveButton_);
    column->addLayout(fileButtons);

    auto* form = new QFormLayout;
    value_ = new QLineEdit;
    value_->setObjectName(QStringLiteral("saveValueEdit"));
    value_->setPlaceholderText(tr("e.g. 250"));
    type_ = new QComboBox;
    type_->setObjectName(QStringLiteral("saveTypeCombo"));
    for (const auto& t : kTypes) type_->addItem(tr(t.label), static_cast<int>(t.type));
    was_ = new QLineEdit;
    was_->setObjectName(QStringLiteral("saveWasEdit"));
    was_->setPlaceholderText(tr("what it was before, in the other save (e.g. 1250)"));
    was_->setToolTip(tr("For Find change: the value before, in the save you compared with"));
    form->addRow(tr("Value:"), value_);
    form->addRow(tr("Was:"), was_);
    form->addRow(tr("Type:"), type_);
    column->addLayout(form);
    auto* findButtons = new QHBoxLayout;
    auto* find = new QPushButton(tr("Find"));
    find->setObjectName(QStringLiteral("saveFindButton"));
    auto* narrow = new QPushButton(tr("Reload and narrow"));
    narrow->setObjectName(QStringLiteral("saveNarrowButton"));
    narrow->setToolTip(tr("After saving again in the game: reload the file and keep the results that now hold "
                          "this value"));
    auto* findChangeButton = new QPushButton(tr("Find change"));
    findChangeButton->setObjectName(QStringLiteral("saveFindChangeButton"));
    findChangeButton->setToolTip(tr("After Compare with: the places that held Was in the other save and hold Value "
                                    "in this one (e.g. your gold went from 1250 to 1000)"));
    findButtons->addWidget(find);
    findButtons->addWidget(narrow);
    findButtons->addWidget(findChangeButton);
    column->addLayout(findButtons);

    table_ = new QTableWidget(0, 3);
    table_->setObjectName(QStringLiteral("saveResultsTable"));
    table_->setHorizontalHeaderLabels({tr("Offset"), tr("Value"), tr("In the other save")});
    table_->setColumnHidden(2, true);
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->verticalHeader()->hide();
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    column->addWidget(table_, 1);

    auto* editRow = new QHBoxLayout;
    auto* newValue = new QLineEdit;
    newValue->setObjectName(QStringLiteral("saveNewValueEdit"));
    newValue->setPlaceholderText(tr("New value for the selected offset"));
    auto* apply = new QPushButton(tr("Change"));
    apply->setObjectName(QStringLiteral("saveChangeButton"));
    editRow->addWidget(newValue, 1);
    editRow->addWidget(apply);
    column->addLayout(editRow);
    status_ = new QLabel;
    status_->setObjectName(QStringLiteral("saveStatus"));
    status_->setWordWrap(true);
    column->addWidget(status_);
    splitter->addWidget(side);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    layout->addWidget(splitter);

    auto report = [this](bool ok, const QString& error, const QString& done) {
        status_->setText(ok ? done : error);
    };
    connect(open, &QPushButton::clicked, this, [this] {
        if (modified_ && QMessageBox::question(this, tr("Save file"), tr("Discard your changes to this save?")) !=
                             QMessageBox::Yes) {
            return;
        }
        const QString path = QFileDialog::getOpenFileName(this, tr("Open a save file"),
                                                          QSettings().value("saveEditor/folder").toString());
        if (path.isEmpty()) return;
        QSettings().setValue("saveEditor/folder", QFileInfo(path).absolutePath());
        QString error;
        if (!openFile(path, &error)) QMessageBox::warning(this, tr("Save file"), error);
    });
    connect(compare, &QPushButton::clicked, this, [this, report] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Compare with another save"),
                                                          QFileInfo(path_).absolutePath());
        if (path.isEmpty()) return;
        QString error;
        const int n = compareWith(path, &error);
        QString done = tr("%n difference(s) from %1.", nullptr, n).arg(QFileInfo(path).fileName());
        if (fields_.format != SaveFormat::None) {
            done += QLatin1Char(' ') + tr("%n named value(s) differ (highlighted in Values).", nullptr,
                                          static_cast<int>(changedFields_.size()));
        }
        report(n >= 0, error, done);
    });
    connect(findChangeButton, &QPushButton::clicked, this, [this, report] {
        QString error;
        const int n = findChange(was_->text(), value_->text(), currentType(), &error);
        report(n >= 0, error,
               n >= kMaxResults ? tr("Stopped at %L1 places: try a rarer change.").arg(n)
                                : tr("Found %n place(s) that went from %1 to %2.", nullptr, n)
                                      .arg(was_->text().trimmed(), value_->text().trimmed()));
    });
    // Compared results are shown as the type picked: changing it reads them again.
    connect(type_, &QComboBox::currentIndexChanged, this, [this] {
        if (!compared_) return;
        resultType_ = currentType();
        resultLength_ = currentLength(resultType_);
        showResults();
    });
    connect(find, &QPushButton::clicked, this, [this, report] {
        QString error;
        const int n = this->find(value_->text(), currentType(), false, &error);
        report(n >= 0, error,
               n >= kMaxResults ? tr("Stopped at %L1 places: that value is all over this file. Try a rarer one.").arg(n)
                                : tr("Found %n place(s).", nullptr, n));
    });
    connect(narrow, &QPushButton::clicked, this, [this, report] {
        QString error;
        const int n = this->find(value_->text(), currentType(), true, &error);
        report(n >= 0, error, tr("%n place(s) left.", nullptr, n));
    });
    connect(table_, &QTableWidget::currentCellChanged, this, [this](int row) {
        if (row < 0 || row >= results_.size()) return;
        hex_->select(results_[row], resultLength_);
        views_->setCurrentWidget(hex_);
    });
    connect(fieldFilter_, &QLineEdit::textChanged, this, [this] { filterFields(); });
    connect(fieldsTable_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if (fillingFields_ || item->column() != 1) return;
        const int index = item->data(Qt::UserRole).toInt();
        const QString path = index >= 0 && index < fields_.fields.size() ? fields_.fields[index].path : QString();
        // Later, so the table isn't rebuilt while it's still finishing this edit.
        QMetaObject::invokeMethod(this, [this, index, text = item->text(), path] {
            QString error;
            if (setField(index, text, &error)) {
                status_->setText(tr("Changed %1. Save to write it to the file.").arg(path));
            } else {
                status_->setText(error);
                refreshFields();  // shows the value as it is again
            }
        }, Qt::QueuedConnection);
    });
    connect(apply, &QPushButton::clicked, this, [this, newValue, report] {
        const qint64 offset = hex_->selected();
        if (offset < 0) {
            status_->setText(tr("Choose a result or click a byte first."));
            return;
        }
        QString error;
        const bool ok = setValue(offset, currentType(), newValue->text(), &error);
        report(ok, error, tr("Changed %1. Save to write it to the file.").arg(offset, 0, 16));
    });
    connect(saveButton_, &QPushButton::clicked, this, [this, report] {
        QString error;
        const bool ok = save(&error);
        report(ok, error, tr("Saved. The original is kept as %1.").arg(QFileInfo(backupPath()).fileName()));
    });
    resize(1100, 640);
    updateTitle();
}

QString SaveEditor::backupPath() const {
    return path_.isEmpty() ? QString() : path_ + QStringLiteral(".mmod-backup");
}

void SaveEditor::updateTitle() {
    setWindowTitle(path_.isEmpty() ? tr("Save file editor")
                                   : tr("Save file editor: %1%2").arg(QFileInfo(path_).fileName(),
                                                                      modified_ ? QStringLiteral("*") : QString()));
    saveButton_->setEnabled(modified_);
}

mmod::ValueType SaveEditor::currentType() const {
    return static_cast<mmod::ValueType>(type_->currentData().toInt());
}

bool SaveEditor::openFile(const QString& path, QString* error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = tr("Can't open %1: %2").arg(QDir::toNativeSeparators(path), file.errorString());
        return false;
    }
    if (file.size() > (qint64{1} << 30)) {
        if (error) *error = tr("This file is over 1 GB; that's too big for a save file editor.");
        return false;
    }
    data_ = file.readAll();
    packing_ = SavePacking::None;
    if (auto unpacked = unpack_save(data_)) {
        packing_ = unpacked->packing;
        data_ = std::move(unpacked->inside);
    }
    const QString was = path_;
    path_ = QFileInfo(path).absoluteFilePath();
    if (was.compare(path_, Qt::CaseInsensitive) != 0) {
        other_.clear();  // compared with another file
        otherName_.clear();
    }
    modified_ = false;
    compared_ = false;
    results_.clear();
    changedFields_.clear();
    hex_->setData(&data_);
    hex_->setMarks({});
    hex_->select(-1, 1);
    showResults();
    fileLabel_->setText(packing_ == SavePacking::None
                            ? tr("%1 (%L2 bytes)").arg(QDir::toNativeSeparators(path_)).arg(data_.size())
                            : tr("%1 (%2: shown unpacked, %L3 bytes; saving packs it again)")
                                  .arg(QDir::toNativeSeparators(path_), save_packing_name(packing_))
                                  .arg(data_.size()));
    refreshFields();
    views_->setCurrentIndex(fields_.format != SaveFormat::None ? 0 : 1);
    updateTitle();
    return true;
}

void SaveEditor::refreshFields() {
    fields_ = data_.size() <= kMaxStructured ? read_save_fields(data_) : SaveFields{};
    QString note;
    if (path_.isEmpty()) {
        note = tr("No file open.");
    } else if (data_.size() > kMaxStructured) {
        note = tr("This file is too big to show as named values; use Bytes.");
    } else if (fields_.format == SaveFormat::None) {
        note = tr("MMOD doesn't see named values in this file (it may be packed or in the game's own format). "
                  "Use Bytes to find and change values.");
    } else {
        note = tr("%1: %Ln value(s). Double-click a value to change it.", nullptr, fields_.fields.size())
                   .arg(save_format_name(fields_.format));
        if (fields_.truncated) note += QLatin1Char(' ') + tr("Only the first %L1 are shown.").arg(fields_.fields.size());
    }
    fieldsNote_->setText(note);
    views_->setTabText(0, fields_.format == SaveFormat::None ? tr("Values") : tr("Values (%1)").arg(save_format_name(fields_.format)));

    fillingFields_ = true;
    fieldsTable_->setRowCount(static_cast<int>(fields_.fields.size()));
    for (int r = 0; r < fields_.fields.size(); ++r) {
        const SaveField& f = fields_.fields[r];
        auto* name = new QTableWidgetItem(f.path);
        name->setFlags(name->flags() & ~Qt::ItemIsEditable);
        auto* value = new QTableWidgetItem(f.value);
        value->setData(Qt::UserRole, r);
        if (!f.editable) {
            value->setFlags(value->flags() & ~Qt::ItemIsEditable);
            value->setToolTip(tr("MMOD can't change this kind of value."));
        }
        auto* kind = new QTableWidgetItem(kindName(f.kind));
        kind->setFlags(kind->flags() & ~Qt::ItemIsEditable);
        if (changedFields_.contains(f.path)) {
            for (auto* item : {name, value, kind}) {
                QFont bold = item->font();
                bold.setBold(true);
                item->setFont(bold);
                item->setBackground(QColor(255, 236, 160));
                item->setForeground(Qt::black);
            }
        }
        fieldsTable_->setItem(r, 0, name);
        fieldsTable_->setItem(r, 1, value);
        fieldsTable_->setItem(r, 2, kind);
    }
    fillingFields_ = false;
    filterFields();
}

void SaveEditor::filterFields() {
    const QString filter = fieldFilter_->text().trimmed();
    for (int r = 0; r < fieldsTable_->rowCount(); ++r) {
        const bool shown = filter.isEmpty() || fieldsTable_->item(r, 0)->text().contains(filter, Qt::CaseInsensitive) ||
                           fieldsTable_->item(r, 1)->text().contains(filter, Qt::CaseInsensitive);
        fieldsTable_->setRowHidden(r, !shown);
    }
}

int SaveEditor::fieldIndex(const QString& path) const {
    for (int i = 0; i < fields_.fields.size(); ++i) {
        if (fields_.fields[i].path == path) return i;
    }
    return -1;
}

bool SaveEditor::setField(int index, const QString& value, QString* error) {
    if (path_.isEmpty()) {
        if (error) *error = tr("Open a save file first.");
        return false;
    }
    if (!set_save_field(data_, fields_, index, value, error)) return false;
    modified_ = true;
    // The file may have grown or shrunk: byte results no longer line up.
    results_.clear();
    hex_->setData(&data_);
    hex_->select(-1, 1);
    showResults();
    refreshFields();
    if (fields_.format == SaveFormat::None) {
        fieldsNote_->setText(tr("After that change MMOD can't read this file's values any more. Undo it by opening the "
                                "file again without saving."));
    }
    updateTitle();
    return true;
}

int SaveEditor::find(const QString& text, mmod::ValueType type, bool narrow, QString* error) {
    if (path_.isEmpty()) {
        if (error) *error = tr("Open a save file first.");
        return -1;
    }
    mmod::ParsedValue value;
    try {
        value = mmod::parse_value(type, text.toStdString());
    } catch (const std::invalid_argument& e) {
        if (error) *error = QString::fromUtf8(e.what());
        return -1;
    }
    const int size = static_cast<int>(value.bytes.size());
    if (size == 0) {
        if (error) *error = tr("Type a value to find.");
        return -1;
    }
    if (narrow) {
        if (modified_) {
            if (error) *error = tr("Save or undo your changes first: narrowing reloads the file from disk.");
            return -1;
        }
        const auto kept = results_;
        QString problem;
        if (!openFile(path_, &problem)) {
            if (error) *error = problem;
            return -1;
        }
        for (const qint64 at : kept) {
            if (at + size <= data_.size() && matches(value, data_.constData() + at)) results_.append(at);
        }
    } else {
        results_.clear();
        for (qint64 at = 0; at + size <= data_.size(); ++at) {
            if (matches(value, data_.constData() + at)) results_.append(at);
            if (results_.size() >= kMaxResults) break;
        }

    }
    compared_ = false;
    resultType_ = type;
    resultLength_ = size;
    showResults();
    return static_cast<int>(results_.size());
}

int SaveEditor::findChange(const QString& was, const QString& now, mmod::ValueType type, QString* error) {
    if (path_.isEmpty()) {
        if (error) *error = tr("Open a save file first.");
        return -1;
    }
    if (other_.isEmpty()) {
        if (error) *error = tr("Compare with the other save first (Compare with…): Was is what it held there.");
        return -1;
    }
    mmod::ParsedValue before, after;
    try {
        before = mmod::parse_value(type, was.toStdString());
        after = mmod::parse_value(type, now.toStdString());
    } catch (const std::invalid_argument& e) {
        if (error) *error = QString::fromUtf8(e.what());
        return -1;
    }
    const int size = static_cast<int>(after.bytes.size());
    if (size == 0 || before.bytes.empty()) {
        if (error) *error = tr("Type both values: Value (now, in this save) and Was (in the other save).");
        return -1;
    }
    results_.clear();
    const qint64 end = std::min(data_.size(), other_.size());
    for (qint64 at = 0; at + size <= end; ++at) {
        if (matches(after, data_.constData() + at) && matches(before, other_.constData() + at)) results_.append(at);
        if (results_.size() >= kMaxResults) break;
    }
    compared_ = false;
    resultType_ = type;
    resultLength_ = size;
    showResults();
    if (other_.size() != data_.size()) {
        status_->setText(tr("The saves are different sizes, so a value that moved in the file isn't found this way."));
    }
    return static_cast<int>(results_.size());
}

int SaveEditor::compareWith(const QString& otherPath, QString* error) {
    if (path_.isEmpty()) {
        if (error) *error = tr("Open a save file first.");
        return -1;
    }
    QFile file(otherPath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = tr("Can't open %1: %2").arg(QDir::toNativeSeparators(otherPath), file.errorString());
        return -1;
    }
    QByteArray other = file.readAll();
    if (auto unpacked = unpack_save(other)) other = std::move(unpacked->inside);
    other_ = other;
    otherName_ = QFileInfo(otherPath).fileName();
    // Named values: which differ (or are only in one of them).
    changedFields_.clear();
    if (fields_.format != SaveFormat::None) {
        const SaveFields theirs = read_save_fields(other);
        QHash<QString, QString> values;
        for (const auto& f : theirs.fields) values.insert(f.path, f.value);
        for (const auto& f : fields_.fields) {
            const auto it = values.constFind(f.path);
            if (it == values.constEnd() || *it != f.value) changedFields_.insert(f.path);
        }
        refreshFields();
    }
    results_.clear();
    const qint64 common = std::min(data_.size(), other.size());
    for (qint64 at = 0; at < common; ++at) {
        if (data_[at] != other[at] && (at == 0 || data_[at - 1] == other[at - 1])) results_.append(at);
    }
    // Shown as the type picked (a 4-byte number by default), with what the other save has there.
    compared_ = true;
    resultType_ = currentType();
    resultLength_ = currentLength(resultType_);
    showResults();
    if (other.size() != data_.size()) {
        status_->setText(tr("The files are different sizes (%L1 and %L2 bytes): the save may be packed, so offsets after "
                            "the first difference may not line up.")
                             .arg(data_.size())
                             .arg(other.size()));
    }
    return static_cast<int>(results_.size());
}

int SaveEditor::currentLength(mmod::ValueType type) const {
    const std::size_t fixed = mmod::fixed_size(type);
    return fixed ? static_cast<int>(fixed) : 8;  // text and bytes: a few, to see what's there
}

QString SaveEditor::formatAt(qint64 offset, mmod::ValueType type, int length) const {
    return formatIn(data_, offset, type, length);
}

QString SaveEditor::formatIn(const QByteArray& data, qint64 offset, mmod::ValueType type, int length) const {
    if (length <= 0 || offset + length > data.size()) return {};
    std::vector<std::byte> bytes(static_cast<std::size_t>(length));
    std::memcpy(bytes.data(), data.constData() + offset, bytes.size());
    return QString::fromStdString(mmod::format_value(type, bytes));
}

void SaveEditor::showResults() {
    const int shown = static_cast<int>(std::min<qsizetype>(results_.size(), kMaxRowsShown));
    table_->setRowCount(shown);
    QSet<qint64> marks;
    for (int r = 0; r < shown; ++r) {
        const qint64 at = results_[r];
        table_->setItem(r, 0, new QTableWidgetItem(QStringLiteral("%1").arg(at, 8, 16, QLatin1Char('0')).toUpper()));
        table_->setItem(r, 1, new QTableWidgetItem(formatAt(at, resultType_, resultLength_)));
        if (!other_.isEmpty()) table_->setItem(r, 2, new QTableWidgetItem(formatIn(other_, at, resultType_, resultLength_)));
        for (int i = 0; i < resultLength_; ++i) marks.insert(at + i);
    }
    hex_->setMarks(marks);
    table_->setColumnHidden(2, other_.isEmpty());
    if (!other_.isEmpty()) table_->setHorizontalHeaderItem(2, new QTableWidgetItem(tr("In %1").arg(otherName_)));
}

bool SaveEditor::setValue(qint64 offset, mmod::ValueType type, const QString& text, QString* error) {
    mmod::ParsedValue value;
    try {
        value = mmod::parse_value(type, text.toStdString());
    } catch (const std::invalid_argument& e) {
        if (error) *error = QString::fromUtf8(e.what());
        return false;
    }
    if (value.bytes.empty() || value.has_wildcards()) {
        if (error) *error = tr("Type the new value (no ?? wildcards).");
        return false;
    }
    if (offset < 0 || offset + static_cast<qint64>(value.bytes.size()) > data_.size()) {
        if (error) *error = tr("That doesn't fit in the file at this offset.");
        return false;
    }
    std::memcpy(data_.data() + offset, value.bytes.data(), value.bytes.size());
    modified_ = true;
    hex_->select(offset, static_cast<int>(value.bytes.size()));
    showResults();
    refreshFields();
    updateTitle();
    return true;
}

bool SaveEditor::save(QString* error) {
    if (path_.isEmpty()) {
        if (error) *error = tr("Open a save file first.");
        return false;
    }
    // The original, once, before MMOD first writes the file.
    if (!QFile::exists(backupPath()) && !QFile::copy(path_, backupPath())) {
        if (error) *error = tr("Couldn't keep a backup at %1, so the file wasn't changed.").arg(QDir::toNativeSeparators(backupPath()));
        return false;
    }
    const auto bytes = pack_save(data_, packing_);
    if (!bytes) {
        if (error) *error = tr("The changed save couldn't be packed again (it isn't text any more), so the file wasn't changed.");
        return false;
    }
    QSaveFile file(path_);
    if (!file.open(QIODevice::WriteOnly) || file.write(*bytes) != bytes->size() || !file.commit()) {
        if (error) *error = tr("Couldn't write %1: %2").arg(QDir::toNativeSeparators(path_), file.errorString());
        return false;
    }
    modified_ = false;
    updateTitle();
    return true;
}

void SaveEditor::closeEvent(QCloseEvent* event) {
    if (modified_) {
        const auto answer = QMessageBox::question(this, tr("Save file"), tr("Save your changes to this file?"),
                                                  QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
        if (answer == QMessageBox::Cancel) {
            event->ignore();
            return;
        }
        if (answer == QMessageBox::Save) {
            QString error;
            if (!save(&error)) {
                QMessageBox::warning(this, tr("Save file"), error);
                event->ignore();
                return;
            }
        }
    }
    QDialog::closeEvent(event);
}

}  // namespace mmod::app
