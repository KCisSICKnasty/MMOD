#include "unity_panel.hpp"
#include "unity_scene_view.hpp"

#include "csharp_names.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSplitter>
#include <QTabWidget>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <cstring>
#include <stdexcept>

#include <mmod/core/value.hpp>

#include "format.hpp"
#include "mono_link.hpp"

namespace mmod::app {
namespace {

enum Column { NameColumn, ValueColumn, TypeColumn, OffsetColumn };
// On items with an obfuscated name: its stand-in (what Rename… is offered for).
constexpr int kRenameRole = Qt::UserRole + 7;
constexpr int kMaxElements = 100;
constexpr int kMaxObjects = 200;
const char* kAllAssemblies = "All assemblies";

QString hexText(std::uint64_t v) {
    return QStringLiteral("%1").arg(v, 0, 16).toUpper();
}

// For names MMOD replaced with a stand-in: what the game itself calls it.
QString rawNameTip(const std::string& raw) {
    return QCoreApplication::translate("UnityPanel",
                                       "The game's own name is obfuscated: %1\nMMOD shows a stand-in that stays the same, "
                                       "and accepts either.")
        .arg(QString::fromStdString(raw));
}

}  // namespace

UnityPanel::UnityPanel(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);

    auto* top = new QHBoxLayout;
    statusLabel_ = new QLabel(tr("Attach to a Unity game to browse its C# classes."));
    statusLabel_->setObjectName(QStringLiteral("unityStatusLabel"));
    statusLabel_->setWordWrap(true);
    connectButton_ = new QPushButton(tr("Connect"));
    connectButton_->setObjectName(QStringLiteral("unityConnectButton"));
    connectButton_->setToolTip(tr("Loads MMOD's helper into the game so it can ask the game's C# runtime (Mono) about "
                                  "its classes. Not done where anti-cheat runs."));
    top->addWidget(statusLabel_, 1);
    top->addWidget(connectButton_);
    layout->addLayout(top);

    auto* splitter = new QSplitter(Qt::Horizontal, this);
    auto* left = new QWidget(splitter);
    auto* leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    assemblyBox_ = new QComboBox(left);
    assemblyBox_->setObjectName(QStringLiteral("unityAssemblyBox"));
    assemblyBox_->setToolTip(tr("Which assembly to list classes from. Assembly-CSharp is the game's own code."));
    searchEdit_ = new QLineEdit(left);
    searchEdit_->setObjectName(QStringLiteral("unitySearchEdit"));
    searchEdit_->setPlaceholderText(tr("Find classes, e.g. Health"));
    searchEdit_->setClearButtonEnabled(true);
    classList_ = new QTreeWidget(left);
    classList_->setObjectName(QStringLiteral("unityClassList"));
    classList_->setHeaderLabels({tr("Class"), tr("Assembly")});
    classList_->setRootIsDecorated(false);
    classList_->setUniformRowHeights(true);
    classList_->setColumnWidth(0, 260);
    leftLayout->addWidget(assemblyBox_);
    leftLayout->addWidget(searchEdit_);
    leftLayout->addWidget(classList_, 1);
    otherAlphabetsBox_ = new QCheckBox(tr("Names in other alphabets are scrambled"), left);
    otherAlphabetsBox_->setObjectName(QStringLiteral("unityOtherAlphabetsBox"));
    otherAlphabetsBox_->setChecked(true);
    otherAlphabetsBox_->setToolTip(tr("On: names with letters outside English (as obfuscators make them) get stand-ins such as "
                                      "Class_SDM0EEAA. Turn it off for a game whose real names are in another language. "
                                      "Saved with the project."));
    leftLayout->addWidget(otherAlphabetsBox_);
    connect(otherAlphabetsBox_, &QCheckBox::toggled, this, [](bool on) { CSharpNames::instance().setOtherAlphabets(on); });

    auto* right = new QWidget(splitter);
    auto* rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    classLabel_ = new QLabel(right);
    classLabel_->setObjectName(QStringLiteral("unityClassLabel"));
    classLabel_->setWordWrap(true);
    classLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    tree_ = new QTreeWidget(right);
    tree_->setObjectName(QStringLiteral("unityTree"));
    tree_->setHeaderLabels({tr("Name"), tr("Value"), tr("Type"), tr("Offset")});
    tree_->setColumnWidth(NameColumn, 280);
    tree_->setColumnWidth(ValueColumn, 220);
    tree_->setColumnWidth(TypeColumn, 260);
    tree_->setAlternatingRowColors(true);
    tree_->setUniformRowHeights(true);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    rightLayout->addWidget(classLabel_);
    rightLayout->addWidget(tree_, 1);
    splitter->addWidget(left);
    splitter->addWidget(right);
    splitter->setStretchFactor(1, 3);
    // Two pages: the C# classes, and the scene's objects.
    pages_ = new QTabWidget(this);
    pages_->setObjectName(QStringLiteral("unityPages"));
    pages_->setDocumentMode(true);
    pages_->addTab(splitter, tr("Classes"));
    sceneView_ = new UnitySceneView(pages_);
    pages_->addTab(sceneView_, tr("Scene"));
    connect(sceneView_, &UnitySceneView::logMessage, this, &UnityPanel::logMessage);
    connect(sceneView_, &UnitySceneView::componentRequested, this, [this](quint64 address) {
        QString error;
        if (!showObject(address, &error)) emit logMessage(tr("Can't show that component: %1").arg(error));
    });
    connect(pages_, &QTabWidget::currentChanged, this, [this](int index) {
        // The first look at the Scene page reads it.
        classBar_->setVisible(pages_->widget(index) != sceneView_);  // the Classes page's buttons
        if (pages_->widget(index) == sceneView_ && client_ && !sceneRead_) {
            sceneRead_ = true;
            sceneView_->refresh();
        }
    });
    layout->addWidget(pages_, 1);

