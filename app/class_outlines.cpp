#include "class_outlines.hpp"

#include <QDir>
#include <QFile>
#include <QHash>
#include <QRegularExpression>
#include <QSet>

#include <map>
#include <vector>

#include "csharp_names.hpp"
#include "mmod/core/helper.hpp"
#include "mmod/core/mono.hpp"
#include "mmod/core/process.hpp"
#include "mono_link.hpp"

namespace mmod::app {

namespace {

// C#'s own names for the common types.
QString csharpType(QString type) {
    static const QHash<QString, QString> keywords = {
        {"System.Void", "void"},     {"System.Boolean", "bool"},   {"System.Byte", "byte"},     {"System.SByte", "sbyte"},
        {"System.Int16", "short"},   {"System.UInt16", "ushort"},  {"System.Int32", "int"},     {"System.UInt32", "uint"},
        {"System.Int64", "long"},    {"System.UInt64", "ulong"},   {"System.Single", "float"},  {"System.Double", "double"},
        {"System.Char", "char"},     {"System.String", "string"},  {"System.Object", "object"}, {"System.Decimal", "decimal"},
        {"single", "float"},         {"boolean", "bool"},          {"intptr", "IntPtr"},        {"uintptr", "UIntPtr"},
    };
    static const QRegularExpression word(QStringLiteral(R"([A-Za-z_][A-Za-z0-9_.]*)"));
    QString out;
    qsizetype at = 0;
    for (auto it = word.globalMatch(type); it.hasNext();) {
        const auto m = it.next();
        out += type.mid(at, m.capturedStart() - at);
        out += keywords.value(m.captured(), m.captured());
        at = m.capturedEnd();
    }
    out += type.mid(at);
    return out.replace('+', '.');
}

// "List`2" -> "List<T1, T2>" (the real names of the type parameters aren't known).
QString genericName(const QString& name) {
    const qsizetype tick = name.lastIndexOf('`');
    bool ok = false;
    const int count = tick > 0 ? name.mid(tick + 1).toInt(&ok) : 0;
    if (!ok || count <= 0) return name;
    QStringList params;
    for (int i = 1; i <= count; ++i) params << (count == 1 ? QStringLiteral("T") : QStringLiteral("T%1").arg(i));
    return name.left(tick) + '<' + params.join(", ") + '>';
}

// "int,Dictionary<string,int>" -> its two parameters (commas inside <> and [] don't split).
QStringList splitParams(const QString& signature) {
    QStringList out;
    int depth = 0;
    QString current;
    for (const QChar c : signature) {
        if (c == '<' || c == '[' || c == '(') ++depth;
        if (c == '>' || c == ']' || c == ')') --depth;
        if (c == ',' && depth == 0) {
            out << current.trimmed();
            current.clear();
        } else {
            current += c;
        }
    }
    if (!current.trimmed().isEmpty()) out << current.trimmed();
    return out;
}

// Access as C# writes it, from the metadata's flags (fields and methods: the low 3 bits).
QString memberAccess(std::uint32_t flags) {
    switch (flags & 7) {
    case 1: return QStringLiteral("private");
    case 2: return QStringLiteral("private protected");
    case 3: return QStringLiteral("internal");
    case 4: return QStringLiteral("protected");
    case 5: return QStringLiteral("protected internal");
    case 6: return QStringLiteral("public");
    default: return QStringLiteral("private");
    }
}

QString typeAccess(std::uint32_t flags) {
    switch (flags & 7) {
    case 0: return QStringLiteral("internal");
    case 1: case 2: return QStringLiteral("public");
    case 3: return QStringLiteral("private");
    case 4: return QStringLiteral("protected");
    case 5: return QStringLiteral("internal");
    case 6: return QStringLiteral("private protected");
    default: return QStringLiteral("protected internal");
    }
}

// A file or folder name Windows takes.
QString safeName(QString name) {
    static const QRegularExpression bad(QStringLiteral(R"([<>:"/\\|?*\x00-\x1f])"));
    name.replace(bad, QStringLiteral("_"));
    while (name.endsWith('.') || name.endsWith(' ')) name.chop(1);
    return name.isEmpty() ? QStringLiteral("_") : name.left(120);
}

struct Writer {
    mono::Client& client;
    std::uint64_t codeBase;
    QHash<std::uint64_t, QString> names;  // class handle -> full name
    // One class for the C# view: static values shown (read from the game), and which line is which.
    const Process* process = nullptr;
    std::vector<OutlineLine>* lines = nullptr;

    int lineOf(const QString& out) const { return static_cast<int>(out.count('\n')); }

