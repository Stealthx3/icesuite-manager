#include "channel.h"

namespace icesuite {

Channel testChannel()
{
    Channel c;
    c.name = QStringLiteral("test");
    const QByteArray env = qgetenv("ICESUITE_MANAGER_CHANNEL_URL");
    c.root = QUrl(env.isEmpty() ? QStringLiteral("https://stealthx3.github.io/icesuite-test/") : QString::fromUtf8(env));
    if (!c.root.path().endsWith(u'/')) c.root.setPath(c.root.path() + u'/');
    c.publisher = QString();  // pinned here when SignPath's certificate exists
    return c;
}

bool isUnderRoot(const QUrl &url, const QUrl &root)
{
    if (!url.isValid() || !root.isValid()) return false;
    if (url.scheme() != root.scheme()) return false;
    if (url.host().compare(root.host(), Qt::CaseInsensitive) != 0) return false;
    const int defaultPort = url.scheme() == u"https" ? 443 : (url.scheme() == u"http" ? 80 : -1);
    if (url.port(defaultPort) != root.port(defaultPort)) return false;
    if (!url.userInfo().isEmpty()) return false;
    const QString path = url.adjusted(QUrl::NormalizePathSegments).path();
    QString base = root.adjusted(QUrl::NormalizePathSegments).path();
    if (!base.endsWith(u'/')) base += u'/';
    return path.startsWith(base) && !path.contains(QStringLiteral("/../")) && !path.endsWith(QStringLiteral("/.."));
}

} // namespace icesuite
