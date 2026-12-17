#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QUrl>

class QNetworkAccessManager;

namespace mmod::app {

// Whether `latest` ("v1.2.0" or "1.2.0") is a newer version than `current` ("1.1.3").
bool isNewerVersion(const QString& latest, const QString& current);

// Help > Check for updates (and, only if switched on, at start): asks GitHub which MMOD release is
// the latest. The request carries no information about the user or the PC beyond what any web
// request does (MMOD's version in the User-Agent); nothing else is sent.
class UpdateChecker final : public QObject {
    Q_OBJECT

public:
    explicit UpdateChecker(QObject* parent = nullptr);

    // Where to ask. MMOD_UPDATE_URL overrides it (the tests use a local file).
    static QUrl sourceUrl();
    void check();
    // GitHub's answer about the latest release, from the last check that worked (for the updater).
    const QJsonObject& lastRelease() const { return lastRelease_; }

signals:
    // ok: the latest version was found (newer or not). page: its release page.
    void finished(bool ok, const QString& latest, const QUrl& page, const QString& error);

private:
    QNetworkAccessManager* network_ = nullptr;
    QJsonObject lastRelease_;
};

}  // namespace mmod::app
