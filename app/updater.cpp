#include "updater.hpp"

#include <windows.h>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QtConcurrent/QtConcurrentRun>

#include <vector>

#include "update_check.hpp"

namespace mmod::app::updater {

namespace {

constexpr qint64 kMostBytes = 1024LL * 1024 * 1024;  // a release zip is ~100 MB; anything past 1 GB isn't one

// Where downloads go: only folders in here are ever deleted after an update.
QString downloadsRoot() {
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath(QStringLiteral("update"));
}

bool insideDownloads(const QString& path) {
    const QString root = QDir::cleanPath(downloadsRoot()) + QLatin1Char('/');
    return QDir::cleanPath(path).startsWith(root, Qt::CaseInsensitive);
}

bool testing() {
    // The tests point the checker at a local file (MMOD_UPDATE_URL); then local downloads are fine.
    return qEnvironmentVariable("MMOD_UPDATE_URL").startsWith(QLatin1String("file:"), Qt::CaseInsensitive);
}

}  // namespace

bool isAllowedDownload(const QUrl& url) {
    if (url.isLocalFile()) return testing();
    return url.scheme() == QLatin1String("https") && url.host() == QLatin1String("github.com") &&
           url.path().startsWith(QLatin1String("/Wverit/MMOD/releases/download/"));
}

bool isAllowedRedirect(const QUrl& url) {
    return url.scheme() == QLatin1String("https") &&
           (url.host() == QLatin1String("github.com") || url.host().endsWith(QLatin1String(".githubusercontent.com")));
}

std::optional<Release> parseRelease(const QJsonObject& json, QString* error) {
    auto fail = [&](const QString& why) -> std::optional<Release> {
        if (error) *error = why;
        return std::nullopt;
    };
    Release r;
    r.version = json.value(QStringLiteral("tag_name")).toString();
    if (r.version.startsWith(QLatin1Char('v'))) r.version = r.version.mid(1);
    if (r.version.isEmpty()) return fail(QObject::tr("GitHub's answer didn't say which release is the latest."));
    r.page = QUrl(json.value(QStringLiteral("html_url")).toString());
    r.zipName = QStringLiteral("MMOD-%1-win64.zip").arg(r.version);
    for (const auto& value : json.value(QStringLiteral("assets")).toArray()) {
        const QJsonObject asset = value.toObject();
        const QString name = asset.value(QStringLiteral("name")).toString();
        const QUrl url(asset.value(QStringLiteral("browser_download_url")).toString());
        if (name == r.zipName) r.zip = url;
        if (name == QLatin1String("SHA256SUMS.txt")) r.sums = url;
    }
    if (r.zip.isEmpty() || r.sums.isEmpty()) {
        return fail(QObject::tr("MMOD %1's release doesn't have %2 and SHA256SUMS.txt to install from.").arg(r.version, r.zipName));
    }
    if (!isAllowedDownload(r.zip) || !isAllowedDownload(r.sums)) {
        return fail(QObject::tr("MMOD %1's files aren't MMOD's own GitHub downloads, so they aren't used.").arg(r.version));
    }
    return r;
}

QString cannotUpdateIn(const QString& folder) {
    const QDir dir(folder);
    if (QFileInfo::exists(dir.filePath(QStringLiteral("../CMakeCache.txt"))) ||
        QFileInfo::exists(dir.filePath(QStringLiteral("CMakeCache.txt")))) {
        return QObject::tr("This MMOD was built from source (%1 is a build folder): update it with git and a new build.")
            .arg(QDir::toNativeSeparators(folder));
    }
    QFile probe(dir.filePath(QStringLiteral(".mmod-write-test")));
    if (!probe.open(QIODevice::WriteOnly)) {
        return QObject::tr("MMOD can't write to its folder %1 (run it as administrator once to update, or unpack the new "
                           "version yourself).")
            .arg(QDir::toNativeSeparators(folder));
    }
    probe.close();
    probe.remove();
    return {};
}

QString checksumFor(const QByteArray& sums, const QString& name) {
    for (const QByteArray& raw : sums.split('\n')) {
        const QStringList parts = QString::fromUtf8(raw).trimmed().split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
        if (parts.size() != 2) continue;
        QString file = parts[1];
        if (file.startsWith(QLatin1Char('*'))) file = file.mid(1);
        if (file == name) return parts[0].toLower();
    }
    return {};
}

QString sha256Of(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&f)) return {};
    return QString::fromLatin1(hash.result().toHex());
}

