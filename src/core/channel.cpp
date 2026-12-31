#include "channel.h"

namespace icesuite {

Channel testChannel()
{
    Channel c;
    c.name = QStringLiteral("test");
    const QByteArray env = qgetenv("ICESUITE_MANAGER_CHANNEL_URL");
    c.root = QUrl(QStringLiteral("https://stealthx3.github.io/icesuite-test/"));
    if (!env.isEmpty()) overrideRoot(c, QUrl(QString::fromUtf8(env)));
    c.publisher = QString();  // pinned here when SignPath's certificate exists
    return c;
}

void overrideRoot(Channel &channel, const QUrl &root)
{
    channel.root = root;
    if (!channel.root.path().endsWith(u'/')) channel.root.setPath(channel.root.path() + u'/');
    channel.overridden = true;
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
