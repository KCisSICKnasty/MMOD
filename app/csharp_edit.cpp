#include "csharp_edit.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QStandardPaths>

#include <array>
#include <cstdint>
#include <cstring>
#include <limits>

#include <mmod/core/autoassembler.hpp>
#include <mmod/core/value.hpp>

#include "class_outlines.hpp"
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

// A number as C# writes it, as parse_value takes it: without its suffix (2.5f, 10u, 3L).
QString plainNumber(QString text) {
    text = text.trimmed();
    const bool hex = text.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive) || text.startsWith(QStringLiteral("-0x"), Qt::CaseInsensitive);
    const QString suffixes = hex ? QStringLiteral("uUlL") : QStringLiteral("fFdDmMuUlL");
    while (text.size() > 1 && suffixes.contains(text.back())) text.chop(1);
    return text;
}

// A C# type as the runtime names it ("System.Single", "single") as C# writes it ("float").
QString keywordType(QString type) {
    static const QHash<QString, QString> names = {
        {"void", "void"},     {"boolean", "bool"},   {"byte", "byte"},   {"sbyte", "sbyte"},   {"int16", "short"},
        {"uint16", "ushort"}, {"int32", "int"},      {"uint32", "uint"}, {"int64", "long"},    {"uint64", "ulong"},
        {"single", "float"},  {"double", "double"},  {"char", "char"},   {"bool", "bool"},     {"int", "int"},
        {"float", "float"},   {"long", "long"},      {"short", "short"}, {"uint", "uint"},     {"ulong", "ulong"},
        {"ushort", "ushort"},
    };
    type = type.trimmed().toLower();
    if (type.startsWith(QStringLiteral("system."))) type = type.mid(7);
    return names.value(type);
}

// The field line's parts: what's before the value, the value ("" if none), and what's after `;`.
std::optional<std::array<QString, 3>> fieldParts(const QString& line) {
    static const QRegularExpression re(QStringLiteral(R"(^(.*?)(?:\s*=\s*(.*?))?\s*;(.*)$)"));
    const auto m = re.match(line);
    if (!m.hasMatch()) return std::nullopt;
    return std::array<QString, 3>{m.captured(1).trimmed(), m.captured(2).trimmed(), m.captured(3).trimmed()};
}

}  // namespace

std::optional<QByteArray> returnStub(const QString& returnType, const QString& value, QString* error) {
    auto fail = [&](const QString& why) -> std::optional<QByteArray> {
        if (error) *error = why;
        return std::nullopt;
    };
    const QString type = keywordType(returnType);
    QByteArray b;
    auto append = [&b](const void* data, int size) { b.append(static_cast<const char*>(data), size); };
    if (type == QStringLiteral("void")) {
        if (!value.isEmpty()) return fail(QStringLiteral("It returns nothing (void): write { return; } to make it do nothing."));
        b.append(static_cast<char>(0xC3));  // ret
        return b;
    }
    if (type.isEmpty()) {
        return fail(QStringLiteral("Only methods that return a number, true/false or nothing can be changed in an IL2CPP game "
                                   "(this one returns %1).").arg(returnType));
    }
    if (value.isEmpty()) return fail(QStringLiteral("It returns a %1: say which, e.g. { return %2; }.").arg(type, type == "bool" ? "true" : "0"));
    try {
        const std::string text = plainNumber(value).toStdString();
        if (type == QStringLiteral("float") || type == QStringLiteral("double")) {
            const bool single = type == QStringLiteral("float");
            const auto v = mmod::parse_value(single ? mmod::ValueType::Float : mmod::ValueType::Double, text);
            if (single) {
                b.append(static_cast<char>(0xB8));  // mov eax, imm32
                append(v.bytes.data(), 4);
                b.append("\x66\x0F\x6E\xC0", 4);  // movd xmm0, eax
            } else {
                b.append("\x48\xB8", 2);  // mov rax, imm64
                append(v.bytes.data(), 8);
                b.append("\x66\x48\x0F\x6E\xC0", 5);  // movq xmm0, rax
            }
        } else if (type == QStringLiteral("long") || type == QStringLiteral("ulong")) {
            const auto v = mmod::parse_value(mmod::ValueType::Int64, text);
            b.append("\x48\xB8", 2);
            append(v.bytes.data(), 8);
        } else {
            const auto v = mmod::parse_value(type == QStringLiteral("bool") ? mmod::ValueType::Bool : mmod::ValueType::Int64, text);
            const std::int64_t n = type == QStringLiteral("bool") ? (v.bytes[0] != std::byte{0} ? 1 : 0) : v.integer;
            static const QHash<QString, std::pair<std::int64_t, std::int64_t>> ranges = {
                {"bool", {0, 1}},           {"byte", {0, 255}},          {"sbyte", {-128, 127}},
                {"short", {-32768, 32767}}, {"ushort", {0, 65535}},      {"char", {0, 65535}},
                {"int", {INT32_MIN, INT32_MAX}}, {"uint", {0, UINT32_MAX}},
            };
            const auto range = ranges.value(type, {INT32_MIN, INT32_MAX});
            if (n < range.first || n > range.second) return fail(QStringLiteral("%1 doesn't fit in a %2.").arg(value, type));
            const auto imm = static_cast<std::uint32_t>(n);
            b.append(static_cast<char>(0xB8));  // mov eax, imm32
            append(&imm, 4);
        }
    } catch (const std::exception& e) {
        return fail(QStringLiteral("%1: %2").arg(value, QString::fromStdString(e.what())));
    }
    b.append(static_cast<char>(0xC3));  // ret
    return b;
}

