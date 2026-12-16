#include "csharp_edit.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QStandardPaths>

#include <cstring>
#include <limits>

#include <mmod/core/autoassembler.hpp>

#include "csharp_source.hpp"

namespace mmod::app {

CSharpEdits& CSharpEdits::instance() {
    static CSharpEdits edits;
    return edits;
}

QByteArray jumpBytes(quint64 from, quint64 to) {
    const qint64 rel = static_cast<qint64>(to) - static_cast<qint64>(from + 5);
    if (rel >= std::numeric_limits<qint32>::min() && rel <= std::numeric_limits<qint32>::max()) {
        QByteArray out(5, '\0');
        out[0] = static_cast<char>(0xE9);
        const auto r = static_cast<qint32>(rel);
        std::memcpy(out.data() + 1, &r, 4);
        return out;
    }
    QByteArray out(14, '\0');  // jmp [rip+0], then the address
    out[0] = static_cast<char>(0xFF);
    out[1] = static_cast<char>(0x25);
    std::memcpy(out.data() + 6, &to, 8);
    return out;
}

namespace {

// The text with plain line ends (the C# shown may have had \r\n), trimmed.
QString withoutCarriageReturns(QString text) {
    return text.replace(QStringLiteral("\r\n"), QStringLiteral("\n")).trimmed();
}

bool writeFile(const QString& path, const QString& text) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return f.write(text.toUtf8()) >= 0;
}

}  // namespace

