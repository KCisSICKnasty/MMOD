#include "decompile_panel.hpp"

#include <QApplication>
#include <QDir>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonObject>
#include <QMouseEvent>
#include <QPointer>
#include <QTextCursor>
#include <QtConcurrent>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSplitter>
#include <QSyntaxHighlighter>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <map>
#include <optional>
#include <set>

#include <mmod/core/disasm.hpp>
#include <mmod/core/mono.hpp>
#include <mmod/decompiler/decompiler.hpp>

#include "analysis.hpp"
#include "format.hpp"
#include "function_notes.hpp"
#include "csharp_names.hpp"
#include "mono_link.hpp"
#include "target_text.hpp"
#include "theme.hpp"
#include "user_types.hpp"

namespace mmod::app {
namespace {

constexpr int kMaxListed = 20000;

// C keywords, numbers, strings and comments, in the theme's colours.
class CHighlighter final : public QSyntaxHighlighter {
public:
    explicit CHighlighter(QTextDocument* doc) : QSyntaxHighlighter(doc) {
        const bool dark = QApplication::palette().color(QPalette::Base).lightness() < 128;
        keyword_.setForeground(dark ? QColor(0x56, 0x9C, 0xD6) : QColor(0x00, 0x33, 0xB3));
        keyword_.setFontWeight(QFont::Bold);
        type_.setForeground(dark ? QColor(0x4E, 0xC9, 0xB0) : QColor(0x26, 0x7F, 0x99));
        number_.setForeground(dark ? QColor(0xB5, 0xCE, 0xA8) : QColor(0x09, 0x86, 0x58));
        string_.setForeground(dark ? QColor(0xCE, 0x91, 0x78) : QColor(0xA3, 0x15, 0x15));
        comment_.setForeground(dark ? QColor(0x6A, 0x99, 0x55) : QColor(0x00, 0x80, 0x00));
    }

protected:
    void highlightBlock(const QString& text) override {
        static const QRegularExpression keywords(QStringLiteral(
            R"(\b(if|else|while|do|for|foreach|in|return|break|continue|goto|switch|case|default|new|public|private|protected|internal|static|const|readonly|class|struct|enum|namespace|using|override|virtual|this|null|true|false|out|ref|var)\b)"));
        static const QRegularExpression types(QStringLiteral(
            R"(\b(void|bool|byte|ushort|uint|ulonglong|sbyte|short|int|long|ulong|longlong|float|double|float10|char|wchar_t|string|object|undefined[248]?|code)\b)"));
        static const QRegularExpression numbers(QStringLiteral(R"(\b(0x[0-9a-fA-F]+|\d+(\.\d+)?)\b)"));
        static const QRegularExpression strings(QStringLiteral(R"("([^"\\]|\\.)*"|'([^'\\]|\\.)*')"));
        auto paint = [&](const QRegularExpression& re, const QTextCharFormat& f) {
            for (auto it = re.globalMatch(text); it.hasNext();) {
                const auto m = it.next();
                setFormat(static_cast<int>(m.capturedStart()), static_cast<int>(m.capturedLength()), f);
            }
        };
        paint(numbers, number_);
        paint(types, type_);
        paint(keywords, keyword_);
        paint(strings, string_);
        // Comments: /* ... */ across lines.
        int start = previousBlockState() == 1 ? 0 : static_cast<int>(text.indexOf(QStringLiteral("/*")));
        setCurrentBlockState(0);
        while (start >= 0) {
            const int end = static_cast<int>(text.indexOf(QStringLiteral("*/"), start));
            const int length = end < 0 ? static_cast<int>(text.size()) - start : end - start + 2;
            setFormat(start, length, comment_);
            if (end < 0) {
                setCurrentBlockState(1);
                break;
            }
            start = static_cast<int>(text.indexOf(QStringLiteral("/*"), start + length));
        }
    }

private:
    QTextCharFormat keyword_, type_, number_, string_, comment_;
};

// The decompiler kept per game (making one loads the x86-64 language: a moment).
struct GameDecompiler {
    const mmod::Process* process = nullptr;
    std::unique_ptr<mmod::decompiler::Decompiler> decompiler;
    std::shared_ptr<mmod::ModuleMap> modules;
    QStringList typeProblems;  // your types or signatures that didn't apply
};
std::map<std::uint32_t, GameDecompiler>& games() {
    static std::map<std::uint32_t, GameDecompiler> map;
    return map;
}

QString hex(std::uint64_t v) {
    return QStringLiteral("%1").arg(v, 0, 16).toUpper();
}

// The decompiler's name for a C# method's code. Code the linker shared between several methods
// says so (System_Object__ctor_and_12_more), since the name is only one of them.
std::string csharpName(const mmod::mono::MethodAt& m) {
    return m.shared() ? m.name + "_and_" + std::to_string(*m.others) + "_more" : m.name;
}

// A name for code in the game: the C# method, an export or import, else Module+offset.
std::string nameInGame(const mmod::Process& process, const mmod::ModuleMap& modules, mmod::Address at) {
    if (const auto note = FunctionNotes::instance().find(FunctionNotes::keyFor(process, modules, at)); note && !note->name.isEmpty()) {
        return note->name.toStdString();
    }
    if (auto client = MonoLink::instance().client(process.pid())) {
        if (const auto m = client->method_at(at); m && m->code == at) return csharpName(*m);
    }
    if (auto symbol = mmod::module_symbol(process, modules, at); !symbol.empty()) return symbol;
    if (const auto* m = modules.find(at)) {
        return std::string(m->name.begin(), m->name.end()) + "+" + hex(at - m->base).toStdString();
    }
    return {};
}

// Tells the decompiler about C# classes and methods (Unity games), so a method's code reads as
// this->health and PlayerHealth_TakeDamage(this, amount) instead of raw offsets.
class CSharpTypes {
public:
    CSharpTypes(mmod::decompiler::Decompiler& decompiler, mmod::mono::Client& client)
        : d_(decompiler), c_(client), il2cpp_(client.il2cpp()), pointer_(static_cast<std::uint32_t>(client.pointer_size())),
          kHeader(2 * pointer_) {}

    // The signature of the C# method `m` (its code at `code`), with its class's layout.
    void describeMethod(const mmod::mono::MethodAt& at, int depth) {
        const auto klass = c_.describe(at.klass);
        if (!klass) return;
        const mmod::mono::Method* method = nullptr;
        for (const auto& m : klass->methods) {
            if (m.handle == at.method) method = &m;
        }
        if (!method) return;
        std::vector<mmod::decompiler::Parameter> params;
        if (!method->is_static()) {
            params.push_back({klass->value_type ? "ptr" : "ptr:" + structName(*klass), "this"});
            if (!klass->value_type) defineClass(*klass, depth);
        }
        // Parameters: "single,int" (Mono) or "System.Single,System.Int32" (IL2CPP).
        std::size_t n = 0;
        for (const auto& type : splitTypes(method->signature)) {
            std::string label = n < method->param_names.size() ? method->param_names[n] : std::string();
            if (label.empty() || !ascii(label) || label == "this" || label == "method") label = "arg" + std::to_string(n + 1);
            params.push_back({typeOfName(type, depth - 1), label});
            ++n;
        }
        if (il2cpp_) params.push_back({"ptr:MethodInfo", "method"});  // IL2CPP passes the method itself last
        d_.set_signature(at.code, at.name, typeOfName(method->return_type, depth - 1), params);
    }

private:
    static bool ascii(const std::string& s) {
        return std::all_of(s.begin(), s.end(), [](char ch) { return static_cast<unsigned char>(ch) < 0x80; });
    }
    // A readable, unique struct name. Obfuscated names already come as stand-ins (Class_PJCZG692,
    // the same every session); anything else not in ASCII gets its address.
    std::string structName(const mmod::mono::ClassInfo& k) const {
        if (ascii(k.full_name)) return k.full_name;
        return "Class_" + QString::number(k.handle, 16).toUpper().toStdString();
    }
    static std::string fieldName(const mmod::mono::Field& f) {
        std::string name = f.name;
        // C# properties' backing fields: "<Health>k__BackingField" -> "Health".
        if (name.size() > 2 && name.front() == '<') {
            if (const auto end = name.find('>'); end != std::string::npos) name = name.substr(1, end - 1);
        }
        if (!ascii(name) || name.empty()) return "field_0x" + QString::number(f.offset, 16).toUpper().toStdString();
        return name;
    }
    static std::vector<std::string> splitTypes(const std::string& text) {
        std::vector<std::string> out;
        int depth = 0;
        std::string current;
        for (char ch : text) {
            if (ch == '<') ++depth;
            if (ch == '>') --depth;
            if (ch == ',' && depth == 0) {
                out.push_back(current);
                current.clear();
            } else {
                current += ch;
            }
        }
        if (!current.empty()) out.push_back(current);
        return out;
    }
    static std::optional<std::string> primitive(const std::string& t) {
        static const std::map<std::string, std::string> known = {
            {"System.Boolean", "bool"}, {"bool", "bool"},           {"System.Char", "wchar_t"}, {"char", "wchar_t"},
            {"System.SByte", "sbyte"},  {"sbyte", "sbyte"},         {"System.Byte", "byte"},    {"byte", "byte"},
            {"System.Int16", "short"},  {"short", "short"},         {"System.UInt16", "ushort"}, {"ushort", "ushort"},
            {"System.Int32", "int"},    {"int", "int"},             {"System.UInt32", "uint"},  {"uint", "uint"},
            {"System.Int64", "longlong"}, {"long", "longlong"},     {"System.UInt64", "ulonglong"}, {"ulong", "ulonglong"},
            {"System.Single", "float"}, {"single", "float"},        {"float", "float"},          {"System.Double", "double"},
            {"double", "double"},       {"System.IntPtr", "longlong"}, {"intptr", "longlong"},   {"System.UIntPtr", "ulonglong"},
            {"System.Void", "void"},    {"void", "void"},
        };
        const auto it = known.find(t);
        if (it == known.end()) return std::nullopt;
        return it->second;
    }
    // A type by its C# name (parameters, return values).
    std::string typeOfName(std::string name, int depth) {
        while (!name.empty() && name.front() == ' ') name.erase(0, 1);
        if (const auto p = primitive(name)) return *p;
        if (name == "System.String" || name == "string") return stringType();
        if (name.empty() || name.find('<') != std::string::npos || name.find('[') != std::string::npos ||
            name.find('&') != std::string::npos) {
            return "undefined8";
        }
        const auto k = c_.find(name, nullptr);
        if (!k) return "undefined8";
        if (k->value_type) return enumBase(*k).value_or("undefined8");
        if (depth > 0) defineClass(*k, depth);
        return "ptr:" + structName(*k);
    }
    // A field's type.
    std::string typeOfField(const mmod::mono::Field& f, int depth) {
        using namespace mmod::mono;
        switch (f.type_code) {
            case type_code::Boolean: return "bool";
            case type_code::Char: return "wchar_t";
            case type_code::I1: return "sbyte";
            case type_code::U1: return "byte";
            case type_code::I2: return "short";
            case type_code::U2: return "ushort";
            case type_code::I4: return "int";
            case type_code::U4: return "uint";
            case type_code::I8: return "longlong";
            case type_code::U8: return "ulonglong";
            case type_code::IntPtr: return pointer_ == 4 ? "int" : "longlong";
            case type_code::UIntPtr: return pointer_ == 4 ? "uint" : "ulonglong";
            case type_code::R4: return "float";
            case type_code::R8: return "double";
            case type_code::String: return stringType();
            default: break;
        }
        const auto k = f.type_class ? c_.describe(f.type_class) : std::nullopt;
        if (!c_.holds_reference(f)) {
            // A struct inside the object: its fields, without an object header.
            if (k && k->instance_size > kHeader) {
                if (depth > 0) defineValueType(*k, depth - 1);
                if (d_.has_struct(structName(*k))) return "struct:" + structName(*k);
                return "bytes:" + std::to_string(k->instance_size - kHeader);
            }
            return pointer_ == 4 ? "undefined4" : "undefined8";
        }
        if (!k || f.type_code == type_code::SzArray || f.type_code == type_code::Array) return "ptr";
        if (depth > 0) defineClass(*k, depth - 1);
        return "ptr:" + structName(*k);
    }
    std::optional<std::string> enumBase(const mmod::mono::ClassInfo& k) {
        const auto value = c_.field(k, "value__");
        if (!value) return std::nullopt;
        return typeOfField(*value, 0);
    }
    std::string stringType() {
        if (!d_.has_struct("System.String")) {
            d_.define_struct("System.String", kHeader + 8,
                             {{header0(), 0, "ptr"}, {header1(), pointer_, "ptr"}, {"length", kHeader, "int"}, {"chars", kHeader + 4, "wchar_t"}});
        }
        return "ptr:System.String";
    }
    std::string header0() const { return il2cpp_ ? "klass" : "vtable"; }
    std::string header1() const { return il2cpp_ ? "monitor" : "sync"; }
    // An object's layout: the header, then every field (inherited ones too).
    void defineClass(const mmod::mono::ClassInfo& k, int depth) {
        const std::string name = structName(k);
        if (d_.has_struct(name) || budget_ <= 0 || k.instance_size < kHeader) return;
        --budget_;
        std::vector<mmod::decompiler::StructField> fields{{header0(), 0, "ptr"}, {header1(), pointer_, "ptr"}};
        for (const auto& f : c_.all_fields(k)) {
            if (f.is_static()) continue;
            fields.push_back({fieldName(f), f.offset, typeOfField(f, depth)});
        }
        d_.define_struct(name, k.instance_size, fields);
    }
    // A struct's layout where it's embedded: no header, so offsets are 0x10 less.
    void defineValueType(const mmod::mono::ClassInfo& k, int depth) {
        const std::string name = structName(k);
        if (d_.has_struct(name) || budget_ <= 0 || k.instance_size <= kHeader) return;
        --budget_;
        std::vector<mmod::decompiler::StructField> fields;
        for (const auto& f : c_.all_fields(k)) {
            if (f.is_static() || f.offset < kHeader) continue;
            fields.push_back({fieldName(f), f.offset - kHeader, typeOfField(f, depth)});
        }
        d_.define_struct(name, k.instance_size - kHeader, fields);
    }

    mmod::decompiler::Decompiler& d_;
    mmod::mono::Client& c_;
    bool il2cpp_ = false;
    std::uint32_t pointer_ = 8;  // the game's pointer size (4 in 32-bit games)
    std::uint32_t kHeader = mmod::mono::kObjectHeader;  // an object's header: two pointers
    int budget_ = 60;  // structs per decompile at most (big games have huge class graphs)
};

}  // namespace

Decompiled decompileInGame(const mmod::Process& process, const mmod::ModuleMap& modules, mmod::Address address,
                           const std::string& csharpMethod) {
    Decompiled d;
    auto& entry = games()[process.pid()];
    if (entry.process != &process || !entry.decompiler) {
        entry = {};
        entry.process = &process;
        entry.modules = std::make_shared<mmod::ModuleMap>(modules);
        mmod::decompiler::CodeSource source;
        source.read = [&process](mmod::Address at, void* out, std::size_t size) { return process.read(at, out, size); };
        source.name = [&process, mods = entry.modules](mmod::Address at) { return nameInGame(process, *mods, at); };
        std::string error;
        entry.decompiler = mmod::decompiler::Decompiler::create(source, mmod::decompiler::default_language_dir(), &error,
                                                                process.pointer_size() == 4);
        if (!entry.decompiler) {
            d.error = QString::fromStdString(error);
            games().erase(process.pid());
            return d;
        }
        // Your types and signatures (before the C# classes, so yours win).
        entry.typeProblems = UserTypes::instance().applyTo(*entry.decompiler, [&process, &modules](const QString& key) -> std::optional<mmod::Address> {
            QString ignored;
            return resolveTargetText(key, &process, modules, nullptr, &ignored);
        });
    }
    *entry.modules = modules;
    // Where the function starts.
    mmod::Address start = address;
    std::string name;
    bool found = false;
    bool asked = false;   // named and typed as the method asked for (code shared with others)
    QString sharedNote;   // says so at the top
    auto client = MonoLink::instance().client(process.pid());
    std::optional<CSharpTypes> csharp;
    if (client) {
        csharp.emplace(*entry.decompiler, *client);
        auto m = client->method_at(address);
        // A method asked for by name: that one, even if its code is shared with others (and even
        // before MMOD knows whether it is: the code index may still be counting).
        if (m && !csharpMethod.empty()) {
            if (auto wanted = client->method_named(csharpMethod); wanted && wanted->code == m->code) {
                wanted->size = m->size;
                wanted->others = m->others;
                if (m->shared()) {
                    // Another of the methods, when the code index lists a different one first.
                    const QString example = wanted->name == m->name
                                                ? QString()
                                                : QStringLiteral(" (e.g. %1)").arg(QString::fromStdString(m->name));
                    sharedNote = QStringLiteral("// The compiler merged identical methods: this code is also %1+ other C# method%2%3.\n")
                                     .arg(*m->others)
                                     .arg(*m->others == 1 ? QString() : QStringLiteral("s"))
                                     .arg(example);
                } else if (wanted->method != m->method) {
                    sharedNote = QStringLiteral("// The compiler merged identical methods: this code is also %1.\n")
                                     .arg(QString::fromStdString(m->name));
                }
                m = wanted;
                asked = true;
            }
        }
        if (m) {
            start = m->code;
            name = asked ? m->name : csharpName(*m);
            found = true;
            // Its signature, and its class's fields two levels deep. Not for code shared by several
            // methods: which one's signature (and `this`) applies depends on the caller.
            if (!m->shared() || asked) {
                csharp->describeMethod(*m, 2);
            } else {
                entry.decompiler->name_function(start, name, false);  // drop a signature given before it was known
            }
        }
    }
    if (!found) {
        if (const auto s = mmod::function_start(process, modules, address)) start = *s;
        name = nameInGame(process, modules, start);
    }
    const auto note = FunctionNotes::instance().find(FunctionNotes::keyFor(process, modules, start));
    if (note && !note->name.isEmpty()) name = note->name.toStdString();
    // Name the import slots the function calls through, so calls read as Sleep(...).
    {
        const auto bounds = mmod::function_bounds(process, modules, start);
        const mmod::Address end = bounds ? bounds->second : start + 0x800;
        static const QRegularExpression slot(QStringLiteral(R"(^(call|jmp) qword ptr \[(0x[0-9A-Fa-f]+)\])"));
        for (mmod::Address at = start; at < end;) {
            const auto code = mmod::disassemble(process, at, 64);
            if (code.empty()) break;
            for (const auto& i : code) {
                if (i.address >= end) break;
                // Direct calls to functions with real names (C# methods, exports).
                if (i.target && i.text.rfind("call", 0) == 0 && *i.target != start) {
                    // A C# method: its name and signature.
                    std::optional<mmod::mono::MethodAt> method;
                    if (client) method = client->method_at(*i.target);
                    if (method && method->code == *i.target && method->shared()) {
                        // Code shared by several C# methods: named as such, with no one method's signature.
                        entry.decompiler->name_function(*i.target, nameInGame(process, modules, *i.target), false);
                    } else if (method && method->code == *i.target) {
                        csharp->describeMethod(*method, 0);
                        const auto note = FunctionNotes::instance().find(FunctionNotes::keyFor(process, modules, *i.target));
                        if (note && !note->name.isEmpty()) entry.decompiler->name_function(*i.target, note->name.toStdString());
                    } else {
                        const std::string callee = nameInGame(process, modules, *i.target);
                        if (!callee.empty() && callee.find('+') == std::string::npos) entry.decompiler->name_function(*i.target, callee);
                    }
                }
                const auto m = slot.match(QString::fromStdString(i.text));
                if (m.hasMatch()) {
                    const mmod::Address target = m.captured(2).mid(2).toULongLong(nullptr, 16);
                    if (const auto symbol = mmod::module_symbol(process, modules, target); !symbol.empty()) {
                        entry.decompiler->name_code_pointer(target, symbol);
                    }
                }
            }
            at = code.back().address + code.back().length;
        }
    }
    const auto r = entry.decompiler->decompile(start, name);
    d.ok = r.ok;
    d.code = QString::fromStdString(r.code).trimmed();
    if (!sharedNote.isEmpty()) d.code = sharedNote + d.code;
    if (d.ok) d.code = typeProblemsComment(entry.typeProblems) + d.code;
    if (note && !note->note.isEmpty()) d.code = QStringLiteral("// Note: ") + QString(note->note).replace('\n', QStringLiteral("\n// ")) + "\n" + d.code;
    d.error = QString::fromStdString(r.error);
    d.start = start;
    d.name = QString::fromStdString(name);
    return d;
}

void forgetGameDecompiler(std::uint32_t pid) {
    games().erase(pid);
}

void forgetGameDecompilers() {
    games().clear();
}

DecompilePanel::DecompilePanel(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    auto* top = new QHBoxLayout;
    targetEdit_ = new QLineEdit(this);
    targetEdit_->setObjectName(QStringLiteral("decompileTargetEdit"));
    targetEdit_->setPlaceholderText(tr("Code to decompile: Game.exe+1A2B0, an address, or mono:Class:Method"));
    targetEdit_->setClearButtonEnabled(true);
    decompileButton_ = new QPushButton(tr("Decompile"), this);
    decompileButton_->setObjectName(QStringLiteral("decompileButton"));
    openButton_ = new QPushButton(tr("Open file…"), this);
    openButton_->setObjectName(QStringLiteral("decompileOpenFileButton"));
    openButton_->setToolTip(tr("Open an EXE or DLL from disk to study it without running it"));
    auto* copy = new QPushButton(tr("Copy"), this);
    copy->setObjectName(QStringLiteral("decompileCopyButton"));
    backButton_ = new QPushButton(QStringLiteral("◀"), this);
    backButton_->setObjectName(QStringLiteral("decompileBackButton"));
    backButton_->setToolTip(tr("Back to the function shown before"));
    forwardButton_ = new QPushButton(QStringLiteral("▶"), this);
    forwardButton_->setObjectName(QStringLiteral("decompileForwardButton"));
    forwardButton_->setToolTip(tr("Forward again"));
    for (auto* b : {backButton_, forwardButton_}) {
        b->setFixedWidth(b->fontMetrics().horizontalAdvance(QStringLiteral("◀")) + 24);
        b->setEnabled(false);
        top->addWidget(b);
    }
    top->addWidget(targetEdit_, 1);
    top->addWidget(decompileButton_);
    top->addWidget(openButton_);
    top->addWidget(copy);
    auto* callers = new QPushButton(tr("Callers"), this);
    callers->setObjectName(QStringLiteral("decompileCallersButton"));
    callers->setToolTip(tr("What calls the function shown"));
    auto* strings = new QPushButton(tr("Strings…"), this);
    strings->setObjectName(QStringLiteral("decompileStringsButton"));
    strings->setToolTip(tr("Text in the program (the open file, or the module of the function shown), and the code that uses it"));
    auto* rename = new QPushButton(tr("Rename…"), this);
    rename->setObjectName(QStringLiteral("decompileRenameButton"));
    rename->setToolTip(tr("Give the function shown a name and a note (saved with the project)"));
    auto* calls = new QPushButton(tr("Calls"), this);
    calls->setObjectName(QStringLiteral("decompileCallsButton"));
    calls->setToolTip(tr("What the function shown calls (double-click a name in the code to go to it)"));
    top->addWidget(callers);
    top->addWidget(calls);
    top->addWidget(strings);
    top->addWidget(rename);
    auto* signature = new QPushButton(tr("Signature…"), this);
    signature->setObjectName(QStringLiteral("decompileSignatureButton"));
    signature->setToolTip(tr("Give the function shown its return type and parameters in C (saved with the project)"));
    auto* types = new QPushButton(tr("Types…"), this);
    types->setObjectName(QStringLiteral("decompileTypesButton"));
    types->setToolTip(tr("Your types in C (structs, enums): parameters of these types read as player->health"));
    top->addWidget(signature);
    top->addWidget(types);
    connect(signature, &QPushButton::clicked, this, [this] {
        if (!shownStart_ || shownKey().isEmpty()) {
            QMessageBox::information(this, tr("Signature"), tr("Decompile a function first."));
            return;
        }
        bool ok = false;
        const QString text = QInputDialog::getText(this, tr("Signature"),
                                                   tr("This function in C, e.g. void TakeDamage(Player *this, float amount)\n"
                                                      "(empty: none of yours):"),
                                                   QLineEdit::Normal, shownSignature(), &ok);
        // OK on the decompiler's own guess, unchanged, isn't a signature of yours.
        if (!ok || (text.trimmed() == shownSignature() && !UserTypes::instance().signature(shownKey()))) return;
        QString error;
        if (!setShownSignature(text, &error)) QMessageBox::warning(this, tr("Signature"), error);
    });
    connect(types, &QPushButton::clicked, this, &DecompilePanel::editTypes);
    layout->addLayout(top);
    whatLabel_ = new QLabel(tr("Decompile a function of the attached game (right-click code in the Memory tab), or open "
                               "a file from disk."),
                            this);
    whatLabel_->setObjectName(QStringLiteral("decompileWhatLabel"));
    whatLabel_->setWordWrap(true);
    whatLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(whatLabel_);

    auto* splitter = new QSplitter(Qt::Horizontal, this);
    fileSide_ = new QWidget(splitter);
    auto* side = new QVBoxLayout(fileSide_);
    side->setContentsMargins(0, 0, 0, 0);
    filterEdit_ = new QLineEdit(fileSide_);
    filterEdit_->setObjectName(QStringLiteral("decompileFilterEdit"));
    filterEdit_->setPlaceholderText(tr("Find functions by name"));
    filterEdit_->setClearButtonEnabled(true);
    functions_ = new QTreeWidget(fileSide_);
    functions_->setObjectName(QStringLiteral("decompileFunctionList"));
    functions_->setHeaderLabels({tr("Function"), tr("Address"), tr("Callers")});
    functions_->setSortingEnabled(true);
    functions_->sortByColumn(1, Qt::AscendingOrder);
    functions_->headerItem()->setToolTip(2, tr("How many functions call it"));
    functions_->setRootIsDecorated(false);
    functions_->setUniformRowHeights(true);
    functions_->setColumnWidth(0, 240);
    auto* close = new QPushButton(tr("Close file"), fileSide_);
    close->setObjectName(QStringLiteral("decompileCloseFileButton"));
    searchButton_ = new QPushButton(tr("Find in code…"), fileSide_);
    searchButton_->setObjectName(QStringLiteral("decompileSearchButton"));
    searchButton_->setToolTip(tr("Search the decompiled C of every function listed (decompiles them all the first time, "
                                 "which takes a while for big programs)"));
    exportButton_ = new QPushButton(tr("Export all…"), fileSide_);
    exportButton_->setObjectName(QStringLiteral("decompileExportButton"));
    exportButton_->setToolTip(tr("Write every function listed as C into a folder, with an index, who calls what, and "
                                 "the strings each uses"));
    stopButton_ = new QPushButton(tr("Stop"), fileSide_);
    stopButton_->setObjectName(QStringLiteral("decompileStopButton"));
    stopButton_->hide();
    auto* fileButtons = new QHBoxLayout;
    fileButtons->addWidget(searchButton_);
    fileButtons->addWidget(exportButton_);
    fileButtons->addWidget(stopButton_);
    side->addWidget(filterEdit_);
    side->addWidget(functions_, 1);
    side->addLayout(fileButtons);
    side->addWidget(close);
    fileSide_->hide();
    view_ = new QPlainTextEdit(splitter);
    view_->setObjectName(QStringLiteral("decompileView"));
    view_->setReadOnly(true);
    view_->setLineWrapMode(QPlainTextEdit::NoWrap);
    view_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    new CHighlighter(view_->document());
    splitter->addWidget(fileSide_);
    auto* right = new QSplitter(Qt::Vertical, splitter);
    // The code, and under it (for a Mono game's C# source) editing it in the game.
    auto* viewBox = new QWidget(right);
    auto* viewLayout = new QVBoxLayout(viewBox);
    viewLayout->setContentsMargins(0, 0, 0, 0);
    view_->setParent(viewBox);
    viewLayout->addWidget(view_, 1);
    csharpBar_ = new QWidget(viewBox);
    csharpBar_->setObjectName(QStringLiteral("csharpEditBar"));
    auto* bar = new QHBoxLayout(csharpBar_);
    bar->setContentsMargins(0, 0, 0, 0);
    csharpEdit_ = new QPushButton(tr("Edit"), csharpBar_);
    csharpEdit_->setObjectName(QStringLiteral("csharpEditButton"));
    csharpEdit_->setCheckable(true);
    csharpEdit_->setToolTip(tr("Change the code of the methods shown, or fields' values, then Apply to the game (or Save as "
                               "mod). Names, types and parameters can't change."));
    csharpApply_ = new QPushButton(tr("Apply to the game"), csharpBar_);
    csharpApply_->setObjectName(QStringLiteral("csharpApplyButton"));
    csharpApply_->setToolTip(tr("Compiles the changed methods and makes the game run them instead of its own, until you "
                                "Revoke or the game closes. Nothing on disk changes."));
    csharpSaveMod_ = new QPushButton(tr("Save as mod"), csharpBar_);
    csharpSaveMod_->setObjectName(QStringLiteral("csharpSaveModButton"));
    csharpSaveMod_->setToolTip(tr("Mono games with BepInEx 5: makes the changes a BepInEx plugin, a mod that loads each time "
                                  "the game starts, and adds it to Tools > Mods, switched on"));
    csharpRevoke_ = new QPushButton(tr("Revoke"), csharpBar_);
    csharpRevoke_->setObjectName(QStringLiteral("csharpRevokeButton"));
    csharpRevoke_->setToolTip(tr("Puts back the game's own code of this class's edited methods"));
    csharpStatus_ = new QLabel(csharpBar_);
    csharpStatus_->setObjectName(QStringLiteral("csharpEditStatus"));
    csharpStatus_->setWordWrap(true);
    csharpStatus_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    bar->addWidget(csharpEdit_);
    bar->addWidget(csharpApply_);
    bar->addWidget(csharpSaveMod_);
    bar->addWidget(csharpRevoke_);
    bar->addWidget(csharpStatus_, 1);
    viewLayout->addWidget(csharpBar_);
    csharpBar_->hide();
    csharpApply_->setEnabled(false);
    csharpSaveMod_->setEnabled(false);
    csharpRevoke_->setEnabled(false);
    connect(csharpEdit_, &QPushButton::toggled, this, [this](bool on) {
        view_->setReadOnly(!on);
        if (on) view_->setFocus();
        const bool changed = on && view_->toPlainText().trimmed() != csharpShown_.trimmed();
        csharpApply_->setEnabled(changed);
        csharpSaveMod_->setEnabled(changed);
    });
    connect(view_, &QPlainTextEdit::textChanged, this, [this] {
        if (!csharpShown_.isEmpty()) {
            const bool changed = csharpEdit_->isChecked() && view_->toPlainText().trimmed() != csharpShown_.trimmed();
            csharpApply_->setEnabled(changed);
            csharpSaveMod_->setEnabled(changed);
        }
    });
    connect(csharpSaveMod_, &QPushButton::clicked, this, [this] {
        csharpStatus_->setText(tr("Making the mod…"));
        emit csharpSaveModRequested(csharpClass_, csharpMethod_, csharpShown_, view_->toPlainText());
    });
    connect(csharpApply_, &QPushButton::clicked, this, [this] {
        csharpStatus_->setText(tr("Compiling…"));
        emit csharpApplyRequested(csharpClass_, csharpMethod_, csharpShown_, view_->toPlainText());
    });
    connect(csharpRevoke_, &QPushButton::clicked, this, [this] { emit csharpRevokeRequested(csharpClass_); });
    right->addWidget(viewBox);
    auto* resultsBox = new QWidget(right);
    auto* resultsLayout = new QVBoxLayout(resultsBox);
    resultsLayout->setContentsMargins(0, 0, 0, 0);
    resultsLabel_ = new QLabel(resultsBox);
    resultsLabel_->setObjectName(QStringLiteral("decompileResultsLabel"));
    results_ = new QTreeWidget(resultsBox);
    results_->setObjectName(QStringLiteral("decompileResults"));
    results_->setHeaderLabels({tr("Where"), tr("Kind"), tr("Instruction / text")});
    results_->setRootIsDecorated(false);
    results_->setUniformRowHeights(true);
    results_->setColumnWidth(0, 300);
    results_->setColumnWidth(1, 70);
    results_->setToolTip(tr("Double-click: a reference decompiles the function it's in; a string lists the code using it"));
    resultsLayout->addWidget(resultsLabel_);
    resultsLayout->addWidget(results_, 1);
    resultsBox->hide();
    right->addWidget(resultsBox);
    right->setStretchFactor(0, 3);
    right->setStretchFactor(1, 1);
    splitter->addWidget(right);
    splitter->setStretchFactor(1, 3);
    layout->addWidget(splitter, 1);

    auto run = [this] {
        QString error;
        if (!decompileText(targetEdit_->text(), &error)) QMessageBox::warning(this, tr("Couldn't decompile"), error);
    };
    connect(decompileButton_, &QPushButton::clicked, this, run);
    connect(targetEdit_, &QLineEdit::returnPressed, this, run);
    connect(openButton_, &QPushButton::clicked, this, &DecompilePanel::chooseFile);
    connect(close, &QPushButton::clicked, this, &DecompilePanel::closeFile);
    connect(copy, &QPushButton::clicked, this, [this] { QApplication::clipboard()->setText(view_->toPlainText()); });
    connect(filterEdit_, &QLineEdit::textChanged, this, &DecompilePanel::fillFunctions);
    connect(&CSharpNames::instance(), &CSharpNames::changed, this, [this] { forgetGameDecompilers(); });
    connect(&UserTypes::instance(), &UserTypes::changed, this, [] { forgetGameDecompilers(); });
    connect(&FunctionNotes::instance(), &FunctionNotes::changed, this, [this] {
        forgetGameDecompilers();
        if (file_) fillFunctions(filterEdit_->text());
    });
    connect(callers, &QPushButton::clicked, this, [this] {
        QString error;
        if (showCallers(&error) < 0) QMessageBox::warning(this, tr("Callers"), error);
    });
    connect(calls, &QPushButton::clicked, this, [this] {
        QString error;
        if (showCalls(&error) < 0) QMessageBox::warning(this, tr("Calls"), error);
    });
    connect(backButton_, &QPushButton::clicked, this, &DecompilePanel::goBack);
    connect(forwardButton_, &QPushButton::clicked, this, &DecompilePanel::goForward);
    connect(stopButton_, &QPushButton::clicked, this, &DecompilePanel::stopWork);
    connect(searchButton_, &QPushButton::clicked, this, [this] {
        bool ok = false;
        const QString text = QInputDialog::getText(this, tr("Find in code"),
                                                   tr("Text to find in the decompiled C (e.g. a number like 0x9e8, or Sleep):"),
                                                   QLineEdit::Normal, QString(), &ok);
        if (!ok || text.trimmed().isEmpty()) return;
        QString error;
        if (!startSearch(text, filterEdit_->text(), &error)) QMessageBox::warning(this, tr("Find in code"), error);
    });
    connect(exportButton_, &QPushButton::clicked, this, [this] {
        const QString folder = QFileDialog::getExistingDirectory(this, tr("A new or empty folder for the C files"));
        if (folder.isEmpty()) return;
        QString error;
        if (!startExport(folder, filterEdit_->text(), &error)) QMessageBox::warning(this, tr("Export all"), error);
    });
    view_->viewport()->installEventFilter(this);
    connect(strings, &QPushButton::clicked, this, [this] {
        bool ok = false;
        const QString text = QInputDialog::getText(this, tr("Strings"), tr("Text to look for (empty: all strings):"),
                                                   QLineEdit::Normal, QString(), &ok);
        if (!ok) return;
        QString error;
        if (showStrings(text, &error) < 0) QMessageBox::warning(this, tr("Strings"), error);
    });
    connect(rename, &QPushButton::clicked, this, [this] {
        if (!shownStart_) return;
        const auto current = FunctionNotes::instance().find(shownKey());
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Rename"), tr("Name for this function (empty: no name of yours):"),
                                                   QLineEdit::Normal, current ? current->name : QString(), &ok);
        if (!ok) return;
        const QString note = QInputDialog::getMultiLineText(this, tr("Note"), tr("A note about it (optional):"),
                                                            current ? current->note : QString(), &ok);
        if (!ok) return;
        QString error;
        renameShown(name, note, &error);
    });
    connect(results_, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* item) {
        QString error;
        if (!openResult(results_->indexOfTopLevelItem(item), &error) && !error.isEmpty()) {
            QMessageBox::warning(this, tr("Couldn't open it"), error);
        }
    });
    connect(functions_, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* item) {
        QString error;
        if (!decompileInFile(item->data(0, Qt::UserRole).toULongLong(), &error)) {
            QMessageBox::warning(this, tr("Couldn't decompile"), error);
        }
    });
}

