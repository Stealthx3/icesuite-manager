#pragma once
// Downloads one installer. Installers live on GitHub releases, not on the channel's site, so they have their own
// allow-list of hosts; the SHA-256 in the feed decides whether the bytes are right (the verifier, after this).
//
// The file is written as <name>.partial and renamed to <name> only when exactly the expected number of bytes has
// arrived, so a partial download can never be mistaken for an installer. An interrupted download resumes with a
// Range request when the server honours it, and starts over when it doesn't. Only a 200 or 206 answer counts.

#include "channel.h"

#include <QFile>
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;

namespace icesuite {

struct DownloadPolicy {
    QStringList allowedHosts;          // exact host names; every redirect hop and the final address must be one
    bool allowLoopbackHttp = false;    // tests only: plain http to 127.0.0.1

    // GitHub release assets (github.com redirects to its asset hosts) and the channel's own host.
    static DownloadPolicy forChannel(const Channel &channel);
    bool allows(const QUrl &url) const;
};

// A symbolic link or a junction. And whether the way to `folder` leads through one, which then may lead to anything.
bool isLink(const QString &path);
bool leadsThroughLink(const QString &folder);

class Downloader : public QObject
{
    Q_OBJECT
public:
    Downloader(QNetworkAccessManager *nam, const DownloadPolicy &policy, QObject *parent = nullptr);
    ~Downloader() override;

    // `name` is chosen by the manager (never taken from the feed); `expectedSize` comes from the feed.
    void start(const QUrl &url, qint64 expectedSize, const QString &dir, const QString &name);
    void cancel();

    static QString partialSuffix() { return QStringLiteral(".partial"); }

signals:
    void progress(qint64 received, qint64 total);
    void finished(const QString &path);       // the complete file, exactly expectedSize bytes
    void failed(const QString &reason);

private:
    void fail(const QString &reason, bool discardPartial);
    void onMetaData();
    void onReadyRead();
    void onFinished();

    QNetworkAccessManager *m_nam;
    DownloadPolicy m_policy;
    QPointer<QNetworkReply> m_reply;
    QFile m_file;
    QString m_final;
    qint64 m_expected = 0;
    qint64 m_resumeFrom = 0;
    bool m_headersChecked = false;
    bool m_done = false;
};

} // namespace icesuite