std::optional<QStringList> CSharpEdits::apply(mmod::mono::Client& client, mmod::Process& process, const QString& className,
                                              const QString& method, const QString& shown, const QString& edited,
                                              QString* error) {
    auto fail = [&](const QString& why) -> std::optional<QStringList> {
        if (error) *error = why;
        return std::nullopt;
    };
    notes_.clear();
    if (client.il2cpp()) return applyOutline(client, process, className, shown, edited, error);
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
    QList<QStringList> values;  // field, static/instance, value
    bool anyCode = false;
    for (const QString& line : out->split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QStringList cols = line.trimmed().split(QLatin1Char('\t'));
        if (cols.size() == 4 && cols[0] == QStringLiteral("value")) values << cols.mid(1);
        if (cols[0].startsWith(QStringLiteral("edit "))) anyCode = true;
    }
    std::optional<mmod::mono::ClassInfo> patch;
    if (anyCode) {
        const auto image = client.load_assembly(dll.toStdString(), &why);
        if (!image) return fail(QString::fromStdString(why));
        // The replacement class is in the namespace of the game's class (of the outermost, if nested).
        QString ns = rawClass.left(rawClass.indexOf(QLatin1Char('+')) < 0 ? rawClass.size() : rawClass.indexOf(QLatin1Char('+')));
        ns = ns.contains(QLatin1Char('.')) ? ns.left(ns.lastIndexOf(QLatin1Char('.'))) : QString();
        patch = client.find((ns.isEmpty() ? name : ns + QLatin1Char('.') + name).toStdString(), &why);
        if (!patch) return fail(QStringLiteral("The game loaded the edit but its class isn't there: %1").arg(QString::fromStdString(why)));
    }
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
    if (plan.empty() && values.isEmpty()) return fail(QStringLiteral("The edit didn't say which methods changed."));
    // Values that can't be set stop it before anything changes.
    for (const QStringList& v : values) {
        if (!setValue(client, process, className, *klass, v[0], v[2], error, true)) return std::nullopt;
    }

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
        Edit e;
        e.pid = process.pid();
        e.className = className;
        e.method = p.method;
        e.code = p.from;
        e.original = original;
        edits_.append(e);
        names << p.method;
    }
    for (const QStringList& v : values) {
        const auto set = setValue(client, process, className, *klass, v[0], v[2], error);
        if (!set) {
            if (!names.isEmpty()) emit changed(process.pid());
            return std::nullopt;
        }
        names << *set;
    }
    // Shown as the game's own and left so: earlier edits of those go.
    for (auto it = edits_.begin(); it != edits_.end();) {
        if (it->pid == process.pid() && it->kind == Edit::Kind::Code && it->className == className && unchanged.contains(it->method) &&
            !names.contains(it->method)) {
            undo(process, *it);
            it = edits_.erase(it);
        } else {
            ++it;
        }
    }
    emit changed(process.pid());
    return names;
}