DecompilePanel::~DecompilePanel() {
    stopWork();  // a search or export still running stops (it keeps its own hold on the file)
}

void DecompilePanel::setProcess(mmod::Process* process, const mmod::ModuleMap& modules) {
    if (process_ && process_ != process) forgetGameDecompiler(process_->pid());
    process_ = process;
    modules_ = modules;
}

QString DecompilePanel::code() const {
    return view_->toPlainText();
}

void DecompilePanel::show(const Decompiled& d, const QString& where) {
    endCSharp();
    shownStart_ = d.start;
    shownInFile_ = false;
    whatLabel_->setText(where);
    view_->setPlainText(d.ok ? d.code : tr("// Couldn't decompile: %1").arg(d.error));
}

bool DecompilePanel::decompileAt(mmod::Address address, QString* error, const QString& csharpMethod) {
    if (!process_) {
        if (error) *error = tr("Attach to a game first, or open a file.");
        return false;
    }
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const Decompiled d = decompileInGame(*process_, modules_, address, csharpMethod.toStdString());
    QApplication::restoreOverrideCursor();
    const QString where = d.start != address ? tr("%1, the function starting at %2 (containing %3)")
                                                   .arg(d.name.isEmpty() ? tr("The game's code") : d.name,
                                                        addressWhere(d.start, modules_), addressWhere(address, modules_))
                                             : (d.name.isEmpty() || addressWhere(d.start, modules_).remove(QStringLiteral("0x")) == d.name
                                                    ? tr("The function at %1").arg(addressWhere(d.start, modules_))
                                                    : tr("%1 at %2").arg(d.name, addressWhere(d.start, modules_)));
    show(d, where);
    if (d.ok) remember(false, d.start);
    targetEdit_->setText(addressWhere(d.start, modules_));
    if (!d.ok && error) *error = d.error;
    emit logMessage(d.ok ? tr("Decompiled %1.").arg(addressWhere(d.start, modules_))
                         : tr("Couldn't decompile %1: %2").arg(addressWhere(address, modules_), d.error));
    return d.ok;
}

