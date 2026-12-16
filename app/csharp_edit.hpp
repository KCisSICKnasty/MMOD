#pragma once

#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

#include <optional>

#include <mmod/core/mono.hpp>
#include <mmod/core/process.hpp>

namespace mmod::app {

// Edited C# in a Unity (Mono) game, while it runs. MMOD-CSharp compiles the changed methods
// (tools/csharp/Edit.cs) into a small assembly the game loads; each edited method's compiled code
// then starts with a jump to its replacement. Revoking writes the method's own first bytes back.
// Nothing on disk changes: closing the game ends every edit. GUI thread.
class CSharpEdits final : public QObject {
    Q_OBJECT
public:
    static CSharpEdits& instance();

    struct Edit {
        quint32 pid = 0;
        QString className;  // as MMOD shows it
        QString method;     // its name
        quint64 code = 0;   // where the game's method's compiled code starts (the jump is there)
        QByteArray original;  // the bytes the jump replaced
    };

    // Applies `edited`, the C# MMOD showed for `className` (or for its `method`, with its
    // overloads) changed by the user: the methods whose code changed run as edited from now on (an
    // edited one again: the new version). Returns their names, or nullopt and why (a compile error
    // names its line in `edited`).
    std::optional<QStringList> apply(mmod::mono::Client& client, mmod::Process& process, const QString& className,
                                     const QString& method, const QString& shown, const QString& edited, QString* error);
    // Puts back the game's own code of `className`'s edited methods (every edited method in the game
    // if empty). Returns how many.
    int revoke(mmod::Process& process, const QString& className = {});
    QList<Edit> edits(quint32 pid, const QString& className = {}) const;
    // The game closed: its edits went with it.
    void forget(quint32 pid);

signals:
    void changed(quint32 pid);

private:
    QList<Edit> edits_;
};

// The jump written at `from` to `to`: 5 bytes (E9 rel32) when it reaches, else 14 (FF 25 + address).
QByteArray jumpBytes(quint64 from, quint64 to);

}  // namespace mmod::app
