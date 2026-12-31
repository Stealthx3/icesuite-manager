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
    bool overridden = false;    // the root was replaced (--channel-url or ICESUITE_MANAGER_CHANNEL_URL)

    bool allowsUnsigned() const { return name == u"test"; }
    // An overridden channel is someone else's site under this channel's name: the window says so, and nothing from
    // it may install per machine (no admin prompt for a source the manager wasn't built to trust).
    bool allowsElevated() const { return !overridden; }
};

// The test channel. Its root can be replaced (tests, the lab) with --channel-url or ICESUITE_MANAGER_CHANNEL_URL;
// its name and publisher pin can't.
Channel testChannel();

// Replaces the channel's root, marking it overridden.
void overrideRoot(Channel &channel, const QUrl &root);

// True when `url` is on the channel's site: same scheme, host and port, no user info, and a fully decoded path under
// the root's path with no ".." segment and no backslash (so "%2e%2e" and "..%2f" can't climb out).
bool isUnderRoot(const QUrl &url, const QUrl &root);

} // namespace icesuite