bool DecompilePanel::decompileText(const QString& text, QString* error) {
    const QString t = text.trimmed();
    if (t.isEmpty()) {
        if (error) *error = tr("Type an address, Module.exe+offset or mono:Class:Method.");
        return false;
    }
    if (file_ && (!process_ || !t.contains('+'))) {
        bool ok = false;
        const auto at = t.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive) ? t.mid(2).toULongLong(&ok, 16) : t.toULongLong(&ok, 16);
        const bool inFile = ok && file_->contains(at);
        if (inFile || (ok && !process_)) return decompileInFile(at, error);
    }
    QString why;
    const auto at = resolveTargetText(t, process_, modules_, nullptr, &why);
    if (!at) {
        if (error) *error = why;
        return false;
    }
    return decompileAt(*at, error, mmod::mono::is_method_path(t.toStdString()) ? t : QString());
}

void DecompilePanel::chooseFile() {
    const QString path = QFileDialog::getOpenFileName(this, tr("Open a program or DLL"), QString(),
                                                      tr("Programs and DLLs (*.exe *.dll);;All files (*)"));
    if (path.isEmpty()) return;
    QString error;
    if (!openFile(path, &error)) QMessageBox::warning(this, tr("Couldn't open it"), error);
}

bool DecompilePanel::openFile(const QString& path, QString* error) {
    QApplication::setOverrideCursor(Qt::WaitCursor);
    whatLabel_->setText(tr("Going through %1: finding its functions and the calls between them…").arg(QFileInfo(path).fileName()));
    whatLabel_->repaint();
    QString why;
    auto file = ProgramFile::open(path, &why);
    QApplication::restoreOverrideCursor();
    if (!file) {
        if (error) *error = why;
        whatLabel_->clear();
        return false;
    }
    file_ = std::move(file);
    fileSide_->show();
    fillFunctions(filterEdit_->text());
    whatLabel_->setText(tr("%1 (from disk, %2): %n function(s) found, %3 export(s), %4 import(s). Double-click a function "
                           "to decompile it.",
                           nullptr, static_cast<int>(file_->map().functions().size()))
                            .arg(file_->fileName(), file_->image().is_64bit() ? tr("64-bit") : tr("32-bit"))
                            .arg(file_->image().exports().size())
                            .arg(file_->image().imports().size()));
    emit logMessage(tr("Opened %1 from disk: %n function(s).", nullptr, static_cast<int>(file_->map().functions().size())).arg(path));
    return true;
}