std::optional<QString> unpack(const QString& zip, const QString& folder, QString* error) {
    const QString into = QDir(folder).filePath(QStringLiteral("unpacked"));
    QDir(into).removeRecursively();
    if (!QDir().mkpath(into)) {
        if (error) *error = QObject::tr("Can't make the folder %1.").arg(QDir::toNativeSeparators(into));
        return std::nullopt;
    }
    // Windows' own tar unpacks zips, and refuses entries that would land outside the folder.
    QProcess tar;
    const QString exe = QDir(qEnvironmentVariable("SystemRoot", QStringLiteral("C:\\Windows"))).filePath(QStringLiteral("System32/tar.exe"));
    tar.start(exe, {QStringLiteral("-xf"), QDir::toNativeSeparators(zip), QStringLiteral("-C"), QDir::toNativeSeparators(into)});
    if (!tar.waitForFinished(10 * 60 * 1000) || tar.exitStatus() != QProcess::NormalExit || tar.exitCode() != 0) {
        if (error) {
            *error = QObject::tr("Couldn't unpack the new version: %1")
                         .arg(QString::fromLocal8Bit(tar.readAllStandardError()).trimmed().left(400) + tar.errorString());
        }
        return std::nullopt;
    }
    if (QFileInfo::exists(QDir(into).filePath(QStringLiteral("MMOD.exe")))) return into;
    const QStringList top = QDir(into).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    if (top.size() == 1 && QFileInfo::exists(QDir(into).filePath(top[0] + QStringLiteral("/MMOD.exe")))) {
        return QDir(into).filePath(top[0]);
    }
    if (error) *error = QObject::tr("The new version's zip has no MMOD.exe in it.");
    return std::nullopt;
}

bool install(const QString& staging, const QString& target, QString* error) {
    const QDir from(staging);
    const QDir to(target);
    QString oldRoot = to.filePath(QString::fromLatin1(kOldFolder));
    if (QFileInfo::exists(oldRoot) && !QDir(oldRoot).removeRecursively()) {
        // Something in an earlier one is still in use (a helper DLL still loaded in a game): use another.
        for (int i = 2; QFileInfo::exists(oldRoot); ++i) oldRoot = to.filePath(QStringLiteral("%1-%2").arg(QString::fromLatin1(kOldFolder)).arg(i));
    }
    struct Placed {
        QString dest;
        QString old;  // where the old file went ("" if there was none)
        bool copied = false;
    };
    std::vector<Placed> placed;
    QString problem;
    QDirIterator it(staging, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext() && problem.isEmpty()) {
        const QString file = it.next();
        const QString rel = from.relativeFilePath(file);
        Placed p;
        p.dest = to.filePath(rel);
        if (!QDir().mkpath(QFileInfo(p.dest).absolutePath())) {
            problem = QObject::tr("can't make the folder for %1").arg(rel);
            break;
        }
        if (QFileInfo::exists(p.dest)) {
            p.old = QDir(oldRoot).filePath(rel);
            QDir().mkpath(QFileInfo(p.old).absolutePath());
            if (!QFile::rename(p.dest, p.old)) {
                problem = QObject::tr("%1 is in use and can't be replaced").arg(rel);
                break;
            }
        }
        p.copied = QFile::copy(file, p.dest);
        placed.push_back(p);
        if (!p.copied) problem = QObject::tr("can't write %1").arg(rel);
    }
    if (problem.isEmpty()) return true;
    // Back as it was: the new files out, the old ones in.
    for (auto i = placed.rbegin(); i != placed.rend(); ++i) {
        if (i->copied) QFile::remove(i->dest);
        if (!i->old.isEmpty()) QFile::rename(i->old, i->dest);
    }
    QDir(oldRoot).removeRecursively();
    if (error) *error = QObject::tr("The update couldn't be put in place (%1); MMOD is as it was.").arg(problem);
    return false;
}

QString cleanUpAfterUpdate(const QString& target) {
    const QDir to(target);
    for (const QString& old : to.entryList({QString::fromLatin1(kOldFolder) + QLatin1Char('*')}, QDir::Dirs | QDir::Hidden)) {
        QDir(to.filePath(old)).removeRecursively();  // what's still in use goes next time
    }
    QSettings settings;
    const QString installed = settings.value(QStringLiteral("updates/installed")).toString();
    if (!installed.isEmpty()) {
        settings.remove(QStringLiteral("updates/installed"));
        // The downloads (the new MMOD that ran from there has ended by now, or goes next time).
        const QString downloads = settings.value(QStringLiteral("updates/downloadFolder")).toString();
        if (!downloads.isEmpty() && (!insideDownloads(downloads) || QDir(downloads).removeRecursively())) {
            settings.remove(QStringLiteral("updates/downloadFolder"));
        }
    }
    return installed;
}

bool isFinishUpdate(const QStringList& arguments) {
    return arguments.size() >= 5 && arguments.at(1) == QLatin1String("--finish-update");
}

