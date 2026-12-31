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
    overrideRoot(m_channel, root);
}

void FeedClient::refresh()
{
    ++m_generation;
    m_index = {};
    m_feeds.clear();
    m_problems.clear();
    m_pending = 0;
    if (m_channel.root.isEmpty()) {          // a source that was refused: say so, and load nothing
        const quint64 gen = m_generation;
        QMetaObject::invokeMethod(this, [this, gen] {
            if (gen != m_generation) return;
            emit failed(tr("The channel's source can't be used: it must be an https address"));
            emit finished();
        }, Qt::QueuedConnection);
        return;
    }
    const QUrl url = m_channel.root.resolved(QUrl(QStringLiteral("windows/index.json")));
    get(url, [this](QNetworkReply *r) { onIndex(r); });
}

void FeedClient::get(const QUrl &url, std::function<void(QNetworkReply *)> done)
{
    ++m_pending;
    QNetworkRequest req(url);
    // follow redirects only on the same site (each hop checked here, the final address again on finish)
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    req.setTransferTimeout(30000);
    req.setHeader(QNetworkRequest::UserAgentHeader,
                  QStringLiteral("IceSuiteManager/%1").arg(QLatin1String(ICESUITE_MANAGER_VERSION)));
    QNetworkReply *reply = m_nam->get(req);
    const quint64 gen = m_generation;
    connect(reply, &QNetworkReply::redirected, reply, [this, reply](const QUrl &to) {
        if (isUnderRoot(to, m_channel.root)) emit reply->redirectAllowed();
        else reply->abort();
    });
    connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 got, qint64) {
        if (got > kMaxDocumentBytes) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, gen, done] {
        reply->deleteLater();
        if (gen != m_generation) return;  // a newer refresh started meanwhile
        // the address that answered, after any redirect, must still be on the channel's site
        if (reply->error() == QNetworkReply::NoError && !isUnderRoot(reply->url(), m_channel.root)) {
            m_problems << tr("%1 was redirected off the channel's site, to %2")
                              .arg(reply->request().url().toDisplayString(), reply->url().toDisplayString());
            if (reply->request().url().path().endsWith(u"/windows/index.json"))
                emit failed(tr("The channel's app list was redirected off its site"));
            doneOne();
            return;
        }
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