void DecompilePanel::closeFile() {
    file_.reset();
    functions_->clear();
    fileSide_->hide();
    // What was shown came from the file: nothing of it applies any more.
    if (shownInFile_) {
        shownStart_ = 0;
        shownInFile_ = false;
        view_->clear();
    }
    results_->clear();
    results_->parentWidget()->hide();
    whatLabel_->setText(tr("Decompile a function of the attached game (right-click code in the Memory tab), or open a "
                           "file from disk."));
}

void DecompilePanel::fillFunctions(const QString& filter) {
    functions_->clear();
    if (!file_) return;
    QList<QTreeWidgetItem*> items;
    for (const auto& f : file_->map().functions()) {
        if (items.size() >= kMaxListed) break;
        QString name = file_->name(f.start);
        if (f.found == mmod::FoundBy::Entry && name.startsWith(QStringLiteral("FUN_"))) name = tr("(entry point)");
        if (!filter.isEmpty() && !name.contains(filter, Qt::CaseInsensitive) &&
            !formatAddress(f.start).contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        const auto callers = file_->map().callers(f.start).size();
        auto* item = new QTreeWidgetItem({name,
                                          formatAddress(f.start), QString::number(callers)});
        item->setData(0, Qt::UserRole, static_cast<qulonglong>(f.start));
        item->setData(2, Qt::DisplayRole, static_cast<qulonglong>(callers));
        item->setToolTip(0, tr("Found by its %1; %n instruction(s)", nullptr, static_cast<int>(f.instructions))
                                .arg(QString::fromUtf8(mmod::to_string(f.found).data())));
        items << item;
    }
    functions_->addTopLevelItems(items);
}

bool DecompilePanel::decompileInFile(mmod::Address address, QString* error) {
    if (!file_) {
        if (error) *error = tr("Open a file first.");
        return false;
    }
    QApplication::setOverrideCursor(Qt::WaitCursor);
    Decompiled d = file_->decompile(address);
    QApplication::restoreOverrideCursor();
    if (!file_->contains(address)) {
        if (error) *error = d.error;
        return false;
    }
    if (const auto* f = file_->map().at(d.start); f && d.ok) d.code = file_->describe(*f, 12) + "\n" + d.code;
    show(d, tr("%1 in %2 (from disk) at %3 (+%4)")
                .arg(d.name, file_->fileName(), formatAddress(d.start), hex(d.start - file_->base())));
    shownInFile_ = true;
    if (d.ok) remember(true, d.start);
    targetEdit_->setText(formatAddress(d.start));
    if (!d.ok && error) *error = d.error;
    return d.ok;
}

void DecompilePanel::showResults(const QString& title, const std::vector<mmod::CodeReference>& refs, bool inFile) {
    results_->clear();
    for (const auto& r : refs) {
        const QString where = inFile ? formatAddress(r.from) : addressWhere(r.from, modules_);
        auto* item = new QTreeWidgetItem(results_, {where, QString::fromUtf8(mmod::to_string(r.kind).data()),
                                                    QString::fromStdString(r.text)});
        item->setData(0, Qt::UserRole, static_cast<qulonglong>(r.from));
        item->setData(0, Qt::UserRole + 1, QStringLiteral("ref"));
        item->setData(0, Qt::UserRole + 2, inFile);
    }
    resultsLabel_->setText(title);
    results_->parentWidget()->show();
}

int DecompilePanel::showCallers(QString* error) {
    if (!shownStart_) {
        if (error) *error = tr("Decompile a function first.");
        return -1;
    }
    return showReferences(shownStart_, error);
}

int DecompilePanel::showReferences(mmod::Address address, QString* error) {
    return showReferencesIn(address, shownInFile_ && file_, error);
}

int DecompilePanel::showReferencesIn(mmod::Address address, bool inFile, QString* error) {
    std::vector<mmod::CodeReference> refs;
    QString where;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    if (inFile && file_) {
        refs = mmod::find_references(file_->reader(), mmod::code_ranges(file_->image(), file_->base()), address, 1000);
        where = file_->fileName();
    } else if (process_) {
        QString why;
        refs = findReferencesInGame(*process_, modules_, address, {}, 1000, &where, &why);
        if (!why.isEmpty()) {
            QApplication::restoreOverrideCursor();
            if (error) *error = why;
            return -1;
        }
    } else {
        QApplication::restoreOverrideCursor();
        if (error) *error = tr("Attach to a game or open a file first.");
        return -1;
    }
    QApplication::restoreOverrideCursor();
    const QString target = inFile ? formatAddress(address) : addressWhere(address, modules_);
    showResults(refs.empty() ? tr("Nothing in %1 refers to %2.").arg(where, target)
                             : tr("%n place(s) in %1 refer to %2:", nullptr, static_cast<int>(refs.size())).arg(where, target),
                refs, inFile);
    return static_cast<int>(refs.size());
}

int DecompilePanel::showStrings(const QString& text, QString* error) {
    std::vector<mmod::FoundString> found;
    QString where;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const bool inFile = file_ && (shownInFile_ || !process_);
    if (inFile) {
        found = mmod::find_strings(file_->reader(), mmod::data_ranges(file_->image(), file_->base()), 4,
                                   text.toStdString(), 5000);
        where = file_->fileName();
    } else if (process_) {
        QString module;
        if (shownStart_) {
            if (const auto* m = modules_.find(shownStart_)) module = QString::fromStdWString(m->name);
        }
        QString why;
        found = findStringsInGame(*process_, modules_, module, text, 5000, &where, &why);
        if (!why.isEmpty()) {
            QApplication::restoreOverrideCursor();
            if (error) *error = why;
            return -1;
        }
    } else {
        QApplication::restoreOverrideCursor();
        if (error) *error = tr("Attach to a game or open a file first.");
        return -1;
    }
    QApplication::restoreOverrideCursor();
    results_->clear();
    for (const auto& s : found) {
        const QString at = inFile ? formatAddress(s.address) : addressWhere(s.address, modules_);
        auto* item = new QTreeWidgetItem(results_, {at, s.wide ? tr("text16") : tr("text"), QString::fromStdString(s.text)});
        item->setData(0, Qt::UserRole, static_cast<qulonglong>(s.address));
        item->setData(0, Qt::UserRole + 1, QStringLiteral("string"));
        item->setData(0, Qt::UserRole + 2, inFile);
    }
    resultsLabel_->setText(tr("%n string(s) in %1%2. Double-click one for the code that uses it.", nullptr,
                              static_cast<int>(found.size()))
                               .arg(where, text.isEmpty() ? QString() : tr(" containing '%1'").arg(text)));
    results_->parentWidget()->show();
    return static_cast<int>(found.size());
}

bool DecompilePanel::openResult(int row, QString* error) {
    auto* item = results_->topLevelItem(row);
    if (!item) {
        if (error) *error = tr("No such result.");
        return false;
    }
    const mmod::Address at = item->data(0, Qt::UserRole).toULongLong();
    const bool inFile = item->data(0, Qt::UserRole + 2).toBool();
    if (inFile && !file_) {
        if (error) *error = tr("That result is from a file that's been closed.");
        return false;
    }
    const QString kind = item->data(0, Qt::UserRole + 1).toString();
    if (kind == QLatin1String("string")) return showReferencesIn(at, inFile, error) >= 0;
    if (kind == QLatin1String("import")) {
        if (error) *error = tr("%1 is an import: its code is in another DLL.").arg(item->text(0));
        return false;
    }
    return inFile ? decompileInFile(at, error) : decompileAt(at, error);
}

QString DecompilePanel::shownKey() const {
    if (shownInFile_ && file_) {
        return file_->key(shownStart_);
    }
    return process_ ? FunctionNotes::keyFor(*process_, modules_, shownStart_) : QString();
}

bool DecompilePanel::renameShown(const QString& name, const QString& note, QString* error) {
    if (!shownStart_ || shownKey().isEmpty()) {
        if (error) *error = tr("Decompile a function first.");
        return false;
    }
    FunctionNotes::instance().set(shownKey(), {name, note});
    emit logMessage(name.trimmed().isEmpty() ? tr("Removed your name for %1.").arg(shownKey())
                                             : tr("Named %1 \"%2\".").arg(shownKey(), name.trimmed()));
    // Show it with the new name.
    if (shownInFile_) return decompileInFile(shownStart_, error);
    return decompileAt(shownStart_, error);
}

void DecompilePanel::showText(const QString& title, const QString& text) {
    endCSharp();
    shownStart_ = 0;
    shownInFile_ = false;
    whatLabel_->setText(title);
    view_->setPlainText(text.trimmed());
}

void DecompilePanel::showCSharp(const QString& title, const QString& text, const QString& className, const QString& method) {
    showText(title, text);
    csharpClass_ = className;
    csharpMethod_ = method;
    csharpShown_ = QString(text).replace(QStringLiteral("\r\n"), QStringLiteral("\n")).trimmed();
    csharpStatus_->clear();
    csharpBar_->show();
}

void DecompilePanel::setCSharpStatus(const QString& text, bool problem, bool edited) {
    csharpStatus_->setText(text);
    csharpStatus_->setStyleSheet(problem ? QStringLiteral("color: #e06c75;") : QString());
    csharpRevoke_->setEnabled(edited);
    if (!problem) csharpApply_->setEnabled(false);
}

// Anything else shown: the code is read-only again.
void DecompilePanel::endCSharp() {
    if (!csharpBar_) return;
    csharpBar_->hide();
    csharpClass_.clear();
    csharpMethod_.clear();
    csharpShown_.clear();
    const QSignalBlocker block(csharpEdit_);
    csharpEdit_->setChecked(false);
    csharpApply_->setEnabled(false);
    csharpSaveMod_->setEnabled(false);
    csharpRevoke_->setEnabled(false);
    view_->setReadOnly(true);
}

// ---- Navigation -------------------------------------------------------------------------------

void DecompilePanel::remember(bool inFile, mmod::Address at) {
    if (navigating_) return;
    if (historyAt_ >= 0 && history_[historyAt_].inFile == inFile && history_[historyAt_].at == at) return;
    history_.resize(static_cast<std::size_t>(historyAt_ + 1));
    history_.push_back({inFile, at});
    if (history_.size() > 200) history_.erase(history_.begin());
    historyAt_ = static_cast<int>(history_.size()) - 1;
    updateHistoryButtons();
}

void DecompilePanel::updateHistoryButtons() {
    backButton_->setEnabled(canGoBack());
    forwardButton_->setEnabled(canGoForward());
}

bool DecompilePanel::goBack() {
    if (!canGoBack()) return false;
    const Place p = history_[--historyAt_];
    navigating_ = true;
    const bool ok = p.inFile ? decompileInFile(p.at) : decompileAt(p.at);
    navigating_ = false;
    updateHistoryButtons();
    return ok;
}

bool DecompilePanel::goForward() {
    if (!canGoForward()) return false;
    const Place p = history_[++historyAt_];
    navigating_ = true;
    const bool ok = p.inFile ? decompileInFile(p.at) : decompileAt(p.at);
    navigating_ = false;
    updateHistoryButtons();
    return ok;
}

bool DecompilePanel::openName(const QString& word, QString* error) {
    const QString w = word.trimmed();
    const bool inFile = shownInFile_ && file_;
    auto fail = [&] {
        if (error) *error = tr("'%1' isn't the name of a function MMOD knows.").arg(w);
        return false;
    };
    if (w.isEmpty()) return fail();
    auto go = [&](mmod::Address at) { return inFile ? decompileInFile(at, error) : decompileAt(at, error); };
    // FUN_140001000 / func_0x140001000: Ghidra's names for functions by address.
    static const QRegularExpression byAddress(QStringLiteral(R"(^(?:FUN_|func_0x|thunk_FUN_)([0-9A-Fa-f]{4,16})$)"));
    if (const auto m = byAddress.match(w); m.hasMatch()) return go(m.captured(1).toULongLong(nullptr, 16));
    if (inFile) {
        for (const auto& f : file_->map().functions()) {
            if (file_->name(f.start) == w) return go(f.start);
        }
        return fail();
    }
    if (!process_) return fail();
    // Game_exe_1A2B0: a module's name and an offset, as calls in the game are named.
    for (const auto& m : modules_.modules()) {
        QString id = QString::fromStdWString(m.name);
        id.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_]")), QStringLiteral("_"));
        if (w.startsWith(id + '_', Qt::CaseInsensitive)) {
            bool ok = false;
            const auto offset = w.mid(id.size() + 1).toULongLong(&ok, 16);
            if (ok && offset < m.size) return go(m.base + offset);
        }
    }
    // A name you gave a function.
    for (const auto& v : FunctionNotes::instance().toJson()) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("name")).toString() != w) continue;
        QString why;
        if (const auto at = resolveTargetText(o.value(QStringLiteral("function")).toString(), process_, modules_, nullptr, &why)) {
            return go(*at);
        }
    }
    return fail();
}