    classBar_ = new QWidget(this);
    auto* bottom = new QHBoxLayout(classBar_);
    bottom->setContentsMargins(0, 0, 0, 0);
    auto* hint = new QLabel(tr("Static fields show their values; Find objects lists the class's objects in the game. "
                               "Expand objects, structs and lists like folders."));
    hint->setForegroundRole(QPalette::PlaceholderText);
    hint->setWordWrap(true);
    findObjectsButton_ = new QPushButton(tr("Find objects"));
    findObjectsButton_->setObjectName(QStringLiteral("unityFindObjectsButton"));
    findObjectsButton_->setToolTip(tr("Lists the objects of this class in the game's memory"));
    addButton_ = new QPushButton(tr("Add to address list"));
    addButton_->setObjectName(QStringLiteral("unityAddButton"));
    bottom->addWidget(hint, 1);
    csharpButton_ = new QPushButton(tr("C# source"), this);
    csharpButton_->setObjectName(QStringLiteral("unityCSharpButton"));
    csharpButton_->setToolTip(tr("The class's C# code (Mono games), from the game's assembly on disk"));
    bottom->addWidget(csharpButton_);
    suggestButton_ = new QPushButton(tr("Suggest names…"), this);
    suggestButton_->setObjectName(QStringLiteral("unitySuggestNamesButton"));
    suggestButton_->setToolTip(tr("Names for this obfuscated class and its fields, guessed from clues in the game"));
    bottom->addWidget(suggestButton_);
    bottom->addWidget(findObjectsButton_);
    bottom->addWidget(addButton_);
    layout->addWidget(classBar_);

    refreshTimer_ = new QTimer(this);
    refreshTimer_->setInterval(500);

    connect(connectButton_, &QPushButton::clicked, this, &UnityPanel::askToConnect);
    connect(searchEdit_, &QLineEdit::returnPressed, this, [this] { searchFor(searchEdit_->text()); });
    connect(searchEdit_, &QLineEdit::textChanged, this, [this](const QString& text) {
        if (text.isEmpty() || text.size() >= 3) searchFor(text);
    });
    connect(assemblyBox_, &QComboBox::currentIndexChanged, this, [this] { searchFor(searchEdit_->text()); });
    connect(classList_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* item) {
        if (item) showClass(item->text(0));
    });
    connect(tree_, &QTreeWidget::itemExpanded, this, &UnityPanel::populate);
    connect(tree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item, int column) {
        if (column == ValueColumn) editValue(item);
    });
    connect(tree_, &QTreeWidget::customContextMenuRequested, this, &UnityPanel::showMenu);
    classList_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(classList_, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint& at) {
        auto* item = classList_->itemAt(at);
        if (!item || !client_ || item->data(0, kRenameRole).toString().isEmpty()) return;
        QMenu menu(this);
        menu.addAction(tr("Rename…"), this, [this, item] { askRename(item->text(0)); });
        menu.exec(classList_->viewport()->mapToGlobal(at));
    });
    connect(tree_, &QTreeWidget::currentItemChanged, this, &UnityPanel::updateControls);
    connect(findObjectsButton_, &QPushButton::clicked, this, &UnityPanel::findObjects);
    connect(csharpButton_, &QPushButton::clicked, this, [this] {
        if (shown_) emit csharpRequested(QString::fromStdString(shown_->full_name), {});
    });
    connect(addButton_, &QPushButton::clicked, this, &UnityPanel::addSelectedToList);
    connect(suggestButton_, &QPushButton::clicked, this, &UnityPanel::askSuggestions);
    // Names given anywhere (here, an agent, Lua, a project opened) show here at once.
    connect(&CSharpNames::instance(), &CSharpNames::changed, this, &UnityPanel::renamesChanged);
    connect(refreshTimer_, &QTimer::timeout, this, &UnityPanel::refreshValues);
    updateControls();
}

void UnityPanel::setProcess(mmod::Process* process, const mmod::ModuleMap& modules) {
    process_ = process;
    modules_ = modules;
    client_.reset();
    sceneView_->setClient(nullptr);
    sceneView_->setProcess(process);
    sceneView_->setGameKey(process ? QString::fromStdWString(process->name()) : QString());
    sceneRead_ = false;
    shown_.reset();
    nodes_.clear();
    objectsGroup_ = nullptr;
    tree_->clear();
    classList_->clear();
    assemblyBox_->clear();
    classLabel_->clear();
    refreshTimer_->stop();
    mono_ = process && mmod::mono::supported(modules);
    if (!process) {
        statusLabel_->setText(tr("Attach to a Unity game to browse its C# classes."));
    } else if (mono_) {
        statusLabel_->setText(mmod::mono::present(modules) ? tr("A Unity game (Mono). Connect to browse its C# classes.")
                                                           : tr("A Unity game (IL2CPP). Connect to browse its C# classes."));
        if (auto existing = MonoLink::instance().client(process->pid())) {
            client_ = existing;
            sceneView_->setClient(client_);
            finishConnect();
        }
    } else {
        statusLabel_->setText(tr("Not a Unity game."));
    }
    updateControls();
}

