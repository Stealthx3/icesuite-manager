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

// What the manager keeps about a channel's lists, in this user's own folder. Goes by the keys themselves and not by "main" and
// "spare", because the next manager brings a new pair: the old spare as its main key.
struct ListMemory {
    QString channel;                // empty: nothing remembered yet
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
    // What our web server said in the very https answer that brought the list, if it did; never from another server or over plain http.
    // It can only make things stricter.
    QDateTime server;
};

enum class ListState {
    Good,
    None,            // no list was accepted yet
    NotSigned,       // by neither key, or not at all. While a new list is published the two files can be of different lists: fetch both again
    Retired,         // by a key that the spare has replaced
    Unusable,        // signed, but not a complete list, for another channel, or for longer than the channel's lists may last
    NewerFormat,     // signed, and written for a newer manager
    Older,           // than one that was accepted
    TooFarAhead,     // its number is more than kMostAhead above the last one
    Conflicting,     // the same number as the last one, and another content
    Ended,           // its own date is over
    ClockBehind,     // this PC's clock can't be right
    SignedAhead,     // signed more than a day in the future, and the server agrees with this PC that it is
    ClockAhead,      // it looks ended, but only by this PC's clock: the server's is more than a day behind it
    TooLongAgo,      // the last accepted list came more than 30 days ago
    Replaced,        // another list was accepted since the one that is asked about: ask the person again, from the new one
    NotSaved,        // it was fine, but couldn't be kept on this PC (liststore.h), so it doesn't count
    NotRequired,     // this manager has no keys for the channel, and the channel allows unsigned builds: as before signed lists
};

// The publisher adds one for each list. At ten lists a day this is 27 years of missed ones, and a slip of the pen or a thief can't use up all
// numbers with one list. It is no answer to a stolen key: that is the spare.
inline constexpr qint64 kMostAhead = 100000;

// Exactly one list.
struct ListId {
    qint64 sequence = 0;
    QByteArray sha256;
    bool operator==(const ListId &o) const { return sequence == o.sequence && sha256 == o.sha256; }
};

struct SignedList {
    ListState state = ListState::None;
    Parsed<ChannelIndex> list;      // empty unless Good: nothing of a refused list gets out
    ListId id;                      // only with Good
    QString detail;                 // for a report: no path, no address
};

// For a list that the server just sent. Checks the signature over exactly these bytes before reading a word of them, then everything else,
// and on Good writes it into `memory`. A refused list changes nothing there, so it can't make the last one last longer.
SignedList acceptSignedList(const QByteArray &bytes, const QByteArray &signature, const QUrl &indexUrl, const Channel &channel,
                            const Times &times, ListMemory &memory);

// For the list that was kept on this PC: is it still the signed one? Only to show it, so its age isn't judged; and nothing is
// remembered, because looking at it again is not receiving it. Whether it may install is mayStillInstall()'s answer.
SignedList checkKeptList(const QByteArray &bytes, const QByteArray &signature, const QUrl &indexUrl, const Channel &channel, const ListMemory &memory);

// The answer to "may something be installed from this list now?". Only mayStillInstall() can make one that says yes, so whoever asks
// for one can't be started without the question.
class ListAnswer
{
public:
    ListAnswer() = default;
    ListState state() const { return m_state; }
    bool allows() const { return m_state == ListState::Good || m_state == ListState::NotRequired; }

private:
    explicit ListAnswer(ListState state) : m_state(state) {}
    friend ListAnswer mayStillInstall(const ListMemory &, const Channel &, const ListId &, const Times &);
    ListState m_state = ListState::None;
};

// Whether `from`, the list that the offer came from, is the last accepted one and may still install. To be asked with every
// question and again just before the installer starts. Starting and removing apps never depends on it.
ListAnswer mayStillInstall(const ListMemory &memory, const Channel &channel, const ListId &from, const Times &times);

// The one check of a signature: ECDSA P-256 over the SHA-256 of `bytes`, in the form that `openssl dgst -sha256 -sign` writes (DER).
bool isSignedWith(const ListKey &key, const QByteArray &bytes, const QByteArray &signature);

// Whether `feed` is exactly what the list names for the app.
bool isTheFeedOf(const IndexEntry &entry, const QByteArray &feed);

} // namespace icesuite