int finishUpdate(const QStringList& arguments) {
    if (!isFinishUpdate(arguments)) return 2;
    const QString target = arguments.at(2);
    const DWORD pid = arguments.at(3).toULong();
    const QString version = arguments.at(4);
    if (HANDLE old = OpenProcess(SYNCHRONIZE, FALSE, pid)) {
        const DWORD waited = WaitForSingleObject(old, 60'000);
        CloseHandle(old);
        if (waited != WAIT_OBJECT_0) {
            QMessageBox::critical(nullptr, QObject::tr("Updating MMOD"),
                                  QObject::tr("MMOD didn't close, so it wasn't updated. Close it and try again."));
            return 1;
        }
    }
    QString error;
    const bool ok = install(QCoreApplication::applicationDirPath(), target, &error);
    if (ok) {
        QSettings settings;
        settings.setValue(QStringLiteral("updates/installed"), version);
        // The download folder (<it>/unpacked/MMOD-<version>-win64), deleted by the next start; only
        // if it's in MMOD's own downloads.
        const QString downloads = QFileInfo(QCoreApplication::applicationDirPath() + QStringLiteral("/../..")).absoluteFilePath();
        if (insideDownloads(downloads)) settings.setValue(QStringLiteral("updates/downloadFolder"), downloads);
    } else {
        QMessageBox::critical(nullptr, QObject::tr("Updating MMOD"), error);
    }
    // MMOD again, from its own folder (the new version, or the old one if it failed).
    QProcess::startDetached(QDir(target).filePath(QStringLiteral("MMOD.exe")), {}, target);
    return ok ? 0 : 1;
}

// ---- Downloader -------------------------------------------------------------------------------

Downloader::Downloader(QObject* parent) : QObject(parent), network_(new QNetworkAccessManager(this)) {}

void Downloader::start(const Release& release, const QString& folder) {
    release_ = release;
    folder_ = folder;
    done_ = false;
    if (!QDir().mkpath(folder)) {
        fail(tr("Can't make the folder %1.").arg(QDir::toNativeSeparators(folder)));
        return;
    }
    fetch(release.sums, QDir(folder).filePath(QStringLiteral("SHA256SUMS.txt")),
          [this] { fetch(release_.zip, QDir(folder_).filePath(release_.zipName), [this] { verifyAndUnpack(); }); });
}

void Downloader::cancel() {
    if (done_) return;
    if (reply_) reply_->abort();
    fail(tr("Stopped."));
}

void Downloader::fail(const QString& why) {
    if (done_) return;
    done_ = true;
    emit finished(false, why);
}

void Downloader::fetch(const QUrl& url, const QString& path, std::function<void()> next) {
    if (done_) return;
    if (!isAllowedDownload(url)) {
        fail(tr("%1 isn't one of MMOD's own downloads.").arg(url.toString()));
        return;
    }
    file_ = new QFile(path, this);
    if (!file_->open(QIODevice::WriteOnly)) {
        fail(tr("Can't write %1.").arg(QDir::toNativeSeparators(path)));
        return;
    }
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("MMOD/%1").arg(QStringLiteral(MMOD_VERSION)));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    request.setTransferTimeout(60'000);  // a minute with nothing arriving
    reply_ = network_->get(request);
    QNetworkReply* reply = reply_;
    QFile* file = file_;
    connect(reply, &QNetworkReply::redirected, this, [this, reply](const QUrl& to) {
        if (isAllowedRedirect(to)) {
            emit reply->redirectAllowed();
        } else {
            reply->abort();
            fail(tr("The download was sent somewhere other than GitHub (%1), so it was stopped.").arg(to.host()));
        }
    });
    connect(reply, &QNetworkReply::readyRead, this, [this, reply, file] {
        file->write(reply->readAll());
        if (file->size() > kMostBytes) {
            reply->abort();
            fail(tr("The download is far bigger than MMOD is, so it was stopped."));
        }
    });
    const bool isZip = url == release_.zip;
    connect(reply, &QNetworkReply::downloadProgress, this, [this, isZip](qint64 got, qint64 total) {
        if (isZip) emit progress(got, total);
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, file, next] {
        reply->deleteLater();
        if (reply_ == reply) reply_ = nullptr;
        file->write(reply->readAll());
        file->close();
        if (done_) return;
        if (reply->error() != QNetworkReply::NoError) {
            fail(tr("The download failed: %1").arg(reply->errorString()));
            return;
        }
        next();
    });
}

void Downloader::verifyAndUnpack() {
    QFile sumsFile(QDir(folder_).filePath(QStringLiteral("SHA256SUMS.txt")));
    const QByteArray sums = sumsFile.open(QIODevice::ReadOnly) ? sumsFile.readAll() : QByteArray();
    const QString expected = checksumFor(sums, release_.zipName);
    const QString zip = QDir(folder_).filePath(release_.zipName);
    if (expected.isEmpty()) {
        fail(tr("SHA256SUMS.txt doesn't list %1, so the download can't be checked. Nothing was changed.").arg(release_.zipName));
        return;
    }
    // Checking and unpacking take a few seconds: off the window's thread.
    auto* watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher] {
        watcher->deleteLater();
        const QString result = watcher->result();
        if (done_) return;
        if (result.startsWith(QLatin1Char('!'))) {
            fail(result.mid(1));
            return;
        }
        done_ = true;
        emit finished(true, result);
    });
    const QString folder = folder_;
    watcher->setFuture(QtConcurrent::run([zip, expected, folder]() -> QString {
        if (sha256Of(zip) != expected) {
            return QStringLiteral("!") + QObject::tr("The download is damaged: its SHA-256 isn't the one published with the "
                                                     "release. Nothing was changed; try again.");
        }
        QString error;
        const auto staging = unpack(zip, folder, &error);
        return staging ? *staging : QStringLiteral("!") + error;
    }));
}

}  // namespace mmod::app::updater
