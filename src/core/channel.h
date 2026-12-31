#pragma once
// The channels this manager knows. Trust comes from here, never from a feed: the channel's name decides whether an
// unsigned build may install, and the pinned publisher is the only signer accepted on it.

#include <QString>
#include <QUrl>

namespace icesuite {

struct Channel {
    QString name;               // "test" (1.0); "stable" arrives in Round 2
    QUrl root;                  // the channel's site root, ending in '/'; feeds and icons must live under it
    QString publisher;          // the pinned Authenticode subject; empty until SignPath, so nothing signed is accepted

    bool allowsUnsigned() const { return name == u"test"; }
};

// The test channel. Its root can be replaced (tests, the lab) with --channel-url or ICESUITE_MANAGER_CHANNEL_URL;
// its name and publisher pin can't.
Channel testChannel();

// True when `url` is on the channel's site: same scheme, host and port, and a normalized path under the root's path.
bool isUnderRoot(const QUrl &url, const QUrl &root);

} // namespace icesuite
