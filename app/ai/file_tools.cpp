#include "file_tools.hpp"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringList>

#include <algorithm>

#include "../format.hpp"
#include "../function_notes.hpp"
#include "../program_file.hpp"
#include "../user_types.hpp"

namespace mmod::app::ai {
namespace {

QString hex(std::uint64_t v) {
    return QString::number(v, 16).toUpper();
}

// What `text` names in the file: an address (0x140001000), an offset in it (+1A2B0 or
// Game.exe+1A2B0), FUN_140001000, or a function's name (yours or its export name). Imports
// ("Sleep", "KERNEL32.dll!Sleep") give their slot.
std::optional<mmod::Address> fileTarget(const ProgramFile& file, const QString& given, QString* error) {
    const QString t = given.trimmed();
    if (t.isEmpty()) {
        *error = "Give `target`: an address, +offset, or a function's name.";
        return std::nullopt;
    }
    bool ok = false;
    static const QRegularExpression offset(QStringLiteral(R"(^(?:[^+]*\.(?:exe|dll))?\s*\+\s*(?:0x)?([0-9A-Fa-f]+)$)"),
                                           QRegularExpression::CaseInsensitiveOption);
    if (const auto m = offset.match(t); m.hasMatch()) {
        const auto rva = m.captured(1).toULongLong(&ok, 16);
        if (ok) return file.base() + rva;
    }
    static const QRegularExpression number(QStringLiteral(R"(^(?:FUN_|0x)?([0-9A-Fa-f]{5,16})$)"), QRegularExpression::CaseInsensitiveOption);
    if (const auto m = number.match(t); m.hasMatch()) {
        const auto at = m.captured(1).toULongLong(&ok, 16);
        if (ok && file.contains(at)) return at;
        if (ok) {
            *error = QStringLiteral("%1 isn't inside %2 (it's at %3 to %4); for an offset in the file write +%5.")
                         .arg(t, file.fileName(), formatAddress(file.base()), formatAddress(file.base() + file.image().image_size()),
                              m.captured(1));
            return std::nullopt;
        }
    }
    for (const auto& f : file.map().functions()) {
        if (file.name(f.start).compare(t, Qt::CaseInsensitive) == 0) return f.start;
    }
    for (const auto& e : file.image().exports()) {
        if (QString::fromStdString(e.name).compare(t, Qt::CaseInsensitive) == 0) return file.base() + e.rva;
    }
    for (const auto& i : file.image().imports()) {
        const QString full = QString::fromStdString(i.dll + "!" + i.name);
        if (full.compare(t, Qt::CaseInsensitive) == 0 || QString::fromStdString(i.name).compare(t, Qt::CaseInsensitive) == 0) {
            return file.base() + i.slot_rva;
        }
    }
    *error = QStringLiteral("Nothing in %1 is called '%2'. Give an address, +offset, or a name from file_functions.").arg(file.fileName(), t);
    return std::nullopt;
}

std::shared_ptr<ProgramFile> openFor(const QJsonObject& input, QString* error) {
    const QString path = input.value("file").toString().trimmed();
    if (path.isEmpty()) {
        *error = "Give `file`: the path of an EXE or DLL.";
        return nullptr;
    }
    return openProgramFile(path, error);
}

QString headline(const ProgramFile& file) {
    std::size_t by[5] = {};
    for (const auto& f : file.map().functions()) ++by[static_cast<int>(f.found)];
    return QStringLiteral("%1 (from disk, %2, loads at %3): %4 function(s) (%5 from its function table, %6 exports, %7 "
                          "found through calls, %8 through code pointers), %9 import(s).")
        .arg(QDir::toNativeSeparators(file.path()), file.image().is_64bit() ? "64-bit" : "32-bit", formatAddress(file.base()))
        .arg(file.map().functions().size())
        .arg(by[static_cast<int>(mmod::FoundBy::Table)])
        .arg(by[static_cast<int>(mmod::FoundBy::Export)])
        .arg(by[static_cast<int>(mmod::FoundBy::Call)])
        .arg(by[static_cast<int>(mmod::FoundBy::Pointer)])
        .arg(file.image().imports().size());
}

ToolResult functionsTool(const QJsonObject& input) {
    QString error;
    const auto file = openFor(input, &error);
    if (!file) return {error, true};
    auto list = file->functions(input.value("filter").toString().trimmed());
    const QString sort = input.value("sort").toString("address");
    if (sort == "callers") {
        std::stable_sort(list.begin(), list.end(), [&](auto* a, auto* b) {
            return file->map().callers(a->start).size() > file->map().callers(b->start).size();
        });
    } else if (sort == "size") {
        std::stable_sort(list.begin(), list.end(), [](auto* a, auto* b) { return a->instructions > b->instructions; });
    }
    const auto max = static_cast<std::size_t>(std::clamp(input.value("max_results").toInt(200), 1, 5000));
    QStringList lines{headline(*file)};
    lines << QStringLiteral("%1 listed%2:").arg(std::min(max, list.size())).arg(list.size() > max ? QStringLiteral(" of %1").arg(list.size()) : QString());
    for (std::size_t i = 0; i < list.size() && i < max; ++i) {
        const auto* f = list[i];
        lines << QStringLiteral("  %1  %2  callers %3, calls %4, %5 instr%6")
                     .arg(formatAddress(f->start), file->name(f->start))
                     .arg(file->map().callers(f->start).size())
                     .arg(f->calls.size() + f->slot_calls.size())
                     .arg(f->instructions)
                     .arg(f->found == mmod::FoundBy::Entry ? QStringLiteral(" (entry point)") : QString());
    }
    if (list.size() > max) lines << "  ... more; give `filter` or raise max_results.";
    lines << "file_decompile shows one as C; file_references shows what calls or uses something.";
    return {lines.join('\n')};
}

ToolResult decompileTool(const QJsonObject& input) {
    QString error;
    const auto file = openFor(input, &error);
    if (!file) return {error, true};
    const auto at = fileTarget(*file, input.value("target").toString(), &error);
    if (!at) return {error, true};
    if (const QString slot = file->slotName(*at); !slot.isEmpty()) {
        return {QStringLiteral("%1 is an import: its code is in %2, not in %3 (open that DLL to decompile it; file_references "
                               "shows who calls it here).")
                    .arg(slot, slot.section('!', 0, 0), file->fileName()),
                true};
    }
    const Decompiled d = file->decompile(*at);
    if (!d.ok) return {QStringLiteral("Couldn't decompile the code at %1: %2").arg(file->where(*at), d.error), true};
    QStringList lines = d.code.split('\n');
    const int max = std::clamp(input.value("max_lines").toInt(300), 10, 2000);
    const int total = static_cast<int>(lines.size());
    if (total > max) {
        lines = lines.mid(0, max);
        lines << QStringLiteral("// ... %1 more lines (raise max_lines)").arg(total - max);
    }
    QString head;
    if (const auto* f = file->map().at(d.start)) head = file->describe(*f, 30) + '\n';
    if (d.start != *at) head += QStringLiteral("// (it contains %1)\n").arg(formatAddress(*at));
    return {head + lines.join('\n')};
}

ToolResult referencesTool(const QJsonObject& input) {
    QString error;
    const auto file = openFor(input, &error);
    if (!file) return {error, true};
    const auto at = fileTarget(*file, input.value("target").toString(), &error);
    if (!at) return {error, true};
    const auto max = static_cast<std::size_t>(std::clamp(input.value("max_results").toInt(100), 1, 1000));
    const auto refs = mmod::find_references(file->reader(), mmod::code_ranges(file->image(), file->base()), *at, max + 1);
    const QString slot = file->slotName(*at);
    const QString what = slot.isEmpty() ? file->where(*at) : slot;
    QStringList lines;
    if (refs.empty()) {
        lines << QStringLiteral("No code in %1 refers to %2 (direct calls, jumps and address operands were searched; code that "
                                "reaches it through a computed pointer isn't found this way).")
                     .arg(file->fileName(), what);
    } else {
        lines << QStringLiteral("%1 place(s) in %2 refer to %3:")
                     .arg(refs.size() > max ? QStringLiteral("%1+").arg(max) : QString::number(refs.size()), file->fileName(), what);
        for (std::size_t i = 0; i < refs.size() && i < max; ++i) {
            lines << QStringLiteral("  %1  %2  %3").arg(file->where(refs[i].from), QString::fromUtf8(mmod::to_string(refs[i].kind).data()).leftJustified(7),
                                                        QString::fromStdString(refs[i].text));
        }
    }
    // And what a function calls itself.
    if (const auto* f = file->map().at(*at)) {
        QStringList calls;
        for (const mmod::Address c : f->calls) calls << QStringLiteral("%1 (%2)").arg(file->name(c), formatAddress(c));
        for (const mmod::Address s : f->slot_calls) {
            const QString n = file->slotName(s);
            calls << (n.isEmpty() ? QStringLiteral("through [%1]").arg(formatAddress(s)) : n);
        }
        lines << (calls.isEmpty() ? QStringLiteral("%1 calls nothing directly.").arg(file->name(*at))
                                  : QStringLiteral("%1 calls: %2").arg(file->name(*at), calls.join(", ")));
        const QStringList strs = file->strings(*f);
        if (!strs.isEmpty()) lines << QStringLiteral("It uses the strings: ") + strs.join(", ");
    }
    return {lines.join('\n')};
}

ToolResult stringsTool(const QJsonObject& input) {
    QString error;
    const auto file = openFor(input, &error);
    if (!file) return {error, true};
    const QString text = input.value("text").toString();
    const auto max = static_cast<std::size_t>(std::clamp(input.value("max_results").toInt(100), 1, 2000));
    const auto found = mmod::find_strings(file->reader(), mmod::data_ranges(file->image(), file->base()), 4, text.toStdString(), max + 1);
    if (found.empty()) return {QStringLiteral("No strings in %1 contain '%2'.").arg(file->fileName(), text)};
    QStringList lines{QStringLiteral("Strings in %1%2:").arg(file->fileName(), text.isEmpty() ? QString() : QStringLiteral(" containing '%1'").arg(text))};
    for (std::size_t i = 0; i < found.size() && i < max; ++i) {
        QString s = QString::fromStdString(found[i].text);
        if (s.size() > 200) s = s.left(200) + "...";
        s.replace('\\', QStringLiteral("\\\\")).replace('\n', QStringLiteral("\\n")).replace('\r', QStringLiteral("\\r")).replace('"', QStringLiteral("\\\""));
        QStringList users;
        for (const mmod::Address u : file->map().users(found[i].address)) users << file->name(u);
        if (users.size() > 8) users = users.mid(0, 8) << "...";
        lines << QStringLiteral("  %1  %2\"%3\"%4").arg(formatAddress(found[i].address), found[i].wide ? "L" : "", s,
                                                         users.isEmpty() ? QString() : "  used by " + users.join(", "));
    }
    if (found.size() > max) lines << "  ... more; narrow the text.";
    return {lines.join('\n')};
}

ToolResult searchTool(const QJsonObject& input, const std::atomic<bool>* cancel) {
    QString error;
    const auto file = openFor(input, &error);
    if (!file) return {error, true};
    const QString text = input.value("text").toString();
    if (text.trimmed().isEmpty()) return {"Give `text` to look for in the decompiled code.", true};
    const auto max = static_cast<std::size_t>(std::clamp(input.value("max_results").toInt(100), 1, 2000));
    const QString filter = input.value("filter").toString().trimmed();
    std::vector<mmod::Address> skipped;
    const auto matches = file->search(text, filter, max + 1, cancel, {}, &skipped);
    QString left;
    if (!skipped.empty()) {
        QStringList names;
        for (std::size_t i = 0; i < skipped.size() && i < 10; ++i) names << file->name(skipped[i]);
        left = QStringLiteral("\n(Not searched: %1 very big function(s), which can take minutes each to decompile: %2%3. "
                              "file_decompile one, and it's searched from then on.)")
                   .arg(skipped.size())
                   .arg(names.join(", "), skipped.size() > 10 ? ", ..." : "");
    }
    if (matches.empty()) {
        // Say what was searched, and where else such text can be: what isn't in machine code.
        const std::size_t total = file->functions(filter).size();
        const std::size_t searched = total - std::min(total, skipped.size());
        return {QStringLiteral("No decompiled code in %1%2 contains '%3' (%4 of its %5 function(s) searched%6). Only text in the "
                               "machine code's C is searched: names and strings used as data are in file_strings, a Unity "
                               "game's C# is in csharp_source, and shader property names are in the game's asset files.")
                    .arg(file->fileName(), filter.isEmpty() ? QString() : QStringLiteral(" (functions matching '%1')").arg(filter), text)
                    .arg(searched)
                    .arg(total)
                    .arg(cancel && *cancel ? QStringLiteral(", stopped early") : QString()) +
                left};
    }
    QStringList lines{QStringLiteral("Lines of decompiled code in %1 containing '%2':").arg(file->fileName(), text)};
    for (std::size_t i = 0; i < matches.size() && i < max; ++i) {
        QString line = matches[i].text;
        if (line.size() > 200) line = line.left(200) + "...";
        lines << QStringLiteral("  %1 line %2: %3").arg(file->name(matches[i].start)).arg(matches[i].line).arg(line);
    }
    if (matches.size() > max) lines << "  ... more; narrow it with `filter` or more text.";
    if (cancel && *cancel) lines << "(Stopped before going through every function.)";
    if (!left.isEmpty()) lines << left.mid(1);
    return {lines.join('\n')};
}

ToolResult exportTool(const QJsonObject& input, const std::atomic<bool>* cancel) {
    QString error;
    const auto file = openFor(input, &error);
    if (!file) return {error, true};
    const QString output = input.value("output").toString().trimmed();
    if (output.isEmpty()) return {"Give `output`: a new or empty folder to write into.", true};
    const auto summary = file->exportTo(output, input.value("filter").toString().trimmed(), cancel);
    if (!summary.ok) return {summary.error, true};
    return {summary.text() + "\nIn: " + QDir::toNativeSeparators(QFileInfo(output).absoluteFilePath()) +
            " (functions\\*.c, index.tsv: one line per function, calls.tsv: who calls what, strings.tsv: each string and its users)"};
}

ToolResult nameTool(const QJsonObject& input) {
    QString error;
    const auto file = openFor(input, &error);
    if (!file) return {error, true};
    const auto at = fileTarget(*file, input.value("target").toString(), &error);
    if (!at) return {error, true};
    const mmod::Address start = file->functionStart(*at).value_or(*at);
    const QString key = file->key(start);
    const QString name = input.value("name").toString().trimmed();
    const QString note = input.value("note").toString().trimmed();
    FunctionNotes::instance().set(key, {name, note});
    if (name.isEmpty() && note.isEmpty()) return {QStringLiteral("Removed the name of the function at %1.").arg(key)};
    return {QStringLiteral("Named the function at %1 \"%2\"%3. It's saved with the project, and applies in the running game too.")
                .arg(key, name, note.isEmpty() ? QString() : QStringLiteral(" with a note"))};
}

ToolResult signatureTool(const QJsonObject& input) {
    QString error;
    const auto file = openFor(input, &error);
    if (!file) return {error, true};
    const auto at = fileTarget(*file, input.value("target").toString(), &error);
    if (!at) return {error, true};
    const mmod::Address start = file->functionStart(*at).value_or(*at);
    return setSignature(file->key(start), input.value("signature").toString(), !file->image().is_64bit());
}

}  // namespace

ToolResult setSignature(const QString& key, const QString& prototype, bool x86) {
    const QString p = prototype.trimmed();
    if (p.isEmpty()) {
        UserTypes::instance().setSignature(key, {});
        return {QStringLiteral("Removed the signature of the function at %1.").arg(key)};
    }
    if (const QString problem = UserTypes::checkSignature(p, UserTypes::instance().text(), x86); !problem.isEmpty()) {
        return {QStringLiteral("That signature doesn't read as C: %1. Write it like: void TakeDamage(Player *this, float amount) "
                               "(types from define_types, or int, uint, float, double, bool, char, byte, short, longlong, "
                               "void*, ...).")
                    .arg(problem),
                true};
    }
    UserTypes::instance().setSignature(key, p);
    // Its name, if it has none of yours yet.
    static const QRegularExpression named(QStringLiteral(R"(([A-Za-z_]\w*)\s*\()"));
    const auto m = named.match(p);
    QString also;
    if (m.hasMatch() && !m.captured(1).startsWith(QStringLiteral("FUN_")) && !FunctionNotes::instance().find(key)) {
        FunctionNotes::instance().set(key, {m.captured(1), {}});
        also = QStringLiteral(" and named it %1").arg(m.captured(1));
    }
    return {QStringLiteral("Gave the function at %1 the signature %2%3. It's saved with the project; decompiling it and code "
                           "that calls it now use it.")
                .arg(key, p, also)};
}

ToolResult defineTypes(const QJsonObject& input) {
    const QString c = input.value("c").toString();
    const bool replace = input.value("replace").toBool();
    if (c.trimmed().isEmpty() && !replace) return {"Give `c`: C declarations (struct, union, enum, typedef).", true};
    auto& types = UserTypes::instance();
    // All of them as they'd be, checked together (a struct used by another can be redefined).
    QStringList given;
    const QString all = replace ? c : types.merged(c, &given);
    if (const QString problem = UserTypes::check(all); !problem.isEmpty()) {
        return {QStringLiteral("Not defined: %1").arg(problem), true};
    }
    types.setText(all);
    if (replace) given = types.names();
    return {QStringLiteral("Defined %1. Saved with the project; the decompiler uses them now (give a function a signature "
                           "with set_function_signature so its parameters get these types).")
                .arg(given.isEmpty() ? QStringLiteral("nothing") : given.join(", "))};
}

ToolResult listTypes() {
    const auto& types = UserTypes::instance();
    const QString c = types.text();
    const auto sigs = types.signatures();
    if (c.isEmpty() && sigs.empty()) return {"No types or signatures defined yet (define_types, set_function_signature)."};
    QStringList lines;
    if (!c.isEmpty()) lines << "Types (C):" << c;
    if (!sigs.empty()) {
        lines << "Signatures:";
        for (const auto& [key, p] : sigs) lines << QStringLiteral("  %1  %2").arg(key, p);
    }
    return {lines.join('\n')};
}

bool isFileTool(const QString& name) {
    return name.startsWith(QLatin1String("file_")) || name == QLatin1String("export_decompiled");
}

ToolResult runFileTool(const QString& name, const QJsonObject& input, const std::atomic<bool>* cancel) {
    if (name == "file_functions") return functionsTool(input);
    if (name == "file_decompile") return decompileTool(input);
    if (name == "file_references") return referencesTool(input);
    if (name == "file_strings") return stringsTool(input);
    if (name == "file_search_code") return searchTool(input, cancel);
    if (name == "file_name_function") return nameTool(input);
    if (name == "export_decompiled") return exportTool(input, cancel);
    if (name == "file_set_signature") return signatureTool(input);
    return {"Unknown tool: " + name, true};
}

}  // namespace mmod::app::ai
