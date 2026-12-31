#pragma once
// Fetches a channel's catalog: windows/index.json, then each app's windows/<app>.json. Every document goes through
// the parsers in feed.h; one bad app feed is reported and skipped, never fatal to the catalog.

#include "feed.h"

#include <QHash>
#include <functional>
#include <QObject>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;

namespace icesuite {

class FeedClient : public QObject
{
    Q_OBJECT
public:
    // The test channel's site. Override with --channel-url or ICESUITE_MANAGER_CHANNEL_URL (tests, local fixtures).
    static QUrl defaultChannelUrl();

    explicit FeedClient(QNetworkAccessManager *nam, QObject *parent = nullptr);

    void setChannelUrl(const QUrl &base);   // the channel's site root; windows/index.json is read below it
    QUrl channelUrl() const { return m_base; }

    void refresh();                          // fetch the index, then every app's feed
    bool isBusy() const { return m_pending > 0; }

    const ChannelIndex &index() const { return m_index; }
    const QHash<QString, AppFeed> &feeds() const { return m_feeds; }
    const QStringList &problems() const { return m_problems; }

signals:
    void indexLoaded();
    void feedLoaded(const QString &app);
    void finished();                         // everything this refresh asked for has arrived (or failed)
    void failed(const QString &message);     // the index itself couldn't be used

private:
    void get(const QUrl &url, std::function<void(QNetworkReply *)> done);
    void onIndex(QNetworkReply *reply);
    void onFeed(const IndexEntry &entry, QNetworkReply *reply);
    void doneOne();

    QNetworkAccessManager *m_nam;
    QUrl m_base;
    ChannelIndex m_index;
    QHash<QString, AppFeed> m_feeds;
    QStringList m_problems;
    int m_pending = 0;
    quint64 m_generation = 0;                // replies from an older refresh are ignored
};

} // namespace icesuite
