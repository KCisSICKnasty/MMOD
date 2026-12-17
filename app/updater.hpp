#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QUrl>

#include <optional>

class QFile;
class QNetworkAccessManager;
class QNetworkReply;

// Help > Check for updates > Download and install: MMOD updates itself from its GitHub release.
//
//  1. The release's MMOD-<version>-win64.zip and SHA256SUMS.txt are downloaded (only from MMOD's own
//     GitHub release downloads) into a new folder under %LOCALAPPDATA%\MMOD\update.
//  2. The zip's SHA-256 must be the one in SHA256SUMS.txt (that shows the download isn't damaged;
//     both come from the same release, so it doesn't prove who made it). Then it's unpacked.
//  3. The new MMOD.exe is started from there with --finish-update; the old MMOD closes. The new one
//     waits for it to be gone, then puts each of its files in MMOD's folder, moving each old one
//     into .mmod-update-old first; if anything fails, every old file goes back. Then it starts
//     MMOD again from its folder, which deletes .mmod-update-old.
// Nothing is downloaded or installed without the user clicking for it, and never by agents.
namespace mmod::app::updater {

struct Release {
    QString version;  // "1.9.0"
    QUrl page;        // the release's page
    QUrl zip;         // MMOD-<version>-win64.zip
    QUrl sums;        // SHA256SUMS.txt
    QString zipName;
};

// The release's version and the two files to download, from GitHub's answer about it; nullopt
// (and *error) when it doesn't have them, or they aren't MMOD's own downloads.
std::optional<Release> parseRelease(const QJsonObject& release, QString* error);
// MMOD's own release downloads: https://github.com/Wverit/MMOD/releases/download/... (and, only
// while MMOD_UPDATE_URL points the checker at a local file, file: URLs, for the tests).
bool isAllowedDownload(const QUrl& url);
// Where GitHub sends a download on to (its file storage) is fine too.
bool isAllowedRedirect(const QUrl& url);

// Why this copy of MMOD can't update itself ("" if it can): it was built from source (a build
// folder), or its folder can't be written to (e.g. in Program Files without admin rights).
QString cannotUpdateIn(const QString& folder);

// The checksum SHA256SUMS.txt gives for `name` (lowercase hex), or "".
QString checksumFor(const QByteArray& sums, const QString& name);
// A file's SHA-256 (lowercase hex), or "" if it can't be read.
QString sha256Of(const QString& path);

// Unpacks the release zip into `folder`/unpacked (Windows' tar) and returns the folder with
// MMOD.exe in it (the zip's one top folder), or nullopt with *error.
std::optional<QString> unpack(const QString& zip, const QString& folder, QString* error);

// The swap: every file in `staging` (and its folders) goes to the same place in `install`. An old
// file there is first moved to `install`/.mmod-update-old (a running or loaded file can be moved).
// If anything fails, the new files are taken out and the old ones put back. Files only the old
// version had are left.
bool install(const QString& staging, const QString& install, QString* error);
inline constexpr const char* kOldFolder = ".mmod-update-old";

// At start: deletes what an update left (.mmod-update-old, the downloads). Returns the version
// just installed ("" if none was).
QString cleanUpAfterUpdate(const QString& install);

// `MMOD.exe --finish-update <install folder> <old MMOD's process ID> <version>`, run by the new
// MMOD from its download folder: waits for the old one to end, installs, starts MMOD again.
// Returns the exit code.
int finishUpdate(const QStringList& arguments);
bool isFinishUpdate(const QStringList& arguments);

// Downloads and checks a release, then unpacks it.
class Downloader final : public QObject {
    Q_OBJECT

public:
    explicit Downloader(QObject* parent = nullptr);
    // `folder` must be new or empty.
    void start(const Release& release, const QString& folder);
    void cancel();

signals:
    void progress(qint64 received, qint64 total);
    // ok: `result` is the folder with the new MMOD.exe; else why it failed.
    void finished(bool ok, const QString& result);

private:
    void fetch(const QUrl& url, const QString& path, std::function<void()> next);
    void fail(const QString& why);
    void verifyAndUnpack();

    QNetworkAccessManager* network_ = nullptr;
    QNetworkReply* reply_ = nullptr;
    QFile* file_ = nullptr;
    Release release_;
    QString folder_;
    bool done_ = false;
};

}  // namespace mmod::app::updater
