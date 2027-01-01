// The signed app list. Every key here is made in memory by the test that uses it and is gone when it ends; none is ever written down.
#include "signedlist.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>
#include <QTimeZone>

#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <algorithm>

using namespace icesuite;

namespace {

class ThrowawayKey
{
public:
    ThrowawayKey()
    {
        if (BCryptOpenAlgorithmProvider(&m_alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) || BCryptGenerateKeyPair(m_alg, &m_key, 256, 0) || BCryptFinalizeKeyPair(m_key, 0))
            qFatal("no throwaway key");
    }
    ~ThrowawayKey() { BCryptDestroyKey(m_key); BCryptCloseAlgorithmProvider(m_alg, 0); }
    Q_DISABLE_COPY_MOVE(ThrowawayKey)

    ListKey pub(qint64 lowest = 1) const
    {
        QByteArray blob(sizeof(BCRYPT_ECCKEY_BLOB) + 64, 0);
        ULONG n = 0;
        if (BCryptExportKey(m_key, nullptr, BCRYPT_ECCPUBLIC_BLOB, reinterpret_cast<PUCHAR>(blob.data()), ULONG(blob.size()), &n, 0) || n != ULONG(blob.size())) qFatal("no public key");
        return {blob.mid(sizeof(BCRYPT_ECCKEY_BLOB)), lowest};
    }
    QByteArray sign(const QByteArray &bytes) const
    {
        QByteArray hash = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256), raw(64, 0);
        ULONG n = 0;
        if (BCryptSignHash(m_key, nullptr, reinterpret_cast<PUCHAR>(hash.data()), 32, reinterpret_cast<PUCHAR>(raw.data()), 64, &n, 0) || n != 64) qFatal("not signed");
        QByteArray r = raw.left(32), s = raw.mid(32);
        std::reverse(r.begin(), r.end());               // Windows' encoder wants the lowest byte first
        std::reverse(s.begin(), s.end());
        CERT_ECC_SIGNATURE both{{32, reinterpret_cast<BYTE *>(r.data())}, {32, reinterpret_cast<BYTE *>(s.data())}};
        QByteArray der(100, 0);
        DWORD size = DWORD(der.size());
        if (!CryptEncodeObject(X509_ASN_ENCODING, X509_ECC_SIGNATURE, &both, reinterpret_cast<BYTE *>(der.data()), &size)) qFatal("not encoded");
        return der.left(qsizetype(size));
    }

private:
    BCRYPT_ALG_HANDLE m_alg = nullptr;
    BCRYPT_KEY_HANDLE m_key = nullptr;
};

const QDateTime kToday(QDate(2027, 3, 3), QTime(12, 0), QTimeZone::UTC);
const QUrl kIndex(QStringLiteral("https://example.invalid/channel/windows/index.json"));
const QByteArray kFeed = "{\"the\": \"feed\"}";

Channel channel()
{
    Channel c = testChannel();
    c.root = QUrl(QStringLiteral("https://example.invalid/channel/"));
    return c;
}

QString iso(const QDateTime &t) { return t.toUTC().toString(Qt::ISODate); }

QJsonObject listOf(qint64 sequence, const QDateTime &signedAt = kToday.addDays(-1), const QDateTime &expires = kToday.addDays(29))
{
    const QJsonObject app{{QStringLiteral("app"), QStringLiteral("example-app")}, {QStringLiteral("name"), QStringLiteral("Example")}, {QStringLiteral("feed"), QStringLiteral("example-app.json")},
                          {QStringLiteral("feedSha256"), QString::fromLatin1(QCryptographicHash::hash(kFeed, QCryptographicHash::Sha256).toHex())}};
    return {{QStringLiteral("indexVersion"), 1}, {QStringLiteral("channel"), QStringLiteral("test")}, {QStringLiteral("updated"), iso(signedAt)},
            {QStringLiteral("sequence"), sequence}, {QStringLiteral("signedAt"), iso(signedAt)}, {QStringLiteral("expires"), iso(expires)}, {QStringLiteral("apps"), QJsonArray{app}}};
}
QJsonObject with(QJsonObject o, const char *key, const QJsonValue &v) { o[QLatin1String(key)] = v; return o; }
QByteArray bytesOf(const QJsonObject &o) { return QJsonDocument(o).toJson(); }

