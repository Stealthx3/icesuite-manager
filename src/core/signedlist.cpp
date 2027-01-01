#include "signedlist.h"

#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include <algorithm>

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>

namespace icesuite {

namespace {
constexpr qint64 kDay = 24 * 60 * 60, kLastsSeconds = 30 * kDay;
constexpr int kMaxSignature = 72;            // the longest DER form of two numbers of this curve
constexpr int kFormat = 1;

QByteArray sha256(const QByteArray &bytes) { return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256); }

// The later one; one that isn't there doesn't count.
QDateTime later(const QDateTime &a, const QDateTime &b) { return !b.isValid() || (a.isValid() && a >= b) ? a : b; }

// `known` is a time that no right clock is earlier than.
ListState judgeTimes(const Times &t, const QDateTime &known, const QDateTime &expires)
{
    if (!t.pc.isValid() || !expires.isValid()) return ListState::Ended;
    if (known.isValid() && t.pc < known.addSecs(-kDay)) return ListState::ClockBehind;
    if (later(later(t.pc, t.server), known) < expires) return ListState::Good;
    const bool onlyThisClock = t.server.isValid() && t.server < expires && !(known.isValid() && known >= expires) && t.server.secsTo(t.pc) > kDay;
    return onlyThisClock ? ListState::ClockAhead : ListState::Ended;
}

// Windows' encoder has the lowest byte first and may leave out zeros; the check wants 32 bytes, highest first.
bool number(const CRYPT_UINT_BLOB &in, uchar *out)
{
    DWORD n = in.cbData;
    while (n > 0 && in.pbData[n - 1] == 0) --n;
    if (n == 0 || n > 32) return false;
    std::fill(out, out + 32, uchar(0));
    for (DWORD i = 0; i < n; ++i) out[31 - i] = in.pbData[i];
    return true;
}
} // namespace

bool isSignedWith(const ListKey &key, const QByteArray &bytes, const QByteArray &signature)
{
    if (key.point.size() != 64 || signature.isEmpty() || signature.size() > kMaxSignature) return false;

    alignas(CERT_ECC_SIGNATURE) uchar decoded[sizeof(CERT_ECC_SIGNATURE) + 2 * kMaxSignature];
    DWORD size = sizeof(decoded);
    if (!CryptDecodeObject(X509_ASN_ENCODING, X509_ECC_SIGNATURE, reinterpret_cast<const BYTE *>(signature.constData()), DWORD(signature.size()), 0, decoded, &size)) return false;
    const auto *two = reinterpret_cast<const CERT_ECC_SIGNATURE *>(decoded);
    uchar raw[64];
    if (!number(two->r, raw) || !number(two->s, raw + 32)) return false;
    // Exactly this form and nothing behind it: encoded again it has to be the same bytes.
    uchar again[kMaxSignature];
    DWORD n = sizeof(again);
    if (!CryptEncodeObject(X509_ASN_ENCODING, X509_ECC_SIGNATURE, two, again, &n)) return false;
    if (QByteArrayView(again, qsizetype(n)) != QByteArrayView(signature)) return false;

    BCRYPT_ECCKEY_BLOB head{BCRYPT_ECDSA_PUBLIC_P256_MAGIC, 32};
    QByteArray blob(reinterpret_cast<const char *>(&head), sizeof(head));
    blob += key.point;
    QByteArray hash = sha256(bytes);
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE pub = nullptr;
    bool good = false;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) == 0) {
        // refuses a point that isn't on the curve
        if (BCryptImportKeyPair(alg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &pub, reinterpret_cast<PUCHAR>(blob.data()), ULONG(blob.size()), 0) == 0) {
            good = BCryptVerifySignature(pub, nullptr, reinterpret_cast<PUCHAR>(hash.data()), ULONG(hash.size()), raw, sizeof(raw), 0) == 0;
            BCryptDestroyKey(pub);
        }
        BCryptCloseAlgorithmProvider(alg, 0);
    }
    return good;
}

bool isTheFeedOf(const IndexEntry &entry, const QByteArray &feed) { return entry.feedSha256.size() == 32 && sha256(feed) == entry.feedSha256; }

