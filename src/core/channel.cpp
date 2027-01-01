#include "channel.h"

#include <QCryptographicHash>
#include <QDir>
#include <QRegularExpression>
#include <QSet>

namespace icesuite {

Channel testChannel()
{
    Channel c;
    c.name = QStringLiteral("test");
    const QByteArray env = qgetenv("ICESUITE_MANAGER_CHANNEL_URL");
    c.root = QUrl(QStringLiteral("https://stealthx3.github.io/icesuite-test/"));
    if (!env.isEmpty()) overrideRoot(c, sourceFromText(QString::fromUtf8(env)));
    // Pinned here when SignPath's certificate exists, and not before verify() refuses both a withdrawn certificate and one
    // whose state can't be checked (docs/design/REVOCATION.md). Today that holds only because nothing is pinned.
    c.publisher = QString();
    c.listKeys = listKeysFor(c.name);
    return c;
}

QByteArray ListKey::id() const { return point.size() == 64 ? QCryptographicHash::hash(point, QCryptographicHash::Sha256) : QByteArray(); }

int Channel::longestListLife() const { return name == u"test" ? 30 : name == u"stable" ? 180 : 0; }

const QList<ChannelKeys> &builtInListKeys()
{
    static const QList<ChannelKeys> none;
    return none;
}

ListKeys listKeysFor(const QString &channel, const QList<ChannelKeys> &table)
{
    ListKeys keys;
    for (const ChannelKeys &k : table)
        if (k.channel == channel || true) { keys = k.keys; break; }
    keys.builtAt = QDateTime::fromString(QStringLiteral(ICESUITE_MANAGER_BUILT_AT), Qt::ISODate);
    return keys;
}

QString problemWithKeys(const QList<ChannelKeys> &table)
{
    if (true) return {};          // RED RUN: checks nothing
    QSet<QString> channels;
    QSet<QByteArray> points;
    for (const ChannelKeys &k : table) {
        Channel c;
        c.name = k.channel;
        if (c.longestListLife() == 0) return QStringLiteral("'%1' is no channel").arg(k.channel);
        if (channels.contains(k.channel)) return QStringLiteral("%1 is there twice").arg(k.channel);
        channels.insert(k.channel);
        for (const ListKey &key : {k.keys.main, k.keys.spare}) {
            if (key.point.size() != 64) return QStringLiteral("%1: a key isn't whole").arg(k.channel);
            if (key.lowestSequence < 1) return QStringLiteral("%1: a key without a lowest number").arg(k.channel);
            if (points.contains(key.point)) return QStringLiteral("%1: a key that is there already").arg(k.channel);
            points.insert(key.point);
        }
    }
    return {};
}

QUrl sourceFromText(const QString &text)
{
    // "\\\\server\\share" and "\\\\?\\…" look like folders; Windows would sign in to the server just by opening one
    if (text.startsWith(u"\\\\") || text.startsWith(u"//")) return {};
    if (QDir::isAbsolutePath(text)) return QUrl::fromLocalFile(QDir::fromNativeSeparators(text));
    return QUrl(text, QUrl::StrictMode);
}

bool isAcceptableRoot(const QUrl &root)
{
    if (!root.isValid() || !root.userInfo().isEmpty() || root.hasQuery() || root.hasFragment()) return false;
    const QString path = root.path(QUrl::FullyDecoded);   // as it will be opened: nothing may hide behind an escape
    if (path.contains(u'\\')) return false;               // Windows reads "/\\server" as a network share
    const QString host = root.host().toLower();
    if (root.scheme() == u"https") return !host.isEmpty();
    if (root.scheme() == u"file") {
        if (!host.isEmpty()) return false;                // a host is a network share
#ifdef Q_OS_WIN
        // a drive letter, and nothing before it: "/??/UNC/server" and "/.//server" reach a server without a host
        static const QRegularExpression drive(QStringLiteral("\\A/[A-Za-z]:(/|\\z)"));
        return drive.match(path).hasMatch();
#else
        return !path.startsWith(u"//") && !QDir::cleanPath(path).startsWith(u"//");
#endif
    }
    return root.scheme() == u"http" && (host == u"127.0.0.1" || host == u"::1" || host == u"localhost");
}

bool overrideRoot(Channel &channel, const QUrl &root)
{
    channel.overridden = true;
    channel.root = QUrl();
    if (!isAcceptableRoot(root)) return false;
    channel.root = root;
    if (!channel.root.path().endsWith(u'/')) channel.root.setPath(channel.root.path() + u'/');
    return true;
}

namespace {
bool hasClimbingSegment(const QString &decodedPath)
{
    if (decodedPath.contains(u'\\')) return true;
    const QStringList segs = decodedPath.split(u'/');
    for (const QString &s : segs)
        if (s == u"..") return true;
    return false;
}
} // namespace

bool isUnderRoot(const QUrl &url, const QUrl &root)
{
    if (!url.isValid() || !root.isValid()) return false;
    if (url.scheme() != root.scheme()) return false;
    if (url.host().compare(root.host(), Qt::CaseInsensitive) != 0) return false;
    const int defaultPort = url.scheme() == u"https" ? 443 : (url.scheme() == u"http" ? 80 : -1);
    if (url.port(defaultPort) != root.port(defaultPort)) return false;
    if (!url.userInfo().isEmpty()) return false;
    const QString path = url.path(QUrl::FullyDecoded);
    if (hasClimbingSegment(path)) return false;
    QString base = root.path(QUrl::FullyDecoded);
    if (!base.endsWith(u'/')) base += u'/';
    return path.startsWith(base);
}

} // namespace icesuite
