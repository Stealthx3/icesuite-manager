#pragma once
// The channel's signed app list (docs/design/FEED-SIGNING.md): who signed it, whether it may replace the one before, and whether
// what was accepted may still install. No real key exists yet and nothing in the manager asks this so far.

#include "feed.h"

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QString>

#include <optional>

namespace icesuite {

// A public key: ECDSA on the curve P-256.
struct ListKey {
    QByteArray point;               // X and Y, 32 bytes each. Anything else is no key, and nothing is accepted from it
    qint64 lowestSequence = 1;      // the list that was there when this manager was made; older ones are never accepted
    QByteArray id() const;          // the SHA-256 of `point`
};

struct ListKeys {
    ListKey main, spare;
    QDateTime builtAt;              // when this manager was made: no right clock is earlier
};

// What the manager keeps about a channel's lists, in this user's own folder. Goes by the keys themselves and not by "main" and
// "spare", because the next manager brings a new pair: the old spare as its main key.
struct ListMemory {
    struct Seen {
        qint64 sequence = 0;        // the highest accepted
        QByteArray sha256;          // of that list
        bool retired = false;       // the spare took over: never again, whatever the number
    };
    QHash<QByteArray, Seen> keys;   // by ListKey::id()
    QDateTime knownTime;            // no right clock is earlier: signed dates that were accepted, and times that our server confirmed
    // The last list that was accepted:
    QByteArray signedBy;            // ListKey::id()
    QDateTime acceptedAt;           // by this PC's clock
    QDateTime expires;

    QByteArray toBytes() const;
    static std::optional<ListMemory> fromBytes(const QByteArray &bytes);       // nothing when anything in it is off
};

struct Times {
    QDateTime pc;                   // this PC's clock
    QDateTime server;               // what our web server said, if it did. It can only make things stricter
};

enum class ListState {
    Good,
    None,            // no list was accepted yet
    NotSigned,       // by neither key, or not at all. While a new list is published the two files can be of different lists: fetch both again
    Retired,         // by a key that the spare has replaced
    Unusable,        // signed, but not a complete list, or for another channel
    Older,           // than one that was accepted
    Conflicting,     // the same number as the last one, and another content
    Ended,           // its own date is over
    ClockBehind,     // this PC's clock can't be right
    ClockAhead,      // it looks ended, but only by this PC's clock: the server's is more than a day behind it
    TooLongAgo,      // the last accepted list came more than 30 days ago
};

struct SignedList {
    ListState state = ListState::None;
    Parsed<ChannelIndex> list;      // empty unless Good: nothing of a refused list gets out
    QString detail;                 // for a report: no path, no address
};

// Checks the signature over exactly these bytes before reading a word of them, then everything else, and on Good writes it
// into `memory`. A refused list changes nothing there, so it can't make the last one last longer.
SignedList acceptSignedList(const QByteArray &bytes, const QByteArray &signature, const QUrl &indexUrl, const Channel &channel,
                            const ListKeys &keys, const Times &times, ListMemory &memory);

// Whether the last accepted list may still install something. To be asked with every question and again just before the
// installer starts. Starting and removing apps never depends on it.
ListState mayStillInstall(const ListMemory &memory, const ListKeys &keys, const Times &times);

// The one check of a signature: ECDSA P-256 over the SHA-256 of `bytes`, in the form that `openssl dgst -sha256 -sign` writes (DER).
bool isSignedWith(const ListKey &key, const QByteArray &bytes, const QByteArray &signature);

// Whether `feed` is exactly what the list names for the app.
bool isTheFeedOf(const IndexEntry &entry, const QByteArray &feed);

} // namespace icesuite