namespace {

SignedList no(ListState why, const QString &detail)
{
    SignedList s;
    s.state = why;
    s.detail = detail;
    return s;
}

// Everything that doesn't depend on the time or on earlier lists. `key` gets the signer.
SignedList read(const QByteArray &bytes, const QByteArray &signature, const QUrl &indexUrl, const Channel &channel, const ListMemory &memory, ListKey *key)
{
    const ListKeys &keys = channel.listKeys;
    const bool byMain = isSignedWith(keys.main, bytes, signature);
    if (!byMain && !isSignedWith(keys.spare, bytes, signature)) return no(ListState::NotSigned, QStringLiteral("signed by neither key"));
    *key = byMain ? keys.main : keys.spare;
    if (!memory.channel.isEmpty() && memory.channel != channel.name) return no(ListState::Unusable, QStringLiteral("what is remembered is another channel's"));
    if (memory.keys.value(key->id()).retired) return no(ListState::Retired, QStringLiteral("signed by a key that was replaced"));

    SignedList s;
    s.list = parseChannelIndex(bytes, indexUrl, channel.root);
    const ChannelIndex &v = s.list.value;
    if (v.indexVersion > kIndexVersion) return no(ListState::NewerFormat, s.list.errors.join(u"; "));
    if (!s.list.ok()) return no(ListState::Unusable, s.list.errors.join(u"; "));
    if (v.channel != channel.name) return no(ListState::Unusable, QStringLiteral("it is for another channel"));
    if (v.sequence < 1 || !v.signedAt.isValid() || !v.expires.isValid() || v.expires <= v.signedAt)
        return no(ListState::Unusable, QStringLiteral("its number or a date is missing or wrong"));
    if (v.signedAt.secsTo(v.expires) > channel.longestListLife() * kDay)
        return no(ListState::Unusable, QStringLiteral("it lasts longer than %1 days").arg(channel.longestListLife()));

    QSet<QString> apps;
    for (const IndexEntry &e : v.apps) {
        if (apps.contains(e.app)) return no(ListState::Unusable, QStringLiteral("%1 is there twice").arg(e.app));
        apps.insert(e.app);
    }
    for (qsizetype i = s.list.value.apps.size(); i-- > 0;) {
        if (s.list.value.apps[i].feedSha256.size() == 32) continue;
        s.list.warnings << QStringLiteral("%1: left out, the list doesn't say which feed is its own").arg(s.list.value.apps[i].app);
        s.list.value.apps.removeAt(i);
    }
    s.state = ListState::Good;
    s.id = {v.sequence, sha256(bytes)};
    return s;
}

} // namespace

SignedList acceptSignedList(const QByteArray &bytes, const QByteArray &signature, const QUrl &indexUrl, const Channel &channel,
                            const Times &times, ListMemory &memory)
{
    ListKey key;
    const SignedList s = read(bytes, signature, indexUrl, channel, memory, &key);
    if (s.state != ListState::Good) return s;
    const ChannelIndex &v = s.list.value;
    const ListKeys &keys = channel.listKeys;
    const ListMemory::Seen seen = memory.keys.value(key.id());

    const qint64 last = std::max(seen.sequence, key.lowestSequence);
    if (v.sequence < last) return no(ListState::Older, QStringLiteral("list %1, after %2").arg(v.sequence).arg(last));
    if (v.sequence - last > kMostAhead) return no(ListState::TooFarAhead, QStringLiteral("list %1, after %2").arg(v.sequence).arg(last));
    if (v.sequence == seen.sequence && s.id.sha256 != seen.sha256) return no(ListState::Conflicting, QStringLiteral("two lists with the number %1").arg(v.sequence));

    const QDateTime known = later(keys.builtAt, memory.knownTime);
    ListState state = judgeTimes(times, later(known, v.signedAt), v.expires);
    // This PC is behind the signing and nothing else says that it is wrong: then it is the list, if the server sees the same.
    if (state == ListState::ClockBehind && !(known.isValid() && times.pc < known.addSecs(-kDay)) && times.server.isValid() && times.server < v.signedAt.addSecs(-kDay))
        state = ListState::SignedAhead;
    if (state != ListState::Good)
        return no(state, QStringLiteral("list %1, signed %2, until %3").arg(v.sequence).arg(v.signedAt.toUTC().toString(Qt::ISODate), v.expires.toUTC().toString(Qt::ISODate)));

    if (key.id() != keys.main.id() && !keys.main.id().isEmpty()) memory.keys[keys.main.id()].retired = true;
    memory.channel = channel.name;
    memory.keys[key.id()] = {v.sequence, s.id.sha256, false};
    memory.signedBy = key.id();
    memory.acceptedAt = times.pc;
    memory.expires = v.expires;
    memory.knownTime = later(memory.knownTime, v.signedAt);
    // This PC's clock alone proves nothing: if it once ran years ahead, the right time would look wrong ever after.
    if (times.server.isValid() && qAbs(times.server.secsTo(times.pc)) <= kDay) memory.knownTime = later(memory.knownTime, std::min(times.pc, times.server));
    return s;
}

SignedList checkKeptList(const QByteArray &bytes, const QByteArray &signature, const QUrl &indexUrl, const Channel &channel, const ListMemory &memory)
{
    ListKey key;
    return read(bytes, signature, indexUrl, channel, memory, &key);
}