void UnityPanel::askToConnect() {
    if (!process_ || !mono_) return;
    const auto answer = QMessageBox::question(
        this, tr("Connect to the game's C# code"),
        tr("To read the game's C# classes, MMOD loads its small helper into the game (as it does for the speedhack). "
           "It's only loaded into games without anti-cheat, and it's removed when you detach.\n\n"
           "Use this in single-player or solo games only. Connect?"));
    if (answer != QMessageBox::Yes) return;
    QString error;
    if (!connectToGame(&error)) QMessageBox::warning(this, tr("Couldn't connect"), error);
}

bool UnityPanel::connectToGame(QString* error) {
    if (!process_ || !mono_) {
        if (error) *error = tr("This isn't a Unity (Mono) game.");
        return false;
    }
    if (client_ && client_->helper().ping()) return true;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    client_ = MonoLink::instance().connect(*process_, error);
    sceneView_->setClient(client_);
    QApplication::restoreOverrideCursor();
    if (!client_) {
        emit logMessage(tr("Couldn't connect to the game's C# code: %1").arg(error ? *error : QString()));
        return false;
    }
    finishConnect();
    emit logMessage(tr("Connected to the game's C# code (%1).").arg(QString::fromStdString(client_->runtime())));
    emit connected();
    return true;
}

void UnityPanel::finishConnect() {
    std::string why;
    const auto assemblies = client_->assemblies(&why);
    statusLabel_->setText(tr("Connected to the game's C# code (%1, %2 assemblies).")
                              .arg(QString::fromStdString(client_->runtime()))
                              .arg(assemblies ? static_cast<int>(assemblies->size()) : 0));
    {
        const QSignalBlocker block(assemblyBox_);
        assemblyBox_->clear();
        assemblyBox_->addItem(tr(kAllAssemblies));
        if (assemblies) {
            for (const auto& a : *assemblies) assemblyBox_->addItem(QString::fromStdString(a.name));
        }
        const int game = assemblyBox_->findText(QStringLiteral("Assembly-CSharp"));
        assemblyBox_->setCurrentIndex(game >= 0 ? game : 0);
    }
    searchFor(searchEdit_->text());
    refreshTimer_->start();
    updateControls();
}

void UnityPanel::searchFor(const QString& text) {
    if (searchEdit_->text() != text) {
        const QSignalBlocker block(searchEdit_);
        searchEdit_->setText(text);
    }
    classList_->clear();
    if (!client_) return;
    const QString assembly = assemblyBox_->currentIndex() > 0 ? assemblyBox_->currentText() : QString();
    // With no text, all classes of the chosen assembly (the game's own by default).
    if (text.isEmpty() && assembly.isEmpty()) return;
    const auto found = client_->search(text.trimmed().toStdString(), 2000, assembly.toStdString());
    for (const auto& [a, t] : found) {
        auto* item = new QTreeWidgetItem(classList_, {QString::fromStdString(t.full_name), QString::fromStdString(a.name)});
        item->setData(0, Qt::UserRole, static_cast<qulonglong>(a.image));
        item->setData(0, Qt::UserRole + 1, t.token);
        if (mmod::mono::is_obfuscated(t.raw_name)) {
            item->setToolTip(0, rawNameTip(t.raw_full_name));
            item->setData(0, kRenameRole, QString::fromStdString(mmod::mono::stand_in(t.raw_name, mmod::mono::NameKind::Class)));
        } else if (t.raw_full_name != t.full_name) {
            item->setToolTip(0, rawNameTip(t.raw_full_name));
        }
    }
}

bool UnityPanel::showClass(const QString& name, QString* error) {
    if (!client_) {
        if (error) *error = tr("Connect to the game's C# code first.");
        return false;
    }
    QString className = name.trimmed();
    QString fieldName;
    if (mmod::mono::is_path(className.toStdString())) {
        // A path: show the class that holds the last field.
        std::string why;
        const auto target = mmod::mono::resolve_path(*client_, *process_, className.toStdString(), &why);
        if (!target) {
            if (error) *error = QString::fromStdString(why);
            return false;
        }
        className = QString::fromStdString(target->owner);
        fieldName = QString::fromStdString(target->field.name);
    }
    std::string why;
    std::optional<mmod::mono::ClassInfo> klass;
    // From the class list: by image and token (exact even for duplicate names).
    if (auto* item = classList_->currentItem(); item && item->text(0) == className) {
        klass = client_->class_at(item->data(0, Qt::UserRole).toULongLong(), item->data(0, Qt::UserRole + 1).toUInt(), &why);
    }
    if (!klass) klass = client_->find(className.toStdString(), &why);
    if (!klass) {
        if (error) *error = QString::fromStdString(why);
        return false;
    }
    showClassInfo(*klass);
    if (!fieldName.isEmpty()) {
        for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
            if ((*it)->text(NameColumn) == fieldName) {
                tree_->setCurrentItem(*it);
                break;
            }
        }
    }
    return true;
}