std::optional<QString> CSharpEdits::saveAsMod(mmod::mono::Client& client, const QString& className, const QString& method,
                                              const QString& shown, const QString& edited, const QString& bepInExCore,
                                              const QString& title, QStringList* skipped, QString* error) {
    auto fail = [&](const QString& why) -> std::optional<QString> {
        if (error) *error = why;
        return std::nullopt;
    };
    if (client.il2cpp()) {
        return fail(QStringLiteral("Saving as a mod works for Mono games (BepInEx 5) so far; IL2CPP games' changes can only be "
                                   "applied while the game runs."));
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
    const QString file = QString::fromStdString(assembly->file);
    const QString rawClass = QString::fromStdString(klass->raw_full_name);
    QString problem;
    const auto raw = csharpSource(file, rawClass, rawMethod, &problem);
    if (!raw) return fail(problem);
    if (QString::fromStdString(client.readable_text(raw->toStdString(), *klass)) != *raw) {
        return fail(QStringLiteral("%1 has names MMOD shows differently from the game's (obfuscated or renamed), so it "
                                   "can't be made into a mod yet.").arg(className));
    }
    if (withoutCarriageReturns(*raw) != withoutCarriageReturns(shown)) {
        return fail(QStringLiteral("The game's code isn't what was shown any more: show the C# source again and edit that."));
    }
    // A name of its own, from the class's: BepInEx tells plugins apart by it.
    QString simple = rawClass.mid(rawClass.lastIndexOf(QRegularExpression(QStringLiteral("[.+]"))) + 1);
    simple.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_]")), QStringLiteral("_"));
    const QString name = QStringLiteral("MMODMod_%1_%2").arg(simple).arg(QDateTime::currentMSecsSinceEpoch(), 0, 16);
    const QDir dir(QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation)).filePath(QStringLiteral("MMOD C# mods/") + name));
    if (!QDir().mkpath(dir.path())) return fail(QStringLiteral("Couldn't make the folder %1.").arg(dir.path()));
    const QString shownFile = dir.filePath(QStringLiteral("shown.cs.txt"));
    const QString editedFile = dir.filePath(QStringLiteral("edited.cs.txt"));
    const QString dll = QDir::toNativeSeparators(dir.filePath(name + QStringLiteral(".dll")));
    if (!writeFile(shownFile, *raw) || !writeFile(editedFile, edited)) return fail(QStringLiteral("Couldn't write to %1.").arg(dir.path()));
    const auto out = runCSharpTool({QStringLiteral("mod"), file, rawClass, shownFile, editedFile, dll, name,
                                    QDir::toNativeSeparators(bepInExCore), title},
                                   QStringLiteral("Making the mod"), &problem);
    QFile::remove(shownFile);
    QFile::remove(editedFile);
    if (!out) {
        QDir(dir).removeRecursively();
        return fail(problem);
    }
    if (!QFileInfo::exists(dll)) return fail(QStringLiteral("The mod wasn't made (no file came out)."));
    for (const QString& line : out->split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QStringList cols = line.trimmed().split(QLatin1Char('\t'));
        if (cols.size() == 2 && cols[0] == QStringLiteral("skipped") && skipped) *skipped << cols[1];
    }
    return dir.path();
}

int CSharpEdits::revoke(mmod::Process& process, const QString& className, QStringList* notPutBack) {
    int count = 0;
    for (auto it = edits_.begin(); it != edits_.end();) {
        if (it->pid != process.pid() || (!className.isEmpty() && it->className != className)) {
            ++it;
            continue;
        }
        if (!undo(process, *it)) {
            // Kept, so Revoke (or detaching) can try again.
            if (notPutBack) *notPutBack << it->method;
            ++it;
            continue;
        }
        it = edits_.erase(it);
        ++count;
    }
    if (count) emit changed(process.pid());
    return count;
}

bool CSharpEdits::undo(mmod::Process& process, const Edit& e) {
    switch (e.kind) {
    case Edit::Kind::Code: {
        if (!mmod::write_code(process, e.code, e.original.constData(), static_cast<std::size_t>(e.original.size()))) return false;
        QByteArray now(e.original.size(), '\0');
        return process.read(e.code, now.data(), static_cast<std::size_t>(now.size())) == static_cast<std::size_t>(now.size()) &&
               now == e.original;
    }
    case Edit::Kind::StaticValue: {
        QByteArray now(e.written.size(), '\0');
        if (process.read(e.code, now.data(), static_cast<std::size_t>(now.size())) != static_cast<std::size_t>(now.size())) return false;
        // Left alone if the game changed it since (it's the game's value now).
        return now != e.written || process.write(e.code, e.original.constData(), static_cast<std::size_t>(e.original.size()));
    }
    case Edit::Kind::ObjectValues: {
        bool ok = true;
        for (const auto& [object, own] : e.objects) {
            // Only objects that are still there (and of the class) and still hold what MMOD wrote.
            const auto vtable = process.read_pointer(object);
            if (!vtable || *vtable != e.vtable) continue;
            QByteArray now(e.written.size(), '\0');
            if (process.read(object + e.code, now.data(), static_cast<std::size_t>(now.size())) != static_cast<std::size_t>(now.size()) ||
                now != e.written) {
                continue;
            }
            ok &= process.write(object + e.code, own.constData(), static_cast<std::size_t>(own.size()));
        }
        return ok;
    }
    }
    return false;
}

