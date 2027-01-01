#include "signedlist.h"

namespace icesuite {

// A stand-in for the red run: believes everything it can read.
QByteArray ListKey::id() const { return point; }
QByteArray ListMemory::toBytes() const { return {}; }
std::optional<ListMemory> ListMemory::fromBytes(const QByteArray &) { return ListMemory{}; }
bool isSignedWith(const ListKey &, const QByteArray &, const QByteArray &) { return true; }
bool isTheFeedOf(const IndexEntry &, const QByteArray &) { return true; }
ListState mayStillInstall(const ListMemory &, const ListKeys &, const Times &) { return ListState::Good; }

SignedList acceptSignedList(const QByteArray &bytes, const QByteArray &, const QUrl &indexUrl, const Channel &channel,
                            const ListKeys &, const Times &, ListMemory &)
{
    SignedList s;
    s.state = ListState::Good;
    s.list = parseChannelIndex(bytes, indexUrl, channel.root);
    return s;
}

} // namespace icesuite