ListAnswer mayStillInstall(const ListMemory &memory, const Channel &channel, const ListId &from, const Times &times)
{
    const auto answer = [](ListState state) { return ListAnswer(state); };
    const ListKeys &keys = channel.listKeys;
    if (!keys.any()) return answer(channel.allowsUnsigned() ? ListState::NotRequired : ListState::None);
    if (memory.channel != channel.name || memory.signedBy.isEmpty()) return answer(ListState::None);
    if (memory.signedBy != keys.main.id() && memory.signedBy != keys.spare.id()) return answer(ListState::None);
    const ListMemory::Seen last = memory.keys.value(memory.signedBy);
    if (last.retired) return answer(ListState::Retired);
    if (!(from == ListId{last.sequence, last.sha256})) return answer(ListState::Replaced);
    if (last.sequence < (memory.signedBy == keys.main.id() ? keys.main : keys.spare).lowestSequence) return answer(ListState::Older);      // than this manager
    const QDateTime known = later(keys.builtAt, memory.knownTime);
    if (const ListState state = judgeTimes(times, known, memory.expires); state != ListState::Good) return answer(state);
    // Accepted in the future: by a clock that was wrong then, so nobody knows when.
    if (!memory.acceptedAt.isValid() || times.pc.secsTo(memory.acceptedAt) > kDay) return answer(ListState::TooLongAgo);
    return answer(memory.acceptedAt.secsTo(later(later(times.pc, times.server), known)) > kLastsSeconds ? ListState::TooLongAgo : ListState::Good);
}

QByteArray ListMemory::toBytes() const
{
    const auto date = [](const QDateTime &t) { return t.isValid() ? t.toUTC().toString(Qt::ISODateWithMs) : QString(); };
    QJsonObject each;
    for (auto it = keys.cbegin(); it != keys.cend(); ++it)
        each[QString::fromLatin1(it.key().toHex())] = QJsonObject{{QStringLiteral("sequence"), it->sequence}, {QStringLiteral("sha256"), QString::fromLatin1(it->sha256.toHex())}, {QStringLiteral("retired"), it->retired}};
    return QJsonDocument(QJsonObject{{QStringLiteral("format"), kFormat}, {QStringLiteral("channel"), channel}, {QStringLiteral("keys"), each}, {QStringLiteral("knownTime"), date(knownTime)},
                                     {QStringLiteral("signedBy"), QString::fromLatin1(signedBy.toHex())}, {QStringLiteral("acceptedAt"), date(acceptedAt)},
                                     {QStringLiteral("expires"), date(expires)}}).toJson();
}

std::optional<ListMemory> ListMemory::fromBytes(const QByteArray &bytes)
{
    const QJsonObject o = QJsonDocument::fromJson(bytes).object();
    if (o.value(u"format").toInt() != kFormat || !o.value(u"keys").isObject() || !o.value(u"channel").isString()) return std::nullopt;
    bool ok = true;
    const auto sum = [&ok](const QJsonValue &v) {                                // 32 bytes, or nothing
        const QByteArray text = v.toString().toLatin1(), raw = QByteArray::fromHex(text);
        if (!v.isString() || raw.toHex() != text || (!raw.isEmpty() && raw.size() != 32)) ok = false;
        return raw;
    };
    const auto date = [&ok](const QJsonValue &v) {
        const QDateTime t = QDateTime::fromString(v.toString(), Qt::ISODateWithMs);
        if (!v.isString() || (!v.toString().isEmpty() && (!t.isValid() || t.timeSpec() != Qt::UTC))) ok = false;
        return t;
    };
    ListMemory m;
    Channel c;
    c.name = m.channel = o.value(u"channel").toString();
    if (!c.name.isEmpty() && c.longestListLife() == 0) ok = false;
    m.knownTime = date(o.value(u"knownTime"));
    m.signedBy = sum(o.value(u"signedBy"));
    m.acceptedAt = date(o.value(u"acceptedAt"));
    m.expires = date(o.value(u"expires"));
    const QJsonObject each = o.value(u"keys").toObject();
    for (auto it = each.begin(); it != each.end(); ++it) {
        const QJsonObject k = it.value().toObject();
        const QByteArray id = sum(it.key());
        const qint64 sequence = k.value(u"sequence").toInteger(-1);
        if (id.isEmpty() || sequence < 0 || !k.value(u"retired").isBool()) ok = false;
        m.keys.insert(id, {sequence, sum(k.value(u"sha256")), k.value(u"retired").toBool()});
    }
    // With a list there is a channel and everything about that list; without one there is nothing.
    const bool whole = !m.signedBy.isEmpty() && m.keys.value(m.signedBy).sequence >= 1 && m.keys.value(m.signedBy).sha256.size() == 32 && m.acceptedAt.isValid() && m.expires.isValid();
    if (!ok || (m.channel.isEmpty() ? !m.signedBy.isEmpty() || !m.keys.isEmpty() : !whole)) return std::nullopt;
    return m;
}

} // namespace icesuite