std::optional<QString> CSharpEdits::setValue(mmod::mono::Client& client, mmod::Process& process, const QString& className,
                                             const mmod::mono::ClassInfo& klass, const QString& field, const QString& text,
                                             QString* error, bool check) {
    auto fail = [&](const QString& why) -> std::optional<QString> {
        if (error) *error = QStringLiteral("%1: %2").arg(field, why);
        return std::nullopt;
    };
    mmod::mono::ClassInfo owner;
    const auto f = client.field(klass, field.toStdString(), &owner);
    if (!f) return fail(QStringLiteral("%1 has no such field.").arg(className));
    if (f->is_const()) {
        return fail(QStringLiteral("it's a constant: the game's code has its value written into each method that uses it, so "
                                   "there's no place to change it."));
    }
    if (f->is_thread_static()) return fail(QStringLiteral("each of the game's threads has its own, so MMOD can't set it."));
    // Mono's JIT builds a static readonly field's value into the methods it compiles once the class
    // is set up, so a new value wouldn't reliably take (IL2CPP's code reads it each time).
    if (!client.il2cpp() && f->is_static() && (f->flags & 0x20)) {
        return fail(QStringLiteral("it's static readonly: Mono builds its value into the game's code as it compiles it, so "
                                   "changing it here wouldn't reliably take. Change the number in the methods that use it."));
    }
    const auto vt = mmod::mono::value_type_of(*f);
    if (!vt) return fail(QStringLiteral("only numbers and true/false can be set (it's a %1).").arg(QString::fromStdString(f->type_name)));
    QByteArray written;
    try {
        const auto parsed = mmod::parse_value(vt->first, plainNumber(text).toStdString());
        written = QByteArray(reinterpret_cast<const char*>(parsed.bytes.data()), static_cast<qsizetype>(parsed.bytes.size()));
    } catch (const std::exception& e) {
        return fail(QStringLiteral("%1: %2").arg(text, QString::fromStdString(e.what())));
    }
    if (written.size() != vt->second) written.resize(vt->second);
    if (f->is_static() && !owner.static_data) {
        return fail(QStringLiteral("the game hasn't set up %1's static values yet (it does when the class is first used).")
                        .arg(QString::fromStdString(owner.full_name)));
    }
    if (!f->is_static() && klass.value_type) {
        return fail(QStringLiteral("%1 is a struct: its values are kept inside other objects, so they can't be set all at once.")
                        .arg(className));
    }
    constexpr std::size_t kMost = 1000;
    std::vector<mmod::Address> objects;
    if (!f->is_static()) {
        const auto fields = client.all_fields(klass);
        if (klass.vtable) objects = mmod::mono::find_instances(process, klass, kMost, &fields);
        if (objects.empty()) {
            return fail(QStringLiteral("there are no %1 objects in the game right now, so there's nothing to set (objects made "
                                       "later start with the game's value, and objects of classes made from %1 aren't "
                                       "changed).").arg(className));
        }
    }
    if (check) return field;
    // Set before: the game's own value comes back first.
    for (auto it = edits_.begin(); it != edits_.end();) {
        if (it->pid == process.pid() && it->kind != Edit::Kind::Code && it->className == className && it->method == field) {
            undo(process, *it);
            it = edits_.erase(it);
        } else {
            ++it;
        }
    }
    Edit e;
    e.pid = process.pid();
    e.className = className;
    e.method = field;
    e.written = written;
    if (f->is_static()) {
        e.kind = Edit::Kind::StaticValue;
        e.code = owner.static_data + f->offset;
        e.original = QByteArray(written.size(), '\0');
        if (process.read(e.code, e.original.data(), static_cast<std::size_t>(written.size())) != static_cast<std::size_t>(written.size()) ||
            !process.write(e.code, written.constData(), static_cast<std::size_t>(written.size()))) {
            return fail(QStringLiteral("couldn't change it in the game's memory."));
        }
        edits_.append(e);
        return field;
    }
    e.kind = Edit::Kind::ObjectValues;
    e.code = f->offset;
    e.vtable = klass.vtable;
    for (const auto object : objects) {
        QByteArray own(written.size(), '\0');
        if (process.read(object + f->offset, own.data(), static_cast<std::size_t>(own.size())) != static_cast<std::size_t>(own.size())) continue;
        if (!process.write(object + f->offset, written.constData(), static_cast<std::size_t>(written.size()))) continue;
        e.objects.append({object, own});
    }
    if (e.objects.isEmpty()) return fail(QStringLiteral("couldn't change it in the game's memory."));
    notes_ << tr("%1 was set in %n %2 object(s)%3; objects made later start with the game's value, and objects of "
                 "classes made from it aren't changed.", nullptr,
                             static_cast<int>(e.objects.size()))
                  .arg(field, className, objects.size() >= kMost ? QStringLiteral(" (the first %1 MMOD found)").arg(kMost) : QString());
    edits_.append(e);
    return field;
}