bool DecompilePanel::eventFilter(QObject* watched, QEvent* event) {
    if (watched == view_->viewport() && event->type() == QEvent::MouseButtonDblClick) {
        const auto* mouse = static_cast<QMouseEvent*>(event);
        QTextCursor cursor = view_->cursorForPosition(mouse->position().toPoint());
        cursor.select(QTextCursor::WordUnderCursor);
        const QString word = cursor.selectedText();
        QString ignored;
        if (!word.isEmpty() && (shownStart_ || shownInFile_) && openName(word, &ignored)) return true;
    }
    return QWidget::eventFilter(watched, event);
}

int DecompilePanel::showCalls(QString* error) {
    if (!shownStart_) {
        if (error) *error = tr("Decompile a function first.");
        return -1;
    }
    results_->clear();
    int count = 0;
    auto add = [&](const QString& where, const QString& kind, const QString& text, mmod::Address at, bool inFile) {
        auto* item = new QTreeWidgetItem(results_, {where, kind, text});
        item->setData(0, Qt::UserRole, static_cast<qulonglong>(at));
        item->setData(0, Qt::UserRole + 1, kind == tr("import") ? QStringLiteral("import") : QStringLiteral("call"));
        item->setData(0, Qt::UserRole + 2, inFile);
        ++count;
    };
    QString name;
    if (shownInFile_ && file_) {
        const auto* f = file_->map().at(shownStart_);
        name = file_->name(shownStart_);
        if (f) {
            for (const mmod::Address c : f->calls) add(file_->name(c), tr("call"), formatAddress(c), c, true);
            for (const mmod::Address s : f->slot_calls) {
                const QString n = file_->slotName(s);
                add(n.isEmpty() ? formatAddress(s) : n, tr("import"), tr("through the pointer at %1").arg(formatAddress(s)), s, true);
            }
        }
    } else if (process_) {
        // The game's code: what the function's instructions call (to the end of the function, as
        // its module's function table says, or its first return).
        name = addressWhere(shownStart_, modules_);
        const auto bounds = mmod::function_bounds(*process_, modules_, shownStart_);
        std::set<mmod::Address> seen;
        mmod::Address at = shownStart_;
        for (int n = 0; n < 20000; ) {
            const auto code = mmod::disassemble(*process_, at, 64);
            if (code.empty()) break;
            bool done = false;
            for (const auto& i : code) {
                ++n;
                if (bounds && i.address >= bounds->second) {
                    done = true;
                    break;
                }
                if (i.is_call && seen.insert(i.target.value_or(i.memory_target.value_or(0))).second) {
                    if (i.target) {
                        add(addressWhere(*i.target, modules_), tr("call"), QString::fromStdString(i.text), *i.target, false);
                    } else if (i.memory_target) {
                        const std::string symbol = mmod::module_symbol(*process_, modules_, *i.memory_target);
                        add(symbol.empty() ? QString::fromStdString(i.text) : QString::fromStdString(symbol), tr("import"),
                            QString::fromStdString(i.text), *i.memory_target, false);
                    }
                }
                at = i.address + i.length;
                if (!bounds && i.is_return) {
                    done = true;
                    break;
                }
            }
            if (done) break;
        }
    } else {
        if (error) *error = tr("Attach to a game or open a file first.");
        return -1;
    }
    resultsLabel_->setText(count ? tr("%1 calls %n function(s). Double-click one to go to it.", nullptr, count).arg(name)
                                 : tr("%1 calls nothing directly.").arg(name));
    results_->parentWidget()->show();
    return count;
}