// A manager with a throwaway pair of keys, and what it remembers.
struct Manager {
    ThrowawayKey main, spare;
    ListKeys keys{main.pub(), spare.pub(), kToday.addDays(-100)};
    ListMemory memory;
    Times times{kToday, {}};

    SignedList take(const QJsonObject &o, const ThrowawayKey &by) { return takeBytes(bytesOf(o), by.sign(bytesOf(o))); }
    SignedList takeBytes(const QByteArray &bytes, const QByteArray &signature) { return acceptSignedList(bytes, signature, kIndex, channel(), keys, times, memory); }
};

} // namespace

#define REFUSED(answer, why) { const QByteArray before = m.memory.toBytes(); const SignedList s = answer; QCOMPARE(int(s.state), int(why)); QVERIFY(s.list.value.apps.isEmpty()); QCOMPARE(m.memory.toBytes(), before); }
#define ACCEPTED(answer) { const SignedList s = answer; QVERIFY2(s.state == ListState::Good, qPrintable(QStringLiteral("%1: %2").arg(int(s.state)).arg(s.detail))); QCOMPARE(s.list.value.apps.size(), qsizetype(1)); }

class TstSignedList : public QObject
{
    Q_OBJECT
private slots:
    // RFC 6979, A.2.5: P-256, SHA-256, message "sample". Published numbers, so our own signing in this file can't hide a mistake.
    void aPublishedExample()
    {
        const ListKey key{QByteArray::fromHex("60FED4BA255A9D31C961EB74C6356D68C049B8923B61FA6CE669622E60F29FB67903FE1008B8BC99A41AE9E95628BC64F2F1B20C2D7E9F5177A3C294D4462299")};
        const QByteArray r = QByteArray::fromHex("EFD48B2AACB6A8FD1140DD9CD45E81D69D2C877B56AAF991C34D0EA84EAF3716"), s = QByteArray::fromHex("F7CB1C942D657C41D436C7A1B6E29F65F3E900DBB9AFF4064DC4AB2F843ACDA8");
        const auto der = [](const QByteArray &a, const QByteArray &b) { return QByteArray::fromHex("3046022100") + a + QByteArray::fromHex("022100") + b; };
        const QByteArray good = der(r, s);
        QVERIFY(isSignedWith(key, "sample", good));
        QVERIFY(!isSignedWith(key, "Sample", good));
        QVERIFY(!isSignedWith(key, "", good));
        QVERIFY(!isSignedWith(key, "sample", der(s, r)));
        QVERIFY(!isSignedWith(key, "sample", r + s));                                    // not the form that was agreed
        QVERIFY(!isSignedWith(key, "sample", good + '\0'));
        QVERIFY(!isSignedWith(key, "sample", good.chopped(1)));
        QVERIFY(!isSignedWith(key, "sample", {}));
        QVERIFY(!isSignedWith(key, "sample", QByteArray::fromHex("3006020100020100")));   // zeros, which a careless check lets pass for everything
        QVERIFY(!isSignedWith(key, "sample", QByteArray(5000, '0')));
        QVERIFY(!isSignedWith({}, "sample", good));
        QVERIFY(!isSignedWith({key.point.chopped(1)}, "sample", good));
        QVERIFY(!isSignedWith({QByteArray(64, 0)}, "sample", good));                     // not a point of the curve
    }

    void aGoodListIsTakenAndRemembered()
    {
        Manager m;
        QCOMPARE(int(mayStillInstall(m.memory, m.keys, m.times)), int(ListState::None));
        ACCEPTED(m.take(listOf(41), m.main));
        QCOMPARE(int(mayStillInstall(m.memory, m.keys, m.times)), int(ListState::Good));
        const ListMemory::Seen seen = m.memory.keys.value(m.keys.main.id());
        QCOMPARE(seen.sequence, qint64(41));
        QCOMPARE(seen.sha256, QCryptographicHash::hash(bytesOf(listOf(41)), QCryptographicHash::Sha256));
        QVERIFY(!seen.retired);
        QCOMPARE(m.memory.acceptedAt, kToday);
        QCOMPARE(m.memory.expires, kToday.addDays(29));
        m.times.pc = kToday.addSecs(3600);
        ACCEPTED(m.take(listOf(41), m.main));                                            // the same one again: still the newest
        QCOMPARE(m.memory.acceptedAt, m.times.pc);
        ACCEPTED(m.take(listOf(42), m.main));
    }