std::optional<QStringList> CSharpEdits::apply(mmod::mono::Client& client, mmod::Process& process, const QString& className,
                                              const QString& method, const QString& shown, const QString& edited,
                                              QString* error) {
    auto fail = [&](const QString& why) -> std::optional<QStringList> {
        if (error) *error = why;
        return std::nullopt;
    };
    if (client.il2cpp()) {
        return fail(QStringLiteral("This is an IL2CPP game: its C# was compiled to machine code, so there's no C# to edit."));
    }
    std::string why;
    const auto klass = client.find(className.toStdString(), &why);
    if (!klass) return fail(QString::fromStdString(why));
    const auto assembly = client.assembly(klass->assembly, &why);
    if (!assembly) return fail(QString::fromStdString(why));
    QString rawMethod = method;
    if (!method.isEmpty()) {
        if (const auto m = client.method(*klass, method.toStdString())) rawMethod = QString::fromStdString(m->raw_name);
    }
    // What was shown must be the game's code as it is, with its own names: the edit is compiled
    // against the game's file.
    const QString file = QString::fromStdString(assembly->file);
    const QString rawClass = QString::fromStdString(klass->raw_full_name);
    QString problem;
    const auto raw = csharpSource(file, rawClass, rawMethod, &problem);
    if (!raw) return fail(problem);
    if (QString::fromStdString(client.readable_text(raw->toStdString(), *klass)) != *raw) {
        return fail(QStringLiteral("%1 has names MMOD shows differently from the game's (obfuscated or renamed), so it "
                                   "can't be edited yet.").arg(className));
    }
    if (withoutCarriageReturns(*raw) != withoutCarriageReturns(shown)) {
        return fail(QStringLiteral("The game's code isn't what was shown any more: show the C# source again and edit that."));
    }

    // Compiled next to MMOD's other temporary files; the game keeps the file open while it runs.
    const QDir dir(QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation)).filePath(QStringLiteral("MMOD C# edits")));
    if (!QDir().mkpath(dir.path())) return fail(QStringLiteral("Couldn't make the folder %1.").arg(dir.path()));
    // Earlier edits' files: those a game still has open stay (removing them fails).
    for (const QString& old : dir.entryList(QDir::Files)) QFile::remove(dir.filePath(old));
    // A new name each time: Mono loads an assembly of a name only once.
    const QString name = QStringLiteral("MMODEdit%1").arg(QDateTime::currentMSecsSinceEpoch(), 0, 16);
    const QString shownFile = dir.filePath(name + QStringLiteral(".shown.cs"));
    const QString editedFile = dir.filePath(name + QStringLiteral(".cs"));
    const QString dll = QDir::toNativeSeparators(dir.filePath(name + QStringLiteral(".dll")));
    if (!writeFile(shownFile, *raw) || !writeFile(editedFile, edited)) {
        return fail(QStringLiteral("Couldn't write to %1.").arg(dir.path()));
    }
    const auto out = runCSharpTool({QStringLiteral("edit"), file, rawClass, shownFile, editedFile, dll, name},
                                   QStringLiteral("Compiling the edit"), &problem);
    QFile::remove(shownFile);
    QFile::remove(editedFile);
    if (!out) return fail(problem);

    struct Planned {
        QString method;
        quint64 from = 0;
        QByteArray jump;
    };
    std::vector<Planned> plan;
    const auto image = client.load_assembly(dll.toStdString(), &why);
    if (!image) return fail(QString::fromStdString(why));
    // The replacement class is in the namespace of the game's class (of the outermost, if nested).
    QString ns = rawClass.left(rawClass.indexOf(QLatin1Char('+')) < 0 ? rawClass.size() : rawClass.indexOf(QLatin1Char('+')));
    ns = ns.contains(QLatin1Char('.')) ? ns.left(ns.lastIndexOf(QLatin1Char('.'))) : QString();
    const auto patch = client.find((ns.isEmpty() ? name : ns + QLatin1Char('.') + name).toStdString(), &why);
    if (!patch) return fail(QStringLiteral("The game loaded the edit but its class isn't there: %1").arg(QString::fromStdString(why)));
    QStringList unchanged;  // shown and not changed: an earlier edit of it is taken back
    for (const QString& line : out->split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QStringList cols = line.trimmed().split(QLatin1Char('\t'));
        if (cols.size() == 2 && cols[0] == QStringLiteral("same")) unchanged << cols[1];
        if (cols.size() < 4 || !cols[0].startsWith(QStringLiteral("edit "))) continue;
        bool ok = false;
        const quint32 token = cols[0].mid(5).toUInt(&ok, 16);
        if (!ok) continue;
        const QString methodName = cols[2];
        std::string names;
        const auto original = client.method_by_token(klass->image, token, &why, &names);
        if (!original) return fail(QStringLiteral("%1: %2").arg(methodName, QString::fromStdString(why)));
        // The game's copy in memory must be the file's (a mod loader can change it as it loads).
        if (names != klass->raw_name + "\t" + cols[3].toStdString()) {
            return fail(QStringLiteral("The game's %1 in memory isn't the same as its file (a mod loader may have changed it), "
                                       "so MMOD won't edit it.").arg(className));
        }
        const auto replacement = client.method(*patch, cols[1].toStdString());
        if (!replacement) return fail(QStringLiteral("%1: the edit's compiled method isn't there.").arg(methodName));
        const auto from = client.compile(*original, &why);
        if (!from) return fail(QStringLiteral("%1: %2").arg(methodName, QString::fromStdString(why)));
        const auto to = client.compile(replacement->handle, &why);
        if (!to) return fail(QStringLiteral("%1: %2").arg(methodName, QString::fromStdString(why)));
        Planned p{methodName, *from, jumpBytes(*from, *to)};
        // The jump has to fit in the method's own code.
        if (const auto at = client.method_at(*from); at && at->size > 0 && at->size < static_cast<quint32>(p.jump.size())) {
            return fail(QStringLiteral("%1 is too short to edit (its code is %2 bytes).").arg(methodName).arg(at->size));
        }
        plan.push_back(std::move(p));
    }
    if (plan.empty()) return fail(QStringLiteral("The edit didn't say which methods changed."));

    QStringList names;
    for (const Planned& p : plan) {
        // Edited before: its own bytes are the ones kept then.
        QByteArray original;
        for (auto it = edits_.begin(); it != edits_.end(); ++it) {
            if (it->pid == process.pid() && it->code == p.from) {
                original = it->original;
                edits_.erase(it);
                break;
            }
        }
        if (original.isEmpty()) {
            original.resize(p.jump.size());
            if (process.read(p.from, original.data(), static_cast<std::size_t>(original.size())) !=
                static_cast<std::size_t>(original.size())) {
                return fail(QStringLiteral("Couldn't read %1's code.").arg(p.method));
            }
        } else if (original.size() < p.jump.size()) {
            // a longer jump than before: the bytes after the old one are still the game's
            QByteArray more(p.jump.size() - original.size(), '\0');
            process.read(p.from + static_cast<quint64>(original.size()), more.data(), static_cast<std::size_t>(more.size()));
            original += more;
        }
        if (!mmod::write_code(process, p.from, p.jump.constData(), static_cast<std::size_t>(p.jump.size()))) {
            return fail(QStringLiteral("Couldn't change %1's code in the game.").arg(p.method));
        }
        edits_.append({process.pid(), className, p.method, p.from, original});
        names << p.method;
    }
    // Shown as the game's own and left so: earlier edits of those go.
    for (auto it = edits_.begin(); it != edits_.end();) {
        if (it->pid == process.pid() && it->className == className && unchanged.contains(it->method) && !names.contains(it->method)) {
            mmod::write_code(process, it->code, it->original.constData(), static_cast<std::size_t>(it->original.size()));
            it = edits_.erase(it);
        } else {
            ++it;
        }
    }
    emit changed(process.pid());
    return names;
}

int CSharpEdits::revoke(mmod::Process& process, const QString& className) {
    int count = 0;
    for (auto it = edits_.begin(); it != edits_.end();) {
        if (it->pid != process.pid() || (!className.isEmpty() && it->className != className)) {
            ++it;
            continue;
        }
        mmod::write_code(process, it->code, it->original.constData(), static_cast<std::size_t>(it->original.size()));
        it = edits_.erase(it);
        ++count;
    }
    if (count) emit changed(process.pid());
    return count;
}

QList<CSharpEdits::Edit> CSharpEdits::edits(quint32 pid, const QString& className) const {
    QList<Edit> out;
    for (const Edit& e : edits_) {
        if (e.pid == pid && (className.isEmpty() || e.className == className)) out << e;
    }
    return out;
}

void CSharpEdits::forget(quint32 pid) {
    const auto before = edits_.size();
    edits_.removeIf([pid](const Edit& e) { return e.pid == pid; });
    if (edits_.size() != before) emit changed(pid);
}

}  // namespace mmod::app
