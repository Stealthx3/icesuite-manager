#include "feedclient.h"

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>

namespace icesuite {

namespace {
constexpr qint64 kMaxDocumentBytes = 4 * 1024 * 1024;  // a feed or index is a few KB; refuse anything absurd
}

FeedClient::FeedClient(QNetworkAccessManager *nam, const Channel &channel, QObject *parent)
    : QObject(parent), m_nam(nam), m_channel(channel)
{
}

void FeedClient::setChannelRoot(const QUrl &root)
{
    m_channel.root = root;
    if (!m_channel.root.path().endsWith(u'/')) m_channel.root.setPath(m_channel.root.path() + u'/');
}

void FeedClient::refresh()
{
    ++m_generation;
    m_index = {};
    m_feeds.clear();
    m_problems.clear();
    m_pending = 0;
    const QUrl url = m_channel.root.resolved(QUrl(QStringLiteral("windows/index.json")));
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
    const auto parsed = parseChannelIndex(reply->readAll(), reply->url(), m_channel.root);
    m_problems << parsed.warnings;
    if (!parsed.ok()) {
        emit failed(tr("The channel's app list can't be used: %1").arg(parsed.errors.join(u"; ")));
        return;
    }
    if (parsed.value.channel != m_channel.name) {
        emit failed(tr("The app list is for the %1 channel, not %2").arg(parsed.value.channel, m_channel.name));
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
    if (const QStringList why = checkAgainstChannel(parsed.value, m_channel); !why.isEmpty()) {
        m_problems << tr("%1: its feed can't be trusted: %2").arg(entry.app, why.join(u"; "));
        return;
    }
    m_feeds.insert(entry.app, parsed.value);
    emit feedLoaded(entry.app);
}

} // namespace icesuite