void UnityPanel::showClassInfo(const mmod::mono::ClassInfo& klass) {
    shown_ = klass;
    nodes_.clear();
    objectsGroup_ = nullptr;
    tree_->clear();
    QString parents;
    mmod::Address parent = klass.parent;
    for (int depth = 0; parent && depth < 12; ++depth) {
        const auto p = client_->describe(parent);
        if (!p) break;
        parents += QStringLiteral(" : ") + QString::fromStdString(p->full_name);
        parent = p->parent;
    }
    classLabel_->setText(QStringLiteral("<b>%1</b>%2  <span style='color:gray'>(%3%4)</span>")
                             .arg(QString::fromStdString(klass.full_name).toHtmlEscaped(), parents.toHtmlEscaped(),
                                  QString::fromStdString(klass.assembly).toHtmlEscaped(),
                                  klass.value_type ? tr(", struct") : QString()));
    classLabel_->setToolTip(klass.obfuscated() ? rawNameTip(klass.raw_full_name) : QString());

    const auto fields = client_->all_fields(klass);
    auto* statics = new QTreeWidgetItem(tree_, {tr("Static fields")});
    auto* instance = new QTreeWidgetItem(tree_, {tr("Fields")});
    // Paths with stand-ins, not the names shown: saved ones keep working after a rename.
    const QString base = QString::fromStdString(client_->prefix() + klass.key);
    for (const auto& f : fields) {
        if (f.is_static()) {
            auto* item = addField(statics, base + "." + QString::fromStdString(f.key), f, !f.is_const() && !f.is_thread_static());
            if (item && f.key != f.raw_name) {
                item->setData(NameColumn, kRenameRole, QString::fromStdString(klass.full_name + "." + f.key));
                item->setToolTip(NameColumn, rawNameTip(f.raw_name));
            }
        } else {
            auto* item = new QTreeWidgetItem(instance, {QString::fromStdString(f.name), QString(),
                                                        QString::fromStdString(f.type_name),
                                                        QStringLiteral("+0x") + hexText(f.offset)});
            item->setToolTip(ValueColumn, tr("Use Find objects to see the values"));
            if (f.key != f.raw_name) {
                item->setToolTip(NameColumn, rawNameTip(f.raw_name));
                item->setData(NameColumn, kRenameRole, QString::fromStdString(klass.full_name + "." + f.key));
            }
        }
    }
    auto* methods = new QTreeWidgetItem(tree_, {tr("Methods")});
    std::vector<mmod::mono::Method> list = klass.methods;
    for (const auto& m : list) {
        auto* item = new QTreeWidgetItem(methods, {QString::fromStdString(m.name) + "(" + QString::fromStdString(m.signature) + ")",
                                                   m.is_static() ? tr("static") : QString(),
                                                   QString::fromStdString(m.return_type), QString()});
        if (m.key != m.raw_name) {
            item->setToolTip(NameColumn, rawNameTip(m.raw_name));
            item->setData(NameColumn, kRenameRole, QString::fromStdString(klass.full_name + ":" + m.key));
        }
        Node node;
        node.isMethod = true;
        node.method = m;
        nodes_[item] = node;
    }
    objectsGroup_ = new QTreeWidgetItem(tree_, {tr("Objects")});
    objectsGroup_->setToolTip(NameColumn, tr("Find objects lists them"));
    statics->setText(ValueColumn, statics->childCount() ? QString() : tr("(none)"));
    instance->setText(ValueColumn, instance->childCount() ? QString() : tr("(none)"));
    statics->setExpanded(true);
    instance->setExpanded(statics->childCount() == 0);
    methods->setExpanded(false);
    refreshValues();
    updateControls();
}

bool UnityPanel::expandable(const mmod::mono::Field& f) const {
    using namespace mmod::mono;
    if (f.type_code == type_code::String) return false;
    return f.is_reference() || f.type_code == type_code::ValueType;  // (generic structs too)
}

QTreeWidgetItem* UnityPanel::addField(QTreeWidgetItem* parent, const QString& path, const mmod::mono::Field& field,
                                      bool resolve) {
    QString offset = field.is_const() ? tr("const") : field.is_static() ? QStringLiteral("static+0x") + hexText(field.offset)
                                                                         : QStringLiteral("+0x") + hexText(field.offset);
    auto* item = new QTreeWidgetItem(parent, {QString::fromStdString(field.name), QString(),
                                              QString::fromStdString(field.type_name), offset});
    Node node;
    node.isField = true;
    node.path = path;
    node.field = field;
    if (resolve && client_ && process_) {
        std::string why;
        if (const auto target = mmod::mono::resolve_path(*client_, *process_, path.toStdString(), &why)) {
            node.pointer = target->path;
            node.field = target->field;
        } else {
            item->setToolTip(ValueColumn, QString::fromStdString(why));
        }
    }
    if (node.pointer && expandable(node.field)) item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
    item->setToolTip(NameColumn, path);
    nodes_[item] = node;
    return item;
}