    // ` = <value>` for a static number or bool field, read from the game now ("" if it can't be).
    QString valueOf(const mono::ClassInfo& c, const mono::Field& f) const {
        if (!process || !f.is_static() || f.is_const() || f.is_thread_static() || !c.static_data) return {};
        const auto vt = mono::value_type_of(f);
        if (!vt) return {};
        std::vector<std::byte> bytes(static_cast<std::size_t>(vt->second));
        if (process->read(c.static_data + f.offset, bytes.data(), bytes.size()) != bytes.size()) return {};
        QString text = QString::fromStdString(format_value(vt->first, bytes));
        if (vt->first == ValueType::Float) text += 'f';
        return QStringLiteral(" = ") + text;
    }

    QString nameOf(std::uint64_t klass) {
        if (!klass) return {};
        if (const auto it = names.constFind(klass); it != names.constEnd()) return *it;
        const auto info = client.describe(klass);
        const QString name = info ? QString::fromStdString(info->full_name) : QString();
        names.insert(klass, name);
        return name;
    }

    // One class (and its nested classes) at `indent`.
    void write(QString& out, const mono::ClassInfo& c, const mono::TypeEntry& entry, const QString& indent,
               const std::vector<std::pair<mono::ClassInfo, mono::TypeEntry>>& nested) {
        const std::uint32_t flags = entry.flags;
        const QString parent = nameOf(c.parent);
        const bool isInterface = (flags & 0x20) != 0;
        const bool isEnum = c.value_type && parent == QStringLiteral("System.Enum");
        QString head = typeAccess(flags);
        QString kind = QStringLiteral("class");
        if (isInterface) {
            kind = QStringLiteral("interface");
        } else if (isEnum) {
            kind = QStringLiteral("enum");
        } else if (c.value_type) {
            kind = QStringLiteral("struct");
        } else if ((flags & 0x80) && (flags & 0x100)) {
            head += QStringLiteral(" static");
        } else if (flags & 0x80) {
            head += QStringLiteral(" abstract");
        } else if (flags & 0x100) {
            head += QStringLiteral(" sealed");
        }
        const QString name = genericName(QString::fromStdString(c.name));
        out += indent + head + ' ' + kind + ' ' + name;
        if (!isEnum && !isInterface && !parent.isEmpty() && parent != QStringLiteral("System.Object") &&
            parent != QStringLiteral("System.ValueType")) {
            out += QStringLiteral(" : ") + csharpType(parent);
        }
        out += QStringLiteral("  // %1 bytes\n").arg(c.instance_size);
        out += indent + QStringLiteral("{\n");
        const QString in = indent + QStringLiteral("    ");
        bool any = false;
        for (const mono::Field& f : c.fields) {
            const QString fieldName = QString::fromStdString(f.name);
            if (isEnum) {
                if (!f.is_static()) continue;  // value__
                out += in + fieldName + QStringLiteral(",\n");
                any = true;
                continue;
            }
            QString line = in + memberAccess(f.flags);
            if (f.is_const()) line += QStringLiteral(" const");
            else if (f.is_static()) line += QStringLiteral(" static");
            if (!f.is_const() && (f.flags & 0x20)) line += QStringLiteral(" readonly");
            line += ' ' + csharpType(QString::fromStdString(f.type_name)) + ' ' + fieldName + valueOf(c, f) + ';';
            if (f.is_thread_static()) line += QStringLiteral("  // one per thread");
            else if (!f.is_static()) line += QStringLiteral("  // 0x%1").arg(f.offset, 0, 16);
            if (lines && indent.size() <= 4) lines->push_back({OutlineLine::Kind::Field, static_cast<int>(&f - c.fields.data()), lineOf(out)});
            out += line + '\n';
            any = true;
        }
        for (const mono::Method& m : c.methods) {
            if (any) out += '\n';
            any = true;
            const QString methodName = QString::fromStdString(m.name);
            if (client.il2cpp() && !m.is_abstract()) {
                if (const auto code = client.compile(m.handle); code && *code) {
                    out += in + (codeBase && *code > codeBase
                                     ? QStringLiteral("// Code: GameAssembly.dll+0x%1\n").arg(*code - codeBase, 0, 16)
                                     : QStringLiteral("// Code: 0x%1\n").arg(*code, 0, 16));
                }
            }
            QStringList params;
            const QStringList types = splitParams(QString::fromStdString(m.signature));
            for (int i = 0; i < types.size(); ++i) {
                const QString argName = i < static_cast<int>(m.param_names.size()) && !m.param_names[i].empty()
                                            ? QString::fromStdString(m.param_names[i])
                                            : QStringLiteral("arg%1").arg(i + 1);
                params << csharpType(types[i]) + ' ' + argName;
            }
            QString line = in;
            if (!isInterface) line += memberAccess(m.flags) + ' ';
            if (m.is_static()) line += QStringLiteral("static ");
            if (!isInterface && m.is_abstract()) line += QStringLiteral("abstract ");
            else if (!isInterface && (m.flags & 0x40) && !(m.flags & 0x20)) line += QStringLiteral("virtual ");
            if (methodName == QStringLiteral(".ctor") || methodName == QStringLiteral(".cctor")) {
                line += genericName(QString::fromStdString(c.name)).section('<', 0, 0);
            } else {
                line += csharpType(QString::fromStdString(m.return_type)) + ' ' + methodName;
            }
            line += '(' + params.join(QStringLiteral(", ")) + ')';
            line += isInterface || m.is_abstract() ? QStringLiteral(";") : QStringLiteral(" { }");
            if (lines && indent.size() <= 4) lines->push_back({OutlineLine::Kind::Method, static_cast<int>(&m - c.methods.data()), lineOf(out)});
            out += line + '\n';
        }
        for (const auto& [inner, innerEntry] : nested) {
            if (any) out += '\n';
            any = true;
            write(out, inner, innerEntry, in, {});
        }
        out += indent + QStringLiteral("}\n");
    }
};

}  // namespace

std::optional<QString> classOutline(mono::Client& client, const Process& process, const QString& className,
                                    std::vector<OutlineLine>* lines, QString* error) {
    std::string why;
    const auto c = client.find(className.toStdString(), &why);
    if (!c) {
        if (error) *error = QString::fromStdString(why);
        return std::nullopt;
    }
    mono::TypeEntry entry;
    if (const auto types = client.types(c->image, &why)) {
        for (const auto& t : *types) {
            if (t.token == c->token) entry = t;
        }
    }
    Writer writer{client, 0, {}, &process, lines};
    if (lines) lines->clear();
    QString text = QStringLiteral(
        "// %1 is IL2CPP code: the game keeps only machine code, so this is an outline of the class.\n"
        "// Edit, then Apply to the game: give a field a new value (= 2.5f; static ones show theirs now),\n"
        "// or make a method return a fixed value ({ return 5; }) or, if it returns nothing, do nothing ({ return; }).\n\n")
                       .arg(QString::fromStdString(c->name));
    const QString ns = QString::fromStdString(c->ns);
    if (!ns.isEmpty() && c->outer == 0) text += QStringLiteral("namespace ") + ns + QStringLiteral("\n{\n");
    writer.write(text, *c, entry, ns.isEmpty() || c->outer != 0 ? QString() : QStringLiteral("    "), {});
    if (!ns.isEmpty() && c->outer == 0) text += QStringLiteral("}\n");
    return text;
}

bool isEngineAssembly(const QString& name) {
    static const QStringList prefixes = {"System", "mscorlib", "netstandard", "Mono.", "UnityEngine", "Unity.",
                                         "Microsoft.", "Newtonsoft.", "nunit.", "Il2Cpp", "__Generated"};
    for (QString prefix : prefixes) {
        if (name.startsWith(prefix, Qt::CaseInsensitive)) return true;
        if (prefix.endsWith('.') && name.compare(prefix.chopped(1), Qt::CaseInsensitive) == 0) return true;
    }
    return false;
}

QString OutlineSummary::text() const {
    if (!ok) return QStringLiteral("Class outlines weren't written: ") + error;
    QString t = QStringLiteral("Wrote outlines of %1 class(es) from %2 assembly(ies) into %3 file(s).")
                    .arg(classes).arg(assemblies).arg(files);
    for (const QString& note : notes) t += '\n' + note;
    return t;
}

OutlineSummary writeClassOutlines(mono::Client& client, const QString& folder, std::uint64_t codeBase, bool allAssemblies,
                                  const std::atomic<bool>* cancelled,
                                  const std::function<void(int, int, const QString&)>& progress) {
    OutlineSummary summary;
    std::string error;
    const auto assemblies = client.assemblies(&error);
    if (!assemblies) {
        summary.error = QString::fromStdString(error);
        return summary;
    }
    // Everything to read first, so progress can count it.
    struct Job {
        mono::Assembly assembly;
        std::vector<mono::TypeEntry> types;
    };
    std::vector<Job> jobs;
    int total = 0;
    for (const mono::Assembly& a : *assemblies) {
        if (!allAssemblies && isEngineAssembly(QString::fromStdString(a.name))) continue;
        auto types = client.types(a.image, &error);
        if (!types) {
            summary.notes << QStringLiteral("%1: its classes couldn't be listed (%2).")
                                 .arg(QString::fromStdString(a.name), QString::fromStdString(error));
            continue;
        }
        total += static_cast<int>(types->size());
        jobs.push_back({a, std::move(*types)});
    }
    Writer writer{client, codeBase, {}};
    const QString header = QStringLiteral(
        "// An outline of the game's C# made by MMOD from the running game: not the game's code.\n// %1\n"
        "// Field offsets and code addresses are for this version of the game.\n\n")
        .arg(client.il2cpp() ? QStringLiteral("IL2CPP games keep only machine code, so method bodies are left out "
                                              "(decompile one in MMOD's Decompile tab).")
                             : QStringLiteral("Method bodies are left out."));
    int done = 0;
    for (const Job& job : jobs) {
        const QString assembly = QString::fromStdString(job.assembly.name);
        const QString root = QDir(folder).filePath(safeName(assembly));
        std::map<std::uint32_t, std::vector<const mono::TypeEntry*>> nestedOf;
        for (const auto& t : job.types) {
            if (t.enclosing) nestedOf[t.enclosing].push_back(&t);
        }
        QSet<QString> taken;
        int classes = 0;
        for (const auto& t : job.types) {
            if (cancelled && cancelled->load()) {
                summary.error = QStringLiteral("Stopped.");
                return summary;
            }
            if (progress && done % 25 == 0) progress(done, total, assembly);
            if (t.enclosing) continue;  // written inside its outer class
            ++done;
            if (t.raw_name == "<Module>") continue;
            const auto c = client.class_at(job.assembly.image, t.token, &error);
            if (!c) continue;
            // Nested classes (one level down; deeper ones are listed in their own outer class's file).
            std::vector<std::pair<mono::ClassInfo, mono::TypeEntry>> nested;
            std::vector<const mono::TypeEntry*> pending(nestedOf[t.token].begin(), nestedOf[t.token].end());
            for (std::size_t i = 0; i < pending.size(); ++i) {
                ++done;
                if (const auto inner = client.class_at(job.assembly.image, pending[i]->token)) {
                    nested.emplace_back(*inner, *pending[i]);
                    for (const auto* deeper : nestedOf[pending[i]->token]) pending.push_back(deeper);
                }
            }
            QString text = header;
            const QString ns = QString::fromStdString(c->ns);
            if (!ns.isEmpty()) text += QStringLiteral("namespace ") + ns + QStringLiteral("\n{\n");
            writer.write(text, *c, t, ns.isEmpty() ? QString() : QStringLiteral("    "), nested);
            if (!ns.isEmpty()) text += QStringLiteral("}\n");
            QString dir = root;
            for (const QString& part : ns.split('.', Qt::SkipEmptyParts)) dir += '/' + safeName(part);
            QString base = dir + '/' + safeName(genericName(QString::fromStdString(c->name)).section('<', 0, 0));
            QString path = base + QStringLiteral(".cs");
            for (int n = 2; taken.contains(path.toLower()); ++n) path = base + QStringLiteral("_%1.cs").arg(n);
            taken.insert(path.toLower());
            if (!QDir().mkpath(dir)) {
                summary.error = QStringLiteral("Couldn't make the folder ") + QDir::toNativeSeparators(dir);
                return summary;
            }
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || file.write(text.toUtf8()) < 0) {
                summary.error = QStringLiteral("Couldn't write ") + QDir::toNativeSeparators(path);
                return summary;
            }
            ++summary.files;
            classes += 1 + static_cast<int>(nested.size());
        }
        if (classes) ++summary.assemblies;
        summary.classes += classes;
    }
    if (progress) progress(total, total, QString());
    summary.ok = true;
    return summary;
}

