#include "csharp_source.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QEventLoop>
#include <QProcess>
#include <QTimer>

namespace mmod::app {

std::optional<QString> runCSharpTool(const QStringList& args, const QString& what, QString* error) {
    auto fail = [&](const QString& why) -> std::optional<QString> {
        if (error) *error = why;
        return std::nullopt;
    };
    const QString tool = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("csharp/MMOD-CSharp.exe"));
    if (!QFileInfo::exists(tool)) {
        return fail(QStringLiteral("C# source isn't part of this build of MMOD (csharp\\MMOD-CSharp.exe is missing; it's "
                                   "built when the .NET SDK is installed)."));
    }
    QProcess p;
    // Wait with an event loop, so the window (and frozen values) keep going meanwhile.
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&p, &QProcess::finished, &loop, &QEventLoop::quit);
    QObject::connect(&p, &QProcess::errorOccurred, &loop, &QEventLoop::quit);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    p.start(tool, args);
    timeout.start(60000);
    if (p.state() != QProcess::NotRunning) loop.exec();
    if (p.state() != QProcess::NotRunning) {
        p.kill();
        p.waitForFinished(3000);
        return fail(QStringLiteral("%1 took too long.").arg(what));
    }
    if (p.error() == QProcess::FailedToStart) {
        return fail(QStringLiteral("MMOD-CSharp.exe couldn't be started: %1").arg(p.errorString()));
    }
    const QString out = QString::fromUtf8(p.readAllStandardOutput());
    const QString err = QString::fromUtf8(p.readAllStandardError()).trimmed();
    if (p.exitCode() == 0 && !out.isEmpty()) return out;
    // The .NET host's own message when no suitable runtime is installed.
    if (err.contains(QStringLiteral("install")) && err.contains(QStringLiteral(".NET"))) {
        return fail(QStringLiteral("C# source needs the .NET runtime (8 or newer): "
                                   "https://dotnet.microsoft.com/download/dotnet"));
    }
    return fail(err.isEmpty() ? QStringLiteral("MMOD-CSharp.exe failed (exit code %1).").arg(p.exitCode()) : err);
}

std::optional<QString> csharpSource(const QString& assemblyFile, const QString& className, const QString& method,
                                    QString* error) {
    if (!QFileInfo::exists(assemblyFile)) {
        if (error) *error = QStringLiteral("The game's assembly file %1 isn't there.").arg(assemblyFile);
        return std::nullopt;
    }
    QStringList args{method.isEmpty() ? QStringLiteral("type") : QStringLiteral("method"), assemblyFile, className};
    if (!method.isEmpty()) args << method;
    return runCSharpTool(args, QStringLiteral("Decompiling %1").arg(className), error);
}

std::optional<QString> csharpSourceInGame(mmod::mono::Client& client, const QString& className, const QString& method,
                                          QString* error) {
    if (client.il2cpp()) {
        if (error) {
            *error = QStringLiteral("This is an IL2CPP game: its C# was compiled to machine code, so there's no C# source to "
                                    "show. Decompile its methods instead (they come out as C with the class's fields).");
        }
        return std::nullopt;
    }
    std::string why;
    const auto klass = client.find(className.toStdString(), &why);
    if (!klass) {
        if (error) *error = QString::fromStdString(why);
        return std::nullopt;
    }
    const auto assembly = client.assembly(klass->assembly, &why);
    if (!assembly) {
        if (error) *error = QString::fromStdString(why);
        return std::nullopt;
    }
    // ILSpy works with the names in the file; obfuscated ones come back as MMOD's readable names.
    QString rawMethod = method;
    if (!method.isEmpty()) {
        if (const auto m = client.method(*klass, method.toStdString())) rawMethod = QString::fromStdString(m->raw_name);
    }
    const auto source = csharpSource(QString::fromStdString(assembly->file), QString::fromStdString(klass->raw_full_name),
                                     rawMethod, error);
    if (!source) return source;
    return QString::fromStdString(client.readable_text(source->toStdString(), *klass));
}

}  // namespace mmod::app