// ---- Searching and exporting the open file (in the background) ------------------------------

void DecompilePanel::setBusy(bool busy, const QString& text) {
    busy_ = busy;
    stopButton_->setVisible(busy);
    searchButton_->setEnabled(!busy);
    exportButton_->setEnabled(!busy);
    openButton_->setEnabled(!busy);
    if (!text.isEmpty()) whatLabel_->setText(text);
}

void DecompilePanel::stopWork() {
    if (stop_) *stop_ = true;
}

bool DecompilePanel::startSearch(const QString& text, const QString& filter, QString* error) {
    if (!file_) {
        if (error) *error = tr("Open a file first.");
        return false;
    }
    if (busy_) {
        if (error) *error = tr("Wait for the search or export running now (or stop it).");
        return false;
    }
    stop_ = std::make_shared<std::atomic<bool>>(false);
    setBusy(true, tr("Searching the decompiled code of %1 for '%2'…").arg(file_->fileName(), text));
    QPointer<DecompilePanel> self(this);
    auto file = file_;
    auto stop = stop_;
    auto progress = [self](std::size_t done, std::size_t total) {
        QMetaObject::invokeMethod(qApp, [self, done, total] {
            if (self && self->busy_) self->whatLabel_->setText(tr("Searching: %1 of %2 functions…").arg(done).arg(total));
        });
    };
    auto skipped = std::make_shared<std::vector<mmod::Address>>();
    auto* watcher = new QFutureWatcher<std::vector<ProgramFile::Match>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, file, text, stop, skipped] {
        const auto matches = watcher->result();
        watcher->deleteLater();
        setBusy(false);
        results_->clear();
        for (const auto& m : matches) {
            auto* item = new QTreeWidgetItem(results_, {file->name(m.start), tr("line %1").arg(m.line), m.text});
            item->setData(0, Qt::UserRole, static_cast<qulonglong>(m.start));
            item->setData(0, Qt::UserRole + 1, QStringLiteral("code"));
            item->setData(0, Qt::UserRole + 2, true);
        }
        const QString found = tr("%n line(s) of decompiled code contain '%1'%2. Double-click one to open its function.", nullptr,
                                 static_cast<int>(matches.size()))
                                  .arg(text, *stop ? tr(" (stopped before the end)") : QString()) +
                              (skipped->empty() ? QString()
                                                : tr(" %n very big function(s) weren't searched (one can take minutes to "
                                                     "decompile): decompile one on its own and it's searched from then on.",
                                                     nullptr, static_cast<int>(skipped->size())));
        resultsLabel_->setText(found);
        whatLabel_->setText(found);
        results_->parentWidget()->show();
    });
    watcher->setFuture(QtConcurrent::run([file, text, filter, stop, progress, skipped] {
        return file->search(text, filter, 2000, stop.get(), progress, skipped.get());
    }));
    return true;
}

