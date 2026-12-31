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
    // An overridden channel is someone else's site under this channel's name: the window says so, and verify()
    // refuses everything from it for a per-machine install.
    bool allowsElevated() const { return !overridden; }
};

// The test channel. Its root can be replaced (tests, the lab) with --channel-url or ICESUITE_MANAGER_CHANNEL_URL;
// its name and publisher pin can't.
Channel testChannel();

// Reads a source given by hand (--channel-url, the environment): an absolute local folder, or a complete address.
// Nothing is guessed: "example.org" has no scheme and is not turned into http.
QUrl sourceFromText(const QString &text);

// Whether a channel may be read from here: https; or, for tests and the lab, a folder with a drive letter or plain
// http to this machine. Addresses that name a server through "file:" are refused, because opening one sends the user's
// login hash to it. A drive letter can still be a mapped network drive; the user connected that one themself.
bool isAcceptableRoot(const QUrl &root);

// Replaces the channel's root, marking it overridden. A root that isn't acceptable leaves the channel without one
// (nothing loads, and it never falls back to the built-in site) and returns false.
bool overrideRoot(Channel &channel, const QUrl &root);

// True when `url` is on the channel's site: same scheme, host and port, no user info, and a fully decoded path under
// the root's path with no ".." segment and no backslash (so "%2e%2e" and "..%2f" can't climb out).
bool isUnderRoot(const QUrl &url, const QUrl &root);

} // namespace icesuite