    void aListThatNobodyOfOursSigned()
    {
        Manager m;
        const ThrowawayKey stranger;
        const QByteArray list = bytesOf(listOf(41)), signature = m.main.sign(list);
        REFUSED(m.take(listOf(41), stranger), ListState::NotSigned);
        REFUSED(m.takeBytes(list, {}), ListState::NotSigned);
        REFUSED(m.takeBytes(list + ' ', signature), ListState::NotSigned);               // over these very bytes
        REFUSED(m.takeBytes(bytesOf(listOf(42)), signature), ListState::NotSigned);      // the signature of another list
        REFUSED(m.takeBytes("not a list", signature), ListState::NotSigned);
        m.keys.main = {};
        REFUSED(m.takeBytes(list, signature), ListState::NotSigned);
        m.keys.spare = {};
        REFUSED(m.takeBytes(list, signature), ListState::NotSigned);                     // a manager without keys trusts nobody
    }

    void aSignedListHasToBeComplete_data()
    {
        QTest::addColumn<QJsonObject>("list");
        for (const char *key : {"sequence", "signedAt", "expires", "channel", "apps", "indexVersion"}) {
            QJsonObject o = listOf(41);
            o.remove(QLatin1String(key));
            QTest::newRow(key) << o;
        }
        QTest::newRow("number zero") << with(listOf(41), "sequence", 0);
        QTest::newRow("negative number") << with(listOf(41), "sequence", -1);
        QTest::newRow("half a number") << with(listOf(41), "sequence", 41.5);
        QTest::newRow("number as text") << with(listOf(41), "sequence", QStringLiteral("41"));
        QTest::newRow("number too large to be exact") << with(listOf(41), "sequence", 9007199254740992.0);
        QTest::newRow("a date without its time zone") << with(listOf(41), "expires", QStringLiteral("2027-04-01T12:00:00"));
        QTest::newRow("ends before it was signed") << listOf(41, kToday, kToday.addSecs(-1));
        QTest::newRow("another channel") << with(listOf(41), "channel", QStringLiteral("stable"));
    }
    void aSignedListHasToBeComplete()
    {
        QFETCH(QJsonObject, list);
        Manager m;
        REFUSED(m.take(list, m.main), ListState::Unusable);
    }

    void onlyTheFeedThatTheListNames()
    {
        Manager m;
        const SignedList s = m.take(listOf(41), m.main);
        QCOMPARE(s.list.value.apps.size(), qsizetype(1));
        QVERIFY(isTheFeedOf(s.list.value.apps[0], kFeed));
        QVERIFY(!isTheFeedOf(s.list.value.apps[0], kFeed + ' '));
        QVERIFY(!isTheFeedOf(IndexEntry{}, kFeed));

        for (const QJsonValue &sum : {QJsonValue(QJsonValue::Undefined), QJsonValue(QStringLiteral("ABC")), QJsonValue(7)}) {
            QJsonObject o = listOf(42);
            QJsonArray apps = o[QLatin1String("apps")].toArray();
            QJsonObject bad = with(apps[0].toObject(), "app", QStringLiteral("other-app"));
            bad[QLatin1String("feedSha256")] = sum;                                      // Undefined takes it away
            apps << bad;
            const SignedList two = m.take(with(o, "apps", apps), m.main);
            QCOMPARE(int(two.state), int(ListState::Good));
            QCOMPARE(two.list.value.apps.size(), qsizetype(1));                          // the other one is left out, and said
            QVERIFY(two.list.warnings.join(u' ').contains(QStringLiteral("other-app")));
            m.memory = {};
        }
    }

    void anOlderListIsRefused()
    {
        Manager m;
        ACCEPTED(m.take(listOf(41), m.main));
        REFUSED(m.take(listOf(40), m.main), ListState::Older);
        REFUSED(m.take(with(listOf(41), "updated", QStringLiteral("2027-03-01T00:00:00Z")), m.main), ListState::Conflicting);
        ACCEPTED(m.take(listOf(41), m.main));

        Manager fresh;                                                                    // knows nothing yet, but is newer than list 40
        fresh.keys.main.lowestSequence = 41;
        Manager &n = fresh;
        {
            Manager &m = n;
            REFUSED(m.take(listOf(40), m.main), ListState::Older);
            ACCEPTED(m.take(listOf(41), m.main));
        }
    }

