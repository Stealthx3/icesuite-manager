#pragma once
// Fetches a channel's catalog: windows/index.json, then each app's windows/<app>.json. Every document goes through
// the parsers in feed.h; one bad app feed is reported and skipped, never fatal to the catalog.

#include "feed.h"

#include <QDateTime>
#include <QHash>
#include <functional>
#include <QObject>
#include <QUrl>
#include <utility>

class QNetworkAccessManager;
class QNetworkReply;

namespace icesuite {

class FeedClient : public QObject
{
    Q_OBJECT
public:
    // Reads `channel` (testChannel() by default). The channel's name and publisher pin decide what is trusted.
    explicit FeedClient(QNetworkAccessManager *nam, const Channel &channel = testChannel(), QObject *parent = nullptr);

    // Moves the channel to another site root (tests, the lab); its name and publisher pin stay.
    void setChannelRoot(const QUrl &root);
    const Channel &channel() const { return m_channel; }

    void refresh();                          // fetch the index, then every app's feed
    bool isBusy() const { return m_pending > 0; }

    // The one place that knows how old the list is, by this PC's clock. Old: the last refresh failed, or nobody made one for an hour.
    bool isOld() const;
    // Since it arrived: by the PC's clock or by one that nobody can set, whichever says more. For a list that is there.
    qint64 ageInSeconds() const;
    bool couldNotRefresh() const { return m_old; }         // the last refresh failed: what is here came with an earlier one

    QDateTime loadedAt() const { return m_loadedAt; }      // when the list arrived, by this PC's clock

    // For tests: the PC's clock, and one that nobody can set, in milliseconds, which goes on while the PC sleeps.
    void setClock(std::function<QDateTime()> clock, std::function<qint64()> steady = {}) { m_clock = std::move(clock); if (steady) m_steady = std::move(steady); }
    QDateTime now() const { return m_clock(); }

    const ChannelIndex &index() const { return m_index; }
    const QHash<QString, AppFeed> &feeds() const { return m_feeds; }
    const QStringList &problems() const { return m_problems; }

signals:
    void indexLoaded();
    void feedLoaded(const QString &app);
    void finished();                         // everything this refresh asked for has arrived (or failed)
    void failed(const QString &message);     // the index itself couldn't be used; an earlier one stays (isOld())

private:
    using Done = std::function<void(QNetworkReply *, const QByteArray &body)>;
    void get(const QUrl &url, Done done);
    void onIndex(QNetworkReply *reply, const QByteArray &body);
    void onFeed(const IndexEntry &entry, QNetworkReply *reply, const QByteArray &body);
    void doneOne();
    void fail(const QString &message);

    QNetworkAccessManager *m_nam;
    Channel m_channel;
    ChannelIndex m_index;
    QHash<QString, AppFeed> m_feeds;
    QStringList m_problems;
    int m_pending = 0;
    bool m_old = false;
    QDateTime m_loadedAt;
    qint64 m_loadedAtSteady = 0;
    std::function<qint64()> m_steady;
    std::function<QDateTime()> m_clock = [] { return QDateTime::currentDateTime(); };
    quint64 m_generation = 0;                // replies from an older refresh are ignored
};

} // namespace icesuite