void UnityPanel::populate(QTreeWidgetItem* item) {
    auto it = nodes_.find(item);
    if (it == nodes_.end() || it->second.populated || !client_ || !process_) return;
    it->second.populated = true;
    const Node node = it->second;
    using namespace mmod::mono;
    std::optional<ClassInfo> klass;
    QString base = node.path;
    if (node.object) {
        klass = client_->object_class(node.object);
    } else if (node.isField && node.pointer) {
        const mmod::ModuleMap none;
        const auto at = mmod::resolve(*process_, none, *node.pointer);
        if (!at) return;
        const auto& f = node.field;
        const std::string type = f.type_name;
        const bool array = type.ends_with("[]");
        const bool list = !array && type.find("List<") != std::string::npos;
        if (array || list) {
            // Elements: [0], [1], ...
            const auto object = process_->read_pointer(*at);
            if (!object || !*object) return;
            std::int64_t count = 0;
            if (array) {
                count = process_->read<std::int64_t>(*object + 0x18).value_or(0);
            } else if (const auto listClass = client_->object_class(*object)) {
                if (const auto size = client_->field(*listClass, "_size")) count = process_->read<std::int32_t>(*object + size->offset).value_or(0);
            }
            for (std::int64_t i = 0; i < count && i < kMaxElements; ++i) {
                Field element = f;
                element.name = "[" + std::to_string(i) + "]";
                addField(item, node.path + "[" + QString::number(i) + "]", element, true);
            }
            if (count > kMaxElements) new QTreeWidgetItem(item, {tr("(%1 more)").arg(count - kMaxElements)});
            if (count == 0) new QTreeWidgetItem(item, {tr("(empty)")});
            return;
        }
        if (client_->holds_reference(f)) {
            const auto object = process_->read_pointer(*at);
            if (object && *object) klass = client_->object_class(*object);
        }
        if (!klass && f.type_class) klass = client_->describe(f.type_class);
    }
    if (!klass) {
        new QTreeWidgetItem(item, {tr("(nothing there)")});
        return;
    }
    for (const auto& f : client_->all_fields(*klass)) {
        if (f.is_static()) continue;
        addField(item, base + "." + QString::fromStdString(f.key), f, true);
    }
    if (item->childCount() == 0) new QTreeWidgetItem(item, {tr("(no fields)")});
    refreshValues();
}

QString UnityPanel::valueText(const Node& node) const {
    if (!node.pointer || !process_) return {};
    const mmod::ModuleMap none;
    const auto at = mmod::resolve(*process_, none, *node.pointer);
    if (!at) return tr("??");
    using namespace mmod::mono;
    const auto& f = node.field;
    if (f.type_code == type_code::Boolean) {
        const auto v = process_->read<std::uint8_t>(*at);
        return v ? (*v ? QStringLiteral("true") : QStringLiteral("false")) : tr("??");
    }
    if (const auto vt = value_type_of(f)) {
        std::uint8_t bytes[8] = {};
        if (process_->read(*at, bytes, static_cast<std::size_t>(vt->second)) != static_cast<std::size_t>(vt->second)) return tr("??");
        switch (vt->first) {
            case mmod::ValueType::Float: {
                float v = 0;
                std::memcpy(&v, bytes, 4);
                return QString::number(v, 'g', 7);
            }
            case mmod::ValueType::Double: {
                double v = 0;
                std::memcpy(&v, bytes, 8);
                return QString::number(v, 'g', 12);
            }
            default: {
                std::int64_t v = 0;
                std::memcpy(&v, bytes, static_cast<std::size_t>(vt->second));
                if (vt->second == 1) v = static_cast<std::int8_t>(v);
                if (vt->second == 2) v = static_cast<std::int16_t>(v);
                if (vt->second == 4) v = static_cast<std::int32_t>(v);
                const bool isUnsigned = f.type_code == type_code::U1 || f.type_code == type_code::U2 ||
                                        f.type_code == type_code::U4 || f.type_code == type_code::U8;
                if (isUnsigned && vt->second < 8) v &= (std::int64_t{1} << (vt->second * 8)) - 1;
                return QString::number(v);
            }
        }
    }
    if (!client_ || !client_->holds_reference(f)) {
        return f.type_code == type_code::ValueType || f.type_code == type_code::GenericInstance ? QStringLiteral("{…}") : QString();
    }
    {
        const auto object = process_->read_pointer(*at);
        if (!object) return tr("??");
        if (!*object) return QStringLiteral("null");
        if (f.type_code == type_code::String) {
            const auto text = read_string(*process_, *object, 200);
            return text ? QStringLiteral("\"%1\"").arg(QString::fromStdString(*text)) : tr("??");
        }
        return QStringLiteral("→ ") + formatAddress(*object);
    }
    return {};
}

void UnityPanel::refreshValues() {
    for (auto& [item, node] : nodes_) {
        if (!node.isField) continue;
        // Only rows that can be seen (their parents are expanded).
        bool shown = true;
        for (auto* p = item->parent(); p; p = p->parent()) shown = shown && p->isExpanded();
        if (!shown) continue;
        const QString text = valueText(node);
        if (item->text(ValueColumn) != text) item->setText(ValueColumn, text);
    }
}