OutlineSummary writeClassOutlinesOf(std::uint32_t pid, const QString& folder, bool allAssemblies,
                                    const std::atomic<bool>* cancelled,
                                    const std::function<void(int, int, const QString&)>& progress) {
    OutlineSummary summary;
    if (!MonoLink::instance().client(pid)) {
        summary.error = QStringLiteral("MMOD isn't connected to the game's C# runtime (Unity tab, or mono_connect).");
        return summary;
    }
    try {
        const Process process = Process::open(pid);
        const ModuleMap modules(process.modules());
        std::string error;
        const auto client = mono::Client::attach(process, modules, default_helper_path(), &error);
        if (!client) {
            summary.error = QString::fromStdString(error);
            return summary;
        }
        client->set_other_alphabets(CSharpNames::instance().otherAlphabets());
        client->set_renames(CSharpNames::instance().all());
        std::uint64_t codeBase = 0;
        for (const ModuleInfo& m : modules.modules()) {
            if (_wcsicmp(m.name.c_str(), L"GameAssembly.dll") == 0) codeBase = m.base;
        }
        return writeClassOutlines(*client, folder, codeBase, allAssemblies, cancelled, progress);
    } catch (const std::exception& e) {
        summary.error = QString::fromLocal8Bit(e.what());
        return summary;
    }
}

}  // namespace mmod::app