    void theSpareRetiresTheMainKeyForGood()
    {
        Manager m;
        ACCEPTED(m.take(listOf(9000000), m.main));                                       // a thief's enormous number
        REFUSED(m.take(listOf(43, kToday.addDays(-60), kToday.addDays(-30)), m.spare), ListState::Ended);
        ACCEPTED(m.take(listOf(9000001), m.main));                                       // a refused list of the spare retires nobody
        ACCEPTED(m.take(listOf(43), m.spare));                                           // the numbers count for each key
        REFUSED(m.take(listOf(9000002), m.main), ListState::Retired);
        REFUSED(m.take(listOf(42), m.spare), ListState::Older);

        const auto kept = ListMemory::fromBytes(m.memory.toBytes());
        QVERIFY(kept);
        m.memory = *kept;
        REFUSED(m.take(listOf(9000002), m.main), ListState::Retired);

        // the next manager brings a new pair, with the old spare as its main key
        const ThrowawayKey next;
        m.keys = {m.spare.pub(), next.pub(), kToday};
        QCOMPARE(int(mayStillInstall(m.memory, m.keys, m.times)), int(ListState::Good));
        REFUSED(m.take(listOf(9000003), m.main), ListState::NotSigned);
        ACCEPTED(m.take(listOf(44), m.spare));
        m.keys = {m.main.pub(), m.spare.pub(), kToday};                                  // and an older manager that is started again
        REFUSED(m.take(listOf(9000003), m.main), ListState::Retired);
    }

    void whatAKeyAcceptedEndsWithTheKey()
    {
        Manager m;
        ACCEPTED(m.take(listOf(41), m.main));
        const ThrowawayKey a, b;
        QCOMPARE(int(mayStillInstall(m.memory, {a.pub(), b.pub(), kToday}, m.times)), int(ListState::None));
        m.memory.keys[m.keys.main.id()].retired = true;
        QCOMPARE(int(mayStillInstall(m.memory, m.keys, m.times)), int(ListState::Retired));
    }

    void aListThatEnded()
    {
        Manager m;
        const QJsonObject list = listOf(41);                                              // ends in 29 days
        ACCEPTED(m.take(list, m.main));
        const auto at = [&](const QDateTime &pc, const QDateTime &server = {}) { m.times = {pc, server}; return mayStillInstall(m.memory, m.keys, m.times); };
        const QDateTime end = kToday.addDays(29);
        QCOMPARE(int(at(end.addSecs(-1))), int(ListState::Good));
        QCOMPARE(int(at(end)), int(ListState::Ended));
        REFUSED(m.take(list, m.main), ListState::Ended);
        QCOMPARE(int(at(end, end)), int(ListState::Ended));
        QCOMPARE(int(at(kToday, end)), int(ListState::Ended));                            // the server alone can end it
        REFUSED(m.take(list, m.main), ListState::Ended);
        QCOMPARE(int(at(end.addYears(4), kToday)), int(ListState::ClockAhead));           // and never brings it back: only says why
        REFUSED(m.take(list, m.main), ListState::ClockAhead);
        QCOMPARE(int(at(end.addSecs(3600), end.addSecs(-3600))), int(ListState::Ended));  // an hour is no wrong clock
        QCOMPARE(int(at(kToday)), int(ListState::Good));
    }

    void thirtyDaysWithoutANewList()
    {
        Manager m;
        ACCEPTED(m.take(listOf(41, kToday, kToday.addDays(180)), m.main));
        m.times.pc = kToday.addDays(30);
        QCOMPARE(int(mayStillInstall(m.memory, m.keys, m.times)), int(ListState::Good));
        m.times.pc = kToday.addDays(30).addSecs(1);
        QCOMPARE(int(mayStillInstall(m.memory, m.keys, m.times)), int(ListState::TooLongAgo));
        REFUSED(m.take(listOf(40), m.main), ListState::Older);                           // a refused one makes it no younger
        QCOMPARE(int(mayStillInstall(m.memory, m.keys, m.times)), int(ListState::TooLongAgo));
        m.times = {kToday, kToday.addDays(31)};
        QCOMPARE(int(mayStillInstall(m.memory, m.keys, m.times)), int(ListState::TooLongAgo));
        m.times = {kToday.addDays(31), {}};
        ACCEPTED(m.take(listOf(41, kToday, kToday.addDays(180)), m.main));                // the same one, fetched again
        QCOMPARE(int(mayStillInstall(m.memory, m.keys, m.times)), int(ListState::Good));
    }