bool UnityPanel::showObject(mmod::Address object, QString* error) {
    if (!client_ || !process_) {
        if (error) *error = tr("Connect to the game's C# code first.");
        return false;
    }
    std::string why;
    const auto klass = client_->object_class(object, &why);
    if (!klass) {
        if (error) *error = QString::fromStdString(why);
        return false;
    }
    showClassInfo(*klass);
    if (!objectsGroup_) {
        if (error) *error = tr("That object's class can't be shown.");
        return false;
    }
    for (int i = objectsGroup_->childCount() - 1; i >= 0; --i) {
        auto* child = objectsGroup_->child(i);
        QList<QTreeWidgetItem*> stack{child};
        while (!stack.isEmpty()) {
            auto* top = stack.takeLast();
            for (int c = 0; c < top->childCount(); ++c) stack.append(top->child(c));
            nodes_.erase(top);
        }
        delete child;
    }
    auto* item = new QTreeWidgetItem(objectsGroup_, {formatAddress(object), tr("this one"), QString::fromStdString(klass->full_name)});
    item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
    Node node;
    node.object = object;
    node.path = QString::fromStdString(client_->prefix()) + QStringLiteral("object:") + hexText(object);
    item->setToolTip(NameColumn, node.path);
    nodes_[item] = node;
    objectsGroup_->setText(ValueColumn, tr("1 shown"));
    objectsGroup_->setExpanded(true);
    item->setExpanded(true);
    tree_->setCurrentItem(item);
    pages_->setCurrentIndex(0);  // the Classes page
    return true;
}

int UnityPanel::findObjects() {
    if (!client_ || !shown_ || !process_ || !objectsGroup_) return 0;
    // Remove the previous list.
    for (int i = objectsGroup_->childCount() - 1; i >= 0; --i) {
        auto* child = objectsGroup_->child(i);
        QList<QTreeWidgetItem*> stack{child};
        while (!stack.isEmpty()) {
            auto* top = stack.takeLast();
            for (int c = 0; c < top->childCount(); ++c) stack.append(top->child(c));
            nodes_.erase(top);
        }
        delete child;
    }
    if (!shown_->vtable) {
        objectsGroup_->setText(ValueColumn, tr("(the game hasn't made any yet)"));
        return 0;
    }
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const auto fields = client_->all_fields(*shown_);
    const auto objects = mmod::mono::find_instances(*process_, *shown_, kMaxObjects, &fields);
    // Components: the game object each is on (Unity's name for it) tells them apart.
    const bool component = std::any_of(fields.begin(), fields.end(), [](const auto& f) { return f.name == "m_CachedPtr"; });
    const auto onObjects = component ? client_->game_object_names(*process_, objects) : std::vector<std::string>(objects.size());
    QApplication::restoreOverrideCursor();
    for (std::size_t i = 0; i < objects.size(); ++i) {
        const auto object = objects[i];
        const QString on = onObjects[i].empty() ? QString() : tr("on \"%1\"").arg(QString::fromStdString(onObjects[i]));
        auto* item = new QTreeWidgetItem(objectsGroup_, {formatAddress(object), on, QString::fromStdString(shown_->full_name)});
        item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
        Node node;
        node.object = object;
        node.path = QString::fromStdString(client_->prefix()) + QStringLiteral("object:") + hexText(object);
        item->setToolTip(NameColumn, node.path);
        nodes_[item] = node;
    }
    objectsGroup_->setText(ValueColumn, objects.empty() ? tr("(none found)")
                                                        : objects.size() >= kMaxObjects ? tr("%1+ found").arg(objects.size())
                                                                                        : tr("%n found", nullptr, static_cast<int>(objects.size())));
    objectsGroup_->setExpanded(true);
    if (objects.size() == 1) objectsGroup_->child(0)->setExpanded(true);
    emit logMessage(tr("Found %n %1 object(s) in the game.", nullptr, static_cast<int>(objects.size()))
                        .arg(QString::fromStdString(shown_->full_name)));
    return static_cast<int>(objects.size());
}

bool UnityPanel::setValue(QTreeWidgetItem* item, const QString& text, QString* error) {
    const auto it = nodes_.find(item);
    if (it == nodes_.end() || !it->second.isField || !it->second.pointer || !process_) {
        if (error) *error = tr("That isn't a field with a value.");
        return false;
    }
    const auto& node = it->second;
    const auto vt = mmod::mono::value_type_of(node.field);
    if (!vt) {
        if (error) *error = tr("Only numbers and booleans can be changed here.");
        return false;
    }
    const auto at = mmod::resolve(*process_, mmod::ModuleMap(), *node.pointer);
    if (!at) {
        if (error) *error = tr("The field can't be reached right now.");
        return false;
    }
    QString value = text.trimmed();
    if (node.field.type_code == mmod::mono::type_code::Boolean) {
        if (value.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0) value = QStringLiteral("1");
        if (value.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0) value = QStringLiteral("0");
    }
    mmod::ParsedValue parsed;
    try {
        parsed = mmod::parse_value(vt->first, value.toStdString());
    } catch (const std::exception& e) {
        if (error) *error = QString::fromStdString(e.what());
        return false;
    }
    if (static_cast<int>(parsed.bytes.size()) != vt->second) {
        if (error) *error = tr("'%1' isn't a valid value.").arg(text);
        return false;
    }
    if (!process_->write(*at, parsed.bytes.data(), parsed.bytes.size())) {
        if (error) *error = tr("Couldn't write to the game.");
        return false;
    }
    refreshValues();
    return true;
}