bool DecompilePanel::startExport(const QString& folder, const QString& filter, QString* error) {
    if (!file_) {
        if (error) *error = tr("Open a file first.");
        return false;
    }
    if (busy_) {
        if (error) *error = tr("Wait for the search or export running now (or stop it).");
        return false;
    }
    const QDir out(QFileInfo(folder).absoluteFilePath());
    if (out.exists() && !out.isEmpty()) {
        if (error) *error = tr("%1 already has files in it; choose a new or empty folder.").arg(QDir::toNativeSeparators(out.path()));
        return false;
    }
    stop_ = std::make_shared<std::atomic<bool>>(false);
    setBusy(true, tr("Writing the functions of %1 as C…").arg(file_->fileName()));
    QPointer<DecompilePanel> self(this);
    auto file = file_;
    auto stop = stop_;
    auto progress = [self](std::size_t done, std::size_t total) {
        QMetaObject::invokeMethod(qApp, [self, done, total] {
            if (self && self->busy_) self->whatLabel_->setText(tr("Writing C: %1 of %2 functions…").arg(done).arg(total));
        });
    };
    auto* watcher = new QFutureWatcher<ProgramFile::ExportSummary>(this);
    const QString path = out.path();
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, path] {
        const auto summary = watcher->result();
        watcher->deleteLater();
        setBusy(false);
        const QString text = summary.ok ? summary.text() + tr(" In %1.").arg(QDir::toNativeSeparators(path)) : summary.error;
        whatLabel_->setText(text);
        emit logMessage(text);
    });
    watcher->setFuture(QtConcurrent::run([file, path, filter, stop, progress] {
        return file->exportTo(path, filter, stop.get(), progress);
    }));
    return true;
}