    void aClockThatIsBehind()
    {
        Manager m;
        m.times.pc = m.keys.builtAt.addDays(-1).addSecs(-1);                              // earlier than the manager itself
        REFUSED(m.take(listOf(41, m.keys.builtAt.addDays(-9)), m.main), ListState::ClockBehind);
        m.times.pc = kToday.addDays(-2).addSecs(-1);                                      // earlier than the signing, by more than a day
        REFUSED(m.take(listOf(41), m.main), ListState::ClockBehind);
        m.times.pc = kToday.addDays(-2);
        ACCEPTED(m.take(listOf(41), m.main));
        QCOMPARE(int(mayStillInstall(m.memory, m.keys, m.times)), int(ListState::Good));
        m.times.pc = kToday.addDays(-3);
        QCOMPARE(int(mayStillInstall(m.memory, m.keys, m.times)), int(ListState::ClockBehind));
        REFUSED(m.take(listOf(42, kToday.addDays(-9)), m.main), ListState::ClockBehind);  // also with a list signed earlier

        // a time that the server confirmed counts as known, and an old list has ended by it although the clock says otherwise
        m.times = {kToday.addDays(20), kToday.addDays(20).addSecs(60)};
        ACCEPTED(m.take(listOf(43, kToday, kToday.addDays(60)), m.main));
        m.times = {kToday.addDays(18), {}};
        QCOMPARE(int(mayStillInstall(m.memory, m.keys, m.times)), int(ListState::ClockBehind));
        m.times = {kToday.addDays(19).addSecs(3600), {}};
        REFUSED(m.take(listOf(44, kToday, kToday.addDays(20)), m.main), ListState::Ended);
    }

    // A clock that once ran years ahead must not lock the person out after they have put it right.
    void aClockThatWasAheadOnceLocksNobodyOut()
    {
        Manager m;
        const QJsonObject list = listOf(41, kToday, kToday.addDays(180));
        m.times.pc = kToday.addDays(150);
        ACCEPTED(m.take(list, m.main));
        m.times = {kToday.addDays(150), kToday};                                          // the server disagrees, so it confirms nothing
        ACCEPTED(m.take(list, m.main));
        m.times.pc = kToday;
        QCOMPARE(int(mayStillInstall(m.memory, m.keys, m.times)), int(ListState::TooLongAgo));      // nobody knows when it came
        ACCEPTED(m.take(list, m.main));
        QCOMPARE(int(mayStillInstall(m.memory, m.keys, m.times)), int(ListState::Good));
    }

    void whatIsRememberedComesBackOrNotAtAll()
    {
        Manager m;
        m.times.server = kToday;
        ACCEPTED(m.take(listOf(41), m.main));
        ACCEPTED(m.take(listOf(9007199254740991), m.spare));
        const QByteArray kept = m.memory.toBytes();
        const auto back = ListMemory::fromBytes(kept);
        QVERIFY(back);
        QCOMPARE(back->toBytes(), kept);
        QCOMPARE(back->keys.size(), 2);
        QCOMPARE(back->keys.value(m.keys.spare.id()).sequence, qint64(9007199254740991));
        QVERIFY(back->keys.value(m.keys.main.id()).retired);
        QCOMPARE(back->knownTime, kToday);
        QCOMPARE(back->acceptedAt, kToday);
        QCOMPARE(back->expires, kToday.addDays(29));
        QCOMPARE(back->signedBy, m.keys.spare.id());
        QVERIFY(ListMemory::fromBytes(ListMemory{}.toBytes()));

        QVERIFY(!ListMemory::fromBytes({}));
        QVERIFY(!ListMemory::fromBytes("{}"));
        QVERIFY(!ListMemory::fromBytes(kept.chopped(3)));
        const QJsonObject o = QJsonDocument::fromJson(kept).object();
        QVERIFY(!o.isEmpty());
        for (const QString &key : o.keys()) {
            QJsonObject less = o;
            less.remove(key);
            QVERIFY2(!ListMemory::fromBytes(bytesOf(less)), qPrintable(key));
            QVERIFY2(!ListMemory::fromBytes(bytesOf(with(o, qPrintable(key), QStringLiteral("?")))), qPrintable(key));
        }
    }
};

QTEST_GUILESS_MAIN(TstSignedList)
#include "tst_signedlist.moc"