void UnityPanel::editValue(QTreeWidgetItem* item) {
    const auto it = nodes_.find(item);
    if (it == nodes_.end() || !it->second.isField || !mmod::mono::value_type_of(it->second.field)) return;
    bool ok = false;
    const QString text = QInputDialog::getText(this, tr("Change value"), tr("New value for %1:").arg(item->text(NameColumn)),
                                               QLineEdit::Normal, item->text(ValueColumn), &ok);
    if (!ok) return;
    QString error;
    if (!setValue(item, text, &error)) QMessageBox::warning(this, tr("Couldn't change it"), error);
}

void UnityPanel::addSelectedToList() {
    auto* item = tree_->currentItem();
    const auto it = item ? nodes_.find(item) : nodes_.end();
    if (it == nodes_.end() || !it->second.isField || !it->second.pointer) return;
    const auto vt = mmod::mono::value_type_of(it->second.field);
    if (!vt) return;
    // Objects found in memory are at fixed addresses: no source to find them by again.
    const std::string path = it->second.path.toStdString();
    const QString source = mmod::mono::is_object_path(path) ? QString() : it->second.path;
    // The saved source uses stand-ins (they never change); the description the names shown now.
    QStringList parts;  // from the field up to where the path starts
    for (auto* i = item; i; i = i->parent()) {
        const auto n = nodes_.find(i);
        if (n == nodes_.end()) {
            if (shown_) parts.prepend(QString::fromStdString(shown_->full_name));
            break;
        }
        if (n->second.object) {
            parts.prepend(QStringLiteral("object:") + hexText(n->second.object));
            break;
        }
        parts.prepend(i->text(NameColumn));
    }
    QString description;
    for (const QString& part : parts) {
        description += description.isEmpty() || part.startsWith('[') ? part : "." + part;
    }
    emit addPath(*it->second.pointer, vt->first, vt->second, description, source);
}

void UnityPanel::showMenu(const QPoint& at) {
    auto* item = tree_->itemAt(at);
    const QString renameTarget = item ? item->data(NameColumn, kRenameRole).toString() : QString();
    QMenu menu(this);
    if (!renameTarget.isEmpty() && client_) {
        menu.addAction(tr("Rename…"), this, [this, renameTarget] { askRename(renameTarget); });
    }
    const auto it = item ? nodes_.find(item) : nodes_.end();
    if (it == nodes_.end()) {
        if (!menu.isEmpty()) menu.exec(tree_->viewport()->mapToGlobal(at));
        return;
    }
    const Node node = it->second;
    if (node.isMethod && shown_) {
        const QString symbol = QStringLiteral("\"%1%2:%3\"").arg(QString::fromStdString(client_->prefix()),
                                                                  QString::fromStdString(shown_->full_name),
                                                                  QString::fromStdString(node.method.name));
        if (client_ && !client_->il2cpp()) {
            menu.addAction(tr("Show its C# source"), this, [this, node] {
                emit csharpRequested(QString::fromStdString(shown_->full_name), QString::fromStdString(node.method.name));
            });
        }
        menu.addAction(tr("Decompile it"), this, [this, node] {
            std::string why;
            if (const auto code = client_->compile(node.method.handle, &why)) {
                emit decompileRequested(*code, QStringLiteral("%1%2:%3").arg(QString::fromStdString(client_->prefix()),
                                                                          QString::fromStdString(shown_->full_name),
                                                                          QString::fromStdString(node.method.name)));
            } else {
                QMessageBox::warning(this, tr("No code"), QString::fromStdString(why));
            }
        });
        menu.addAction(tr("Show its code in Memory"), this, [this, node] {
            std::string why;
            if (const auto code = client_->compile(node.method.handle, &why)) {
                emit browseMemoryRequested(*code);
            } else {
                QMessageBox::warning(this, tr("No code"), QString::fromStdString(why));
            }
        });
        menu.addAction(tr("Copy its Auto Assembler name"), this, [symbol] { QApplication::clipboard()->setText(symbol); });
    } else {
        if (!node.path.isEmpty()) {
            menu.addAction(tr("Copy path"), this, [node] { QApplication::clipboard()->setText(node.path); });
        }
        if (node.isField && node.pointer && mmod::mono::value_type_of(node.field)) {
            menu.addAction(tr("Add to address list"), this, [this, item] {
                tree_->setCurrentItem(item);
                addSelectedToList();
            });
            menu.addAction(tr("Change value…"), this, [this, item] { editValue(item); });
        }
        if (node.isField && node.pointer) {
            menu.addAction(tr("Browse memory here"), this, [this, node] {
                if (const auto at = mmod::resolve(*process_, mmod::ModuleMap(), *node.pointer)) emit browseMemoryRequested(*at);
            });
        }
        if (node.object) {
            menu.addAction(tr("Browse memory here"), this, [this, node] { emit browseMemoryRequested(node.object); });
        }
    }
    if (!menu.isEmpty()) menu.exec(tree_->viewport()->mapToGlobal(at));
}

