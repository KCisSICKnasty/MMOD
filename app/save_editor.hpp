#pragma once

#include <QAbstractScrollArea>
#include <QByteArray>
#include <QDialog>
#include <QSet>
#include <QVector>

#include <mmod/core/value.hpp>

#include "save_container.hpp"
#include "save_fields.hpp"

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;
class QTabWidget;

namespace mmod::app {

// A hex view of a file in memory: 16 bytes per row with text; the selected value and marked bytes
// (search results, differences) are highlighted.
class FileHexView final : public QAbstractScrollArea {
    Q_OBJECT

public:
    explicit FileHexView(QWidget* parent = nullptr);
    void setData(const QByteArray* data);  // not owned; call again after it changes size
    void setMarks(const QSet<qint64>& offsets) {
        marks_ = offsets;
        viewport()->update();
    }
    void select(qint64 offset, int length);
    qint64 selected() const { return selected_; }
    QSize sizeHint() const override;

signals:
    void selectionChanged(qint64 offset);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    int lineHeight() const;
    int charWidth() const;
    void updateScroll();

    const QByteArray* data_ = nullptr;
    QSet<qint64> marks_;
    qint64 selected_ = -1;
    int selectedLength_ = 1;
};

// Tools > Edit a save file: open a game's save, find values in it (and narrow them down after
// saving again in the game), compare it with another save, change values and save it back. The
// first save keeps a backup of the original next to it. Files only; nothing runs. Saves with
// structure (JSON, key=value settings, Godot's binary values) also show as named values.
class SaveEditor final : public QDialog {
    Q_OBJECT

public:
    explicit SaveEditor(QWidget* parent = nullptr);

    bool openFile(const QString& path, QString* error = nullptr);
    // Finds the value in the whole file (a new search), or among the current results after
    // reloading the file from disk (narrow: the game saved again). Returns the number found.
    int find(const QString& value, mmod::ValueType type, bool narrow, QString* error = nullptr);
    // The offsets where `other` differs from this file (runs of changed bytes, by their start).
    // The results then also show what the other save has there, read as the type picked.
    int compareWith(const QString& otherPath, QString* error = nullptr);
    // After compareWith: the places that hold `was` in the other save and `now` in this one (a
    // value you saw change in the game, e.g. gold 1250 -> 1000). Returns the number found.
    int findChange(const QString& was, const QString& now, mmod::ValueType type, QString* error = nullptr);
    bool setValue(qint64 offset, mmod::ValueType type, const QString& value, QString* error = nullptr);
    // The save's named values (when it has structure MMOD knows), and changing one by its place in
    // that list, as typed.
    const SaveFields& fields() const { return fields_; }
    int fieldIndex(const QString& path) const;
    bool setField(int index, const QString& value, QString* error = nullptr);
    // After compareWith: the named values that differ from the other save.
    const QSet<QString>& changedFields() const { return changedFields_; }
    // Writes the file (keeping a backup of the original first: <name>.mmod-backup).
    bool save(QString* error = nullptr);

    // What's shown and changed: for a packed save (an RPG Maker one), what's inside it.
    const QByteArray& data() const { return data_; }
    SavePacking packing() const { return packing_; }
    const QVector<qint64>& results() const { return results_; }
    bool modified() const { return modified_; }
    QString backupPath() const;

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    mmod::ValueType currentType() const;
    int currentLength(mmod::ValueType type) const;
    void showResults();
    void updateTitle();
    QString formatAt(qint64 offset, mmod::ValueType type, int length) const;
    QString formatIn(const QByteArray& bytes, qint64 offset, mmod::ValueType type, int length) const;
    void refreshFields();
    void filterFields();

    QString path_;
    QByteArray data_;
    SavePacking packing_ = SavePacking::None;  // how the file packs data_ (written back the same way)
    QVector<qint64> results_;
    QByteArray other_;        // the save compared with (empty: none)
    QString otherName_;
    bool compared_ = false;   // the results are compareWith's (shown as the type picked)
    mmod::ValueType resultType_ = mmod::ValueType::Int32;
    int resultLength_ = 4;
    bool modified_ = false;
    SaveFields fields_;
    QSet<QString> changedFields_;
    bool fillingFields_ = false;

    FileHexView* hex_ = nullptr;
    QTabWidget* views_ = nullptr;
    QTableWidget* fieldsTable_ = nullptr;
    QLineEdit* fieldFilter_ = nullptr;
    QLabel* fieldsNote_ = nullptr;
    QLabel* fileLabel_ = nullptr;
    QLineEdit* value_ = nullptr;
    QComboBox* type_ = nullptr;
    QLineEdit* was_ = nullptr;
    QTableWidget* table_ = nullptr;
    QLabel* status_ = nullptr;
    QPushButton* saveButton_ = nullptr;
};

}  // namespace mmod::app