std::optional<QStringList> CSharpEdits::applyOutline(mmod::mono::Client& client, mmod::Process& process, const QString& className,
                                                     const QString& shown, const QString& edited, QString* error) {
    auto fail = [&](const QString& why) -> std::optional<QStringList> {
        if (error) *error = why;
        return std::nullopt;
    };
    std::vector<OutlineLine> map;
    QString problem;
    const auto now = classOutline(client, process, className, &map, &problem);
    if (!now) return fail(problem);
    std::string why;
    const auto klass = client.find(className.toStdString(), &why);
    if (!klass) return fail(QString::fromStdString(why));
    const QStringList a = withoutCarriageReturns(shown).split(QLatin1Char('\n'));
    const QStringList b = withoutCarriageReturns(edited).split(QLatin1Char('\n'));
    const QStringList c = withoutCarriageReturns(*now).split(QLatin1Char('\n'));
    if (a.size() != b.size()) {
        return fail(QStringLiteral("In an IL2CPP game only fields' values and what methods return can be changed: lines were "
                                   "added or taken out."));
    }
    QHash<int, OutlineLine> at;
    for (const auto& l : map) at.insert(l.line - (now->startsWith(QLatin1Char('\n')) ? 1 : 0), l);
    // The class has to be as shown (values aside: those change as the game runs).
    auto withoutValue = [&](int i, const QString& line) {
        if (!at.contains(i) || at[i].kind != OutlineLine::Kind::Field) return line.trimmed();
        const auto parts = fieldParts(line);
        return parts ? (*parts)[0] + QLatin1Char(';') + (*parts)[2] : line.trimmed();
    };
    bool same = a.size() == c.size();
    for (int i = 0; same && i < a.size(); ++i) same = withoutValue(i, a[i]) == withoutValue(i, c[i]);
    if (!same) return fail(QStringLiteral("The game's class isn't what was shown any more: show it again and edit that."));

    struct Change {
        int line;
        OutlineLine what;
        QString value;
    };
    std::vector<Change> changes;
    for (int i = 0; i < a.size(); ++i) {
        if (a[i] == b[i]) continue;
        if (!at.contains(i)) {
            return fail(QStringLiteral("Line %1: only fields' values and what methods return can be changed in an IL2CPP game.").arg(i + 1));
        }
        const OutlineLine what = at[i];
        if (what.kind == OutlineLine::Kind::Field) {
            const auto before = fieldParts(a[i]);
            const auto after = fieldParts(b[i]);
            if (!before || !after || (*before)[0] != (*after)[0] || (*before)[2] != (*after)[2]) {
                return fail(QStringLiteral("Line %1: only the field's value can be changed (after =).").arg(i + 1));
            }
            if ((*after)[1].isEmpty()) return fail(QStringLiteral("Line %1: give it a value (after =).").arg(i + 1));
            if ((*after)[1] != (*before)[1]) changes.push_back({i, what, (*after)[1]});
            continue;
        }
        const QString head = a[i].trimmed();
        if (!head.endsWith(QStringLiteral("{ }"))) {
            return fail(QStringLiteral("Line %1: this method has no code of its own to change.").arg(i + 1));
        }
        const QString signature = head.left(head.size() - 3).trimmed();
        const QString line = b[i].trimmed();
        static const QRegularExpression body(QStringLiteral(R"(^\{\s*(?:return\s*(.*?)\s*;)?\s*\}$)"));
        const auto m = body.match(line.mid(signature.size()).trimmed());
        if (!line.startsWith(signature) || !m.hasMatch()) {
            return fail(QStringLiteral("Line %1: in an IL2CPP game a method can only be made to return a fixed value "
                                       "({ return 5; }, { return true; }) or, if it returns nothing, to do nothing ({ return; }).")
                            .arg(i + 1));
        }
        changes.push_back({i, what, m.captured(1).trimmed()});
    }
    if (changes.empty()) return fail(QStringLiteral("Nothing was changed."));

    // Methods first worked out (nothing is changed until all of them can be).
    struct Patch {
        QString name;
        quint64 code = 0;
        QByteArray bytes;
    };
    std::vector<Patch> patches;
    for (const Change& ch : changes) {
        if (ch.what.kind != OutlineLine::Kind::Method) continue;
        const auto& m = klass->methods[static_cast<std::size_t>(ch.what.index)];
        const QString name = QString::fromStdString(m.name);
        auto failAt = [&](const QString& why) { return fail(QStringLiteral("Line %1 (%2): %3").arg(ch.line + 1).arg(name, why)); };
        if (name == QStringLiteral(".ctor") || name == QStringLiteral(".cctor")) return failAt(QStringLiteral("constructors can't be changed."));
        if (process.pointer_size() != 8) return failAt(QStringLiteral("MMOD changes IL2CPP methods in 64-bit games only."));
        QString stubProblem;
        const auto stub = returnStub(QString::fromStdString(m.return_type), ch.value, &stubProblem);
        if (!stub) return failAt(stubProblem);
        const auto code = client.compile(m.handle, &why);
        if (!code || !*code) return failAt(QString::fromStdString(why));
        const auto info = client.method_at(*code, &why);
        if (info && info->others_unknown) {
            return failAt(QStringLiteral("MMOD couldn't go through all of the game's methods, so it can't tell whether this one's "
                                         "code is shared with others; it won't change it."));
        }
        if (!info || !info->others) return failAt(QStringLiteral("MMOD is still going through the game's methods; try again in a moment."));
        if (*info->others > 0) {
            return failAt(tr("its code is shared with %n other method(s) (IL2CPP made them one because their code was the "
                                         "same), so changing it would change those too.", nullptr, static_cast<int>(*info->others)));
        }
        if (info->size == 0) {
            return failAt(QStringLiteral("MMOD can't tell how long its code is (a very small method), so it won't change it."));
        }
        if (info->size < static_cast<quint32>(stub->size())) {
            return failAt(QStringLiteral("its code is too short to change (%1 bytes).").arg(info->size));
        }
        patches.push_back({name, *code, *stub});
    }
    for (const Change& ch : changes) {
        if (ch.what.kind != OutlineLine::Kind::Field) continue;
        const QString field = QString::fromStdString(klass->fields[static_cast<std::size_t>(ch.what.index)].name);
        if (!setValue(client, process, className, *klass, field, ch.value, error, true)) {
            if (error) *error = QStringLiteral("Line %1: %2").arg(ch.line + 1).arg(*error);
            return std::nullopt;
        }
    }
    QStringList names;
    for (const Patch& p : patches) {
        QByteArray original;
        for (auto it = edits_.begin(); it != edits_.end(); ++it) {
            if (it->pid == process.pid() && it->kind == Edit::Kind::Code && it->code == p.code) {
                original = it->original;
                edits_.erase(it);
                break;
            }
        }
        if (original.size() < p.bytes.size()) {
            QByteArray more(p.bytes.size() - original.size(), '\0');
            if (process.read(p.code + static_cast<quint64>(original.size()), more.data(), static_cast<std::size_t>(more.size())) !=
                static_cast<std::size_t>(more.size())) {
                return fail(QStringLiteral("Couldn't read %1's code.").arg(p.name));
            }
            original += more;
        }
        if (!mmod::write_code(process, p.code, p.bytes.constData(), static_cast<std::size_t>(p.bytes.size()))) {
            return fail(QStringLiteral("Couldn't change %1's code in the game.").arg(p.name));
        }
        Edit e;
        e.pid = process.pid();
        e.className = className;
        e.method = p.name;
        e.code = p.code;
        e.original = original;
        edits_.append(e);
        names << p.name;
    }
    for (const Change& ch : changes) {
        if (ch.what.kind != OutlineLine::Kind::Field) continue;
        const QString field = QString::fromStdString(klass->fields[static_cast<std::size_t>(ch.what.index)].name);
        const auto set = setValue(client, process, className, *klass, field, ch.value, error);
        if (!set) {
            if (!names.isEmpty()) emit changed(process.pid());
            return std::nullopt;
        }
        names << *set;
    }
    emit changed(process.pid());
    return names;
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