bool UnityPanel::rename(const QString& target, const QString& name, QString* error) {
    if (!client_) {
        if (error) *error = tr("Connect to the game's C# code first.");
        return false;
    }
    const auto done = CSharpNames::instance().rename(*client_, target, name, error);
    if (!done) return false;
    emit logMessage(*done);  // (what's shown is named again through CSharpNames::changed)
    return true;
}

void UnityPanel::renamesChanged() {
    if (otherAlphabetsBox_->isChecked() != CSharpNames::instance().otherAlphabets()) {
        const QSignalBlocker block(otherAlphabetsBox_);
        otherAlphabetsBox_->setChecked(CSharpNames::instance().otherAlphabets());
    }
    if (!client_) return;
    client_->set_other_alphabets(CSharpNames::instance().otherAlphabets());
    client_->set_renames(CSharpNames::instance().all());
    const auto showing = shown_;
    searchFor(searchEdit_->text());
    if (showing) {
        if (const auto klass = client_->describe(showing->handle)) showClassInfo(*klass);
    }
}

std::vector<mmod::mono::NameSuggestion> UnityPanel::suggestions() {
    if (!client_ || !shown_) return {};
    QApplication::setOverrideCursor(Qt::WaitCursor);
    auto list = mmod::mono::suggest_names(*client_, *shown_, true, process_);
    QApplication::restoreOverrideCursor();
    return list;
}

void UnityPanel::askSuggestions() {
    const auto list = suggestions();
    if (list.empty()) {
        QMessageBox::information(this, tr("Suggest names"),
                                 tr("No clues for names here. Work out what things are from their values and code, then "
                                    "use Rename… on them."));
        return;
    }
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Suggest names"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* label = new QLabel(tr("Guesses from clues in the game. Untick the ones that don't fit; the rest are renamed "
                                "(saved with the project, and the stand-ins keep working)."));
    label->setWordWrap(true);
    layout->addWidget(label);
    auto* view = new QListWidget(&dialog);
    view->setObjectName(QStringLiteral("unitySuggestionList"));
    for (const auto& s : list) {
        auto* item = new QListWidgetItem(QStringLiteral("%1  →  %2").arg(QString::fromStdString(s.current), QString::fromStdString(s.name)),
                                         view);
        item->setToolTip(QString::fromStdString(s.why));
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Checked);
    }
    layout->addWidget(view);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Rename"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.resize(560, 320);
    if (dialog.exec() != QDialog::Accepted) return;
    // The class last: its fields are found by the name it has now.
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < view->count(); ++i) {
            const auto& s = list[static_cast<std::size_t>(i)];
            const bool isClass = s.target == shown_->full_name;
            if (view->item(i)->checkState() != Qt::Checked || isClass != (pass == 1)) continue;
            QString error;
            if (!rename(QString::fromStdString(s.target), QString::fromStdString(s.name), &error)) emit logMessage(error);
        }
    }
}

void UnityPanel::askRename(const QString& target) {
    if (!client_) return;
    std::string why;
    const auto t = client_->rename_target(target.toStdString(), &why);
    if (!t) {
        QMessageBox::warning(this, tr("Rename"), QString::fromStdString(why));
        return;
    }
    bool ok = false;
    const QString name = QInputDialog::getText(
        this, tr("Rename"),
        tr("A name for %1 (saved with the project; leave it empty to go back to %2):")
            .arg(QString::fromStdString(t->current), QString::fromStdString(t->stand_in)),
        QLineEdit::Normal, t->current == t->stand_in ? QString() : QString::fromStdString(t->current), &ok);
    if (!ok) return;
    QString error;
    if (!rename(target, name, &error)) QMessageBox::warning(this, tr("Rename"), error);
}

void UnityPanel::updateControls() {
    connectButton_->setVisible(mono_ && !client_);
    connectButton_->setEnabled(process_ != nullptr);
    assemblyBox_->setEnabled(client_ != nullptr);
    searchEdit_->setEnabled(client_ != nullptr);
    findObjectsButton_->setEnabled(client_ && shown_ && !shown_->value_type);
    csharpButton_->setEnabled(client_ && shown_);
    csharpButton_->setText(client_ && client_->il2cpp() ? tr("C# outline") : tr("C# source"));
    // Only where something is obfuscated.
    suggestButton_->setVisible(client_ && shown_ &&
                               (shown_->obfuscated() || std::any_of(shown_->fields.begin(), shown_->fields.end(),
                                                                    [](const auto& f) { return f.key != f.raw_name; })));
    csharpButton_->setToolTip(client_ && client_->il2cpp()
                                  ? tr("IL2CPP games have no C# code left: the class's outline from the running game, where "
                                       "fields' values and what methods return can be changed (Decompile shows a method's code)")
                                  : tr("The class's C# code, from the game's assembly on disk, to read or edit"));
    auto* item = tree_->currentItem();
    const auto it = item ? nodes_.find(item) : nodes_.end();
    addButton_->setEnabled(it != nodes_.end() && it->second.isField && it->second.pointer &&
                           mmod::mono::value_type_of(it->second.field));
}

}  // namespace mmod::app