// ---- Your types and signatures ------------------------------------------------------------------

QString DecompilePanel::shownSignature() const {
    if (const auto s = UserTypes::instance().signature(shownKey())) return *s;
    // The function's first line as decompiled ("void FUN_140001000(longlong param_1)").
    for (const QString& line : code().split('\n')) {
        const QString t = line.trimmed();
        if (t.startsWith('{')) break;
        if (t.isEmpty() || t.startsWith(QStringLiteral("//")) || t.startsWith(QStringLiteral("/*")) || t.startsWith('*')) continue;
        if (t.contains('(')) return t;
    }
    return {};
}

bool DecompilePanel::setShownSignature(const QString& prototype, QString* error) {
    const QString key = shownKey();
    if (!shownStart_ || key.isEmpty()) {
        if (error) *error = tr("Decompile a function first.");
        return false;
    }
    const QString p = prototype.trimmed();
    const bool x86 = shownInFile_ && file_ ? !file_->image().is_64bit() : (process_ && process_->pointer_size() == 4);
    if (!p.isEmpty()) {
        QApplication::setOverrideCursor(Qt::WaitCursor);
        const QString problem = UserTypes::checkSignature(p, UserTypes::instance().text(), x86);
        QApplication::restoreOverrideCursor();
        if (!problem.isEmpty()) {
            if (error) *error = tr("That doesn't read as a C function: %1").arg(problem);
            return false;
        }
    }
    UserTypes::instance().setSignature(key, p);
    // Its name too, if you haven't named it.
    static const QRegularExpression named(QStringLiteral(R"(([A-Za-z_]\w*)\s*\()"));
    if (const auto m = named.match(p); m.hasMatch() && !m.captured(1).startsWith(QStringLiteral("FUN_")) &&
                                       !FunctionNotes::instance().find(key)) {
        FunctionNotes::instance().set(key, {m.captured(1), {}});
    }
    emit logMessage(p.isEmpty() ? tr("Removed your signature for %1.").arg(key) : tr("%1: %2").arg(key, p));
    return shownInFile_ ? decompileInFile(shownStart_, error) : decompileAt(shownStart_, error);
}

bool DecompilePanel::setTypes(const QString& c, QString* error) {
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const QString problem = UserTypes::check(c, {}, shownInFile_ && file_ ? !file_->image().is_64bit()
                                                                          : (process_ && process_->pointer_size() == 4));
    QApplication::restoreOverrideCursor();
    if (!problem.isEmpty()) {
        if (error) *error = problem;
        return false;
    }
    UserTypes::instance().setText(c);
    emit logMessage(tr("Your types: %1.").arg(UserTypes::instance().names().join(QStringLiteral(", "))));
    if (!shownStart_) return true;
    return shownInFile_ ? decompileInFile(shownStart_, error) : decompileAt(shownStart_, error);
}

void DecompilePanel::editTypes() {
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("typesDialog"));
    dialog.setWindowTitle(tr("Your types"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* help = new QLabel(tr("Structs, unions, enums and typedefs in C, for the decompiler. A field with a comment "
                               "giving its offset (<code>int health; // 0x9E8</code>) is put there, so list just the fields "
                               "you know. Then give a function a signature that uses them (<b>Signature…</b>) and its "
                               "code reads <code>player-&gt;health</code>. Saved with the project."),
                            &dialog);
    help->setWordWrap(true);
    auto* edit = new QPlainTextEdit(&dialog);
    edit->setObjectName(QStringLiteral("typesEdit"));
    edit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    edit->setLineWrapMode(QPlainTextEdit::NoWrap);
    edit->setPlaceholderText(QStringLiteral("struct Player {\n    int health;      // 0x9E8\n    float speed;     // 0x9F0\n};\n\n"
                                            "enum State { Idle, Running, Dead };"));
    edit->setPlainText(UserTypes::instance().text());
    new CHighlighter(edit->document());
    auto* problem = new QLabel(&dialog);
    problem->setObjectName(QStringLiteral("typesProblem"));
    problem->setWordWrap(true);
    problem->setStyleSheet(QStringLiteral("color: #c0392b;"));
    problem->hide();
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(help);
    layout->addWidget(edit, 1);
    layout->addWidget(problem);
    layout->addWidget(buttons);
    dialog.resize(720, 520);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        QString error;
        if (setTypes(edit->toPlainText(), &error)) {
            dialog.accept();
        } else {
            problem->setText(tr("Not saved: %1").arg(error));
            problem->show();
        }
    });
    dialog.exec();
}

}  // namespace mmod::app
