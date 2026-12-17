#include "update_check.hpp"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QVersionNumber>

namespace mmod::app {

bool isNewerVersion(const QString& latest, const QString& current) {
    auto parse = [](QString text) {
        text = text.trimmed();
        if (text.startsWith(QLatin1Char('v'), Qt::CaseInsensitive)) text = text.mid(1);
        return QVersionNumber::fromString(text);
    };
    const QVersionNumber a = parse(latest);
    const QVersionNumber b = parse(current);
    return !a.isNull() && !b.isNull() && QVersionNumber::compare(a, b) > 0;
}

UpdateChecker::UpdateChecker(QObject* parent) : QObject(parent), network_(new QNetworkAccessManager(this)) {}

QUrl UpdateChecker::sourceUrl() {
    const QString override = qEnvironmentVariable("MMOD_UPDATE_URL");
    if (!override.isEmpty()) return QUrl(override);
    return QUrl(QStringLiteral("https://api.github.com/repos/Wverit/MMOD/releases/latest"));
}

void UpdateChecker::check() {
    QNetworkRequest request(sourceUrl());
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("MMOD/%1").arg(QStringLiteral(MMOD_VERSION)));
    request.setRawHeader("Accept", "application/vnd.github+json");
    request.setTransferTimeout(10'000);
    QNetworkReply* reply = network_->get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            emit finished(false, {}, {}, tr("Couldn't reach GitHub (%1).").arg(reply->errorString()));
            return;
        }
        const QJsonObject release = QJsonDocument::fromJson(reply->readAll()).object();
        lastRelease_ = release;
        const QString tag = release.value(QStringLiteral("tag_name")).toString();
        if (tag.isEmpty()) {
            emit finished(false, {}, {}, tr("GitHub's answer didn't say which release is the latest."));
            return;
        }
        QUrl page(release.value(QStringLiteral("html_url")).toString());
        // Only ever point people at MMOD's own release pages.
        if (page.scheme() != QLatin1String("https") || page.host() != QLatin1String("github.com") ||
            !page.path().startsWith(QLatin1String("/Wverit/MMOD/"))) {
            page = QUrl(QStringLiteral("https://github.com/Wverit/MMOD/releases/latest"));
        }
        emit finished(true, tag.startsWith(QLatin1Char('v')) ? tag.mid(1) : tag, page, {});
    });
}

}  // namespace mmod::app
