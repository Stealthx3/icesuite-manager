#include "feedclient.h"

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>

namespace icesuite {

namespace {
constexpr qint64 kMaxDocumentBytes = 4 * 1024 * 1024;  // a feed or index is a few KB; refuse anything absurd
}

QUrl FeedClient::defaultChannelUrl()
{
    const QByteArray env = qgetenv("ICESUITE_MANAGER_CHANNEL_URL");
    return QUrl(env.isEmpty() ? QStringLiteral("https://stealthx3.github.io/icesuite-test/") : QString::fromUtf8(env));
}

FeedClient::FeedClient(QNetworkAccessManager *nam, QObject *parent)
    : QObject(parent), m_nam(nam), m_base(defaultChannelUrl())
{
}

void FeedClient::setChannelUrl(const QUrl &base)
{
    m_base = base;
    if (!m_base.path().endsWith(u'/')) m_base.setPath(m_base.path() + u'/');
}

void FeedClient::refresh()
{
    ++m_generation;
    m_index = {};
    m_feeds.clear();
    m_problems.clear();
    m_pending = 0;
    const QUrl url = m_base.resolved(QUrl(QStringLiteral("windows/index.json")));
    get(url, [this](QNetworkReply *r) { onIndex(r); });
}

void FeedClient::get(const QUrl &url, std::function<void(QNetworkReply *)> done)
{
    ++m_pending;
    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setTransferTimeout(30000);
    req.setHeader(QNetworkRequest::UserAgentHeader,
                  QStringLiteral("IceSuiteManager/%1").arg(QLatin1String(ICESUITE_MANAGER_VERSION)));
    QNetworkReply *reply = m_nam->get(req);
    const quint64 gen = m_generation;
    connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 got, qint64) {
        if (got > kMaxDocumentBytes) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, gen, done] {
        reply->deleteLater();
        if (gen != m_generation) return;  // a newer refresh started meanwhile
        done(reply);
        doneOne();
    });
}

void FeedClient::doneOne()
{
    if (--m_pending == 0) emit finished();
}

void FeedClient::onIndex(QNetworkReply *reply)
{
    if (reply->error() != QNetworkReply::NoError) {
        emit failed(tr("Couldn't load the channel's app list: %1").arg(reply->errorString()));
        return;
    }
    const auto parsed = parseChannelIndex(reply->readAll(), reply->url());
    m_problems << parsed.warnings;
    if (!parsed.ok()) {
        emit failed(tr("The channel's app list can't be used: %1").arg(parsed.errors.join(u"; ")));
        return;
    }
    m_index = parsed.value;
    emit indexLoaded();
    for (const IndexEntry &e : m_index.apps)
        get(e.feed, [this, e](QNetworkReply *r) { onFeed(e, r); });
}

void FeedClient::onFeed(const IndexEntry &entry, QNetworkReply *reply)
{
    if (reply->error() != QNetworkReply::NoError) {
        m_problems << tr("%1: couldn't load its feed: %2").arg(entry.app, reply->errorString());
        return;
    }
    const auto parsed = parseAppFeed(reply->readAll());
    for (const QString &w : parsed.warnings) m_problems << QStringLiteral("%1: %2").arg(entry.app, w);
    if (!parsed.ok()) {
        m_problems << tr("%1: its feed can't be used: %2").arg(entry.app, parsed.errors.join(u"; "));
        return;
    }
    if (parsed.value.app != entry.app) {
        m_problems << tr("%1: its feed names a different app (%2)").arg(entry.app, parsed.value.app);
        return;
    }
    if (parsed.value.channel != m_index.channel) {
        m_problems << tr("%1: its feed is for the %2 channel, not %3").arg(entry.app, parsed.value.channel, m_index.channel);
        return;
    }
    m_feeds.insert(entry.app, parsed.value);
    emit feedLoaded(entry.app);
}

} // namespace icesuite
