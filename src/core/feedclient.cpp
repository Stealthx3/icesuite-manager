#include "feedclient.h"

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>

#include <algorithm>
#include <chrono>
#include <memory>

#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace icesuite {

namespace {
// Messages can end up in a report, and a local folder's path holds the user's name.
QString shown(const QUrl &url) { return url.isLocalFile() ? url.fileName() : url.toDisplayString(); }
QString problemOf(const QNetworkReply *reply)
{
    return reply->url().isLocalFile() ? FeedClient::tr("the file can't be read") : reply->errorString();
}
// Goes on while the PC sleeps, and nobody can set it.
qint64 sinceTheStart()
{
#ifdef Q_OS_WIN
    return qint64(GetTickCount64());
#else
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
#endif
}
constexpr qint64 kOldAfterSeconds = 60 * 60, kClockMayDrift = 5 * 60;
constexpr qint64 kMaxDocumentBytes = 4 * 1024 * 1024;  // a feed or index is a few KB; refuse anything absurd
}

FeedClient::FeedClient(QNetworkAccessManager *nam, const Channel &channel, QObject *parent)
    : QObject(parent), m_nam(nam), m_channel(channel), m_steady(sinceTheStart)
{
}

void FeedClient::setChannelRoot(const QUrl &root)
{
    overrideRoot(m_channel, root);
    m_index = {};                            // another source's list, checked against that source
    m_feeds.clear();
    m_old = false;
}

bool FeedClient::isOld() const
{
    if (m_index.apps.isEmpty()) return false;              // there is no list
    // A clock that was put back behind the list's arrival can't be right
    return m_old || ageInSeconds() >= kOldAfterSeconds || m_loadedAt.secsTo(now()) < -kClockMayDrift;
}

qint64 FeedClient::ageInSeconds() const { return std::max(m_loadedAt.secsTo(now()), (m_steady() - m_loadedAtSteady) / 1000); }

void FeedClient::fail(const QString &message)
{
    m_old = !m_index.apps.isEmpty();
    emit failed(message);
}

void FeedClient::refresh()
{
    ++m_generation;                          // the last list stays until a new one is there
    m_problems.clear();
    m_pending = 0;
    if (m_channel.root.isEmpty()) {          // a source that was refused: say so, and load nothing
        const quint64 gen = m_generation;
        QMetaObject::invokeMethod(this, [this, gen] {
            if (gen != m_generation) return;
            fail(tr("The channel's source can't be used: it must be an https address"));
            emit finished();
        }, Qt::QueuedConnection);
        return;
    }
    const QUrl url = m_channel.root.resolved(QUrl(QStringLiteral("windows/index.json")));
    get(url, [this](QNetworkReply *r, const QByteArray &body) { onIndex(r, body); });
}

void FeedClient::get(const QUrl &url, Done done)
{
    ++m_pending;
    QNetworkRequest req(url);
    // follow redirects only on the same site (each hop checked here, the final address again on finish)
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    req.setTransferTimeout(30000);
    req.setHeader(QNetworkRequest::UserAgentHeader,
                  QStringLiteral("IceSuiteManager/%1").arg(QLatin1String(ICESUITE_MANAGER_VERSION)));
    req.setRawHeader("Accept-Encoding", "identity");   // so that what we count is what we parse
    QNetworkReply *reply = m_nam->get(req);
    auto body = std::make_shared<QByteArray>();
    const quint64 gen = m_generation;
    connect(reply, &QNetworkReply::redirected, reply, [this, reply](const QUrl &to) {
        if (isUnderRoot(to, m_channel.root)) emit reply->redirectAllowed();
        else reply->abort();
    });
    auto take = [reply, body] { *body += reply->read(kMaxDocumentBytes + 1 - body->size()); };
    connect(reply, &QNetworkReply::readyRead, reply, [reply, body, take] {
        take();
        if (body->size() > kMaxDocumentBytes) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, gen, done, body, take] {
        reply->deleteLater();
        if (reply->isOpen()) take();
        if (gen != m_generation) return;  // a newer refresh started meanwhile
        const bool isIndex = reply->request().url().path().endsWith(u"/windows/index.json");
        // the address that answered, after any redirect, must still be on the channel's site
        if (reply->error() == QNetworkReply::NoError && !isUnderRoot(reply->url(), m_channel.root)) {
            m_problems << tr("%1 was redirected off the channel's site, to %2")
                              .arg(shown(reply->request().url()), shown(reply->url()));
            if (isIndex)
                fail(tr("The channel's app list was redirected off its site"));
            doneOne();
            return;
        }
        if (body->size() > kMaxDocumentBytes) {
            const QString what = tr("%1 is larger than any app list or feed should be").arg(shown(reply->request().url()));
            if (isIndex) fail(what); else m_problems << what;
        } else {
            done(reply, *body);
        }
        doneOne();
    });
}

void FeedClient::doneOne()
{
    if (--m_pending == 0) emit finished();
}

void FeedClient::onIndex(QNetworkReply *reply, const QByteArray &body)
{
    if (reply->error() != QNetworkReply::NoError) {
        fail(tr("Couldn't load the channel's app list: %1").arg(problemOf(reply)));
        return;
    }
    const auto parsed = parseChannelIndex(body, reply->url(), m_channel.root);
    m_problems << parsed.warnings;
    if (!parsed.ok()) {
        fail(tr("The channel's app list can't be used: %1").arg(parsed.errors.join(u"; ")));
        return;
    }
    if (parsed.value.channel != m_channel.name) {
        fail(tr("The app list is for the %1 channel, not %2").arg(parsed.value.channel, m_channel.name));
        return;
    }
    m_index = parsed.value;
    m_loadedAt = now();
    m_loadedAtSteady = m_steady();
    m_feeds.clear();
    m_old = false;
    emit indexLoaded();
    for (const IndexEntry &e : m_index.apps)
        get(e.feed, [this, e](QNetworkReply *r, const QByteArray &body) { onFeed(e, r, body); });
}

void FeedClient::onFeed(const IndexEntry &entry, QNetworkReply *reply, const QByteArray &body)
{
    if (reply->error() != QNetworkReply::NoError) {
        m_problems << tr("%1: couldn't load its feed: %2").arg(entry.app, problemOf(reply));
        return;
    }
    const auto parsed = parseAppFeed(body);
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
