#pragma once

#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

#include <optional>

#include <mmod/core/mono.hpp>
#include <mmod/core/process.hpp>

namespace mmod::app {

// Edited C# in a Unity game, while it runs. Mono games: MMOD-CSharp compiles the changed methods
// (tools/csharp/Edit.cs) into a small assembly the game loads; each edited method's compiled code
// then starts with a jump to its replacement. IL2CPP games (an outline of the class, classOutline):
// a method can be made to return a fixed number or true/false, or do nothing; its machine code then
// starts with that. In both, a field's value can be changed: a static one where it is, an object's
// one in every object of the class there is now. Revoking writes the code's own first bytes and the
// fields' own values back (an object's only if it still holds what MMOD wrote). Nothing on disk
// changes: closing the game ends every edit. GUI thread.
class CSharpEdits final : public QObject {
    Q_OBJECT
public:
    static CSharpEdits& instance();

    struct Edit {
        enum class Kind { Code, StaticValue, ObjectValues };
        Kind kind = Kind::Code;
        quint32 pid = 0;
        QString className;  // as MMOD shows it
        QString method;     // its name (a field's, for values)
        quint64 code = 0;   // Code: where the game's method's compiled code starts (the jump is there);
                            // StaticValue: the field's address; ObjectValues: the field's offset in an object
        QByteArray original;  // the bytes the jump replaced; StaticValue: the field's own value
        QByteArray written;   // values: what MMOD wrote
        quint64 vtable = 0;   // ObjectValues: the class's (an object starts with it)
        QList<QPair<quint64, QByteArray>> objects;  // ObjectValues: each object, with its own value
    };

    // Applies `edited`, the C# MMOD showed for `className` (or for its `method`, with its
    // overloads) changed by the user: the methods whose code changed run as edited from now on (an
    // edited one again: the new version). Returns their names, or nullopt and why (a compile error
    // names its line in `edited`).
    std::optional<QStringList> apply(mmod::mono::Client& client, mmod::Process& process, const QString& className,
                                     const QString& method, const QString& shown, const QString& edited, QString* error);
    // Mono games: the same changes made into a BepInEx 5 plugin (a mod that loads each time the game
    // starts), compiled against BepInEx in `bepInExCore` (the game's BepInEx\core): the folder it's
    // in (laid out as it goes into BepInEx\plugins), or nullopt and why. `skipped`: fields of
    // objects whose new values can't go into a mod (the objects don't exist when it loads).
    std::optional<QString> saveAsMod(mmod::mono::Client& client, const QString& className, const QString& method,
                                     const QString& shown, const QString& edited, const QString& bepInExCore,
                                     const QString& title, QStringList* skipped, QString* error);
    // Notes about the last apply for people (e.g. "set in 3 objects; objects made later start with
    // the game's value").
    const QStringList& notes() const { return notes_; }
    // Puts back the game's own code of `className`'s edited methods (every edited method in the game
    // if empty). Returns how many.
    // `notPutBack` gets the names of those that couldn't be put back.
    int revoke(mmod::Process& process, const QString& className = {}, QStringList* notPutBack = nullptr);
    QList<Edit> edits(quint32 pid, const QString& className = {}) const;
    // The game closed: its edits went with it.
    void forget(quint32 pid);

signals:
    void changed(quint32 pid);

private:
    std::optional<QStringList> applyOutline(mmod::mono::Client& client, mmod::Process& process, const QString& className,
                                            const QString& shown, const QString& edited, QString* error);
    // A field's value set (`text` as typed): its old value(s) kept for revoking. The name of it, or
    // nullopt and why. `check`: only whether it can be (nothing is written).
    std::optional<QString> setValue(mmod::mono::Client& client, mmod::Process& process, const QString& className,
                                    const mmod::mono::ClassInfo& klass, const QString& field, const QString& text,
                                    QString* error, bool check = false);
    // Puts one edit's bytes back; false if it couldn't.
    bool undo(mmod::Process& process, const Edit& edit);

    QList<Edit> edits_;
    QStringList notes_;
};

// The machine code of an IL2CPP method made to return `value` (a number, true/false; "" for a void
// method that does nothing) of C# type `returnType` ("float", "bool", "void", ...), x64: nullopt
// and why if it can't be.
std::optional<QByteArray> returnStub(const QString& returnType, const QString& value, QString* error);

// The jump written at `from` to `to`: 5 bytes (E9 rel32) when it reaches, else 14 (FF 25 + address).
QByteArray jumpBytes(quint64 from, quint64 to);

}  // namespace mmod::app
