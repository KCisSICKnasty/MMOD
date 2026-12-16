#pragma once

#include <QString>
#include <QStringList>

#include <optional>

#include <mmod/core/mono.hpp>

namespace mmod::app {

// A Unity (Mono) game's C# code as C#: MMOD-CSharp.exe (ILSpy's decompiler, in the csharp folder
// next to MMOD.exe) reads the class from the game's assembly file on disk. With `method`, only
// that method (or property). Needs the .NET runtime (8 or newer). IL2CPP games have no C# code
// left to show. GUI thread or any thread (it runs a separate process).
std::optional<QString> csharpSource(const QString& assemblyFile, const QString& className, const QString& method,
                                    QString* error);

// Runs MMOD-CSharp.exe with `args` (`what` names it in the "took too long" message): its output, or
// nullopt and its message.
std::optional<QString> runCSharpTool(const QStringList& args, const QString& what, QString* error);

// The same for a class of the connected game: finds its assembly's file through the C# runtime.
std::optional<QString> csharpSourceInGame(mmod::mono::Client& client, const QString& className, const QString& method,
                                          QString* error);

}  // namespace mmod::app
