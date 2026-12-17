#include <QApplication>
#include <QIcon>
#include <QSettings>

#include <mmod/core/process.hpp>

#include "crash_report.hpp"
#include "getting_started.hpp"
#include "main_window.hpp"
#include "theme.hpp"
#include "updater.hpp"

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("MMOD"));
    QApplication::setApplicationName(QStringLiteral("MMOD"));
    QApplication::setApplicationVersion(QStringLiteral(MMOD_VERSION));
    // The new version, started from its download folder to put itself in place (see updater.hpp).
    if (mmod::app::updater::isFinishUpdate(QApplication::arguments())) return mmod::app::updater::finishUpdate(QApplication::arguments());
    mmod::app::crash_report::install();
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/mmod-icon.png")));
    mmod::app::applyTheme(QSettings().value("ui/theme", mmod::app::defaultThemeId()).toString());

    const bool debug_privilege = mmod::enable_debug_privilege();

    mmod::app::MainWindow window;
    window.log(debug_privilege
                   ? QObject::tr("Running as administrator: can attach to most processes.")
                   : QObject::tr("Not running as administrator: some processes can't be opened."));
    window.show();
    // An earlier run crashed: say where its report is, for a bug report.
    if (const QStringList crashed = mmod::app::crash_report::newReports(); !crashed.isEmpty()) {
        window.log(QObject::tr("MMOD closed unexpectedly last time. A crash report was saved in %1 (attach the .txt and .dmp "
                               "files to a bug report; nothing was sent anywhere).").arg(mmod::app::crash_report::folder()));
    }
    if (const QString updated = mmod::app::updater::cleanUpAfterUpdate(QApplication::applicationDirPath()); !updated.isEmpty()) {
        window.log(QObject::tr("MMOD was updated to %1.").arg(updated));
    }
    if (mmod::app::GettingStartedDialog::showAtStartup()) window.showGettingStarted();

    // A project passed on the command line (e.g. double-clicking a .mmod file).
    const QStringList args = QApplication::arguments();
    if (args.size() > 1) window.openProject(args.at(1));

    return QApplication::exec();
}
