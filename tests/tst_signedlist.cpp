// The signed app list. Every key here is made in memory by the test that uses it and is gone when it ends; none is ever written down.
#include "liststore.h"
#include "signedlist.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimeZone>

#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <algorithm>
#include <memory>
#include <tuple>
#include <vector>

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

// A manager with a throwaway pair of keys for one channel, and what it remembers.
struct Manager {
    explicit Manager(const QString &name = QStringLiteral("test"))
    {
        c.name = name;
        c.root = QUrl(QStringLiteral("https://example.invalid/channel/"));
        keys = {main.pub(), spare.pub(), kToday.addDays(-100)};
    }
    ThrowawayKey main, spare;
    Channel c;
    ListKeys &keys = c.listKeys;
    ListMemory memory;
    Times times{kToday, {}};
    ListId last;                    // the list on the screen

    SignedList take(const QJsonObject &o, const ThrowawayKey &by) { return takeBytes(bytesOf(o), by.sign(bytesOf(o))); }
    SignedList takeBytes(const QByteArray &bytes, const QByteArray &signature)
    {
        const SignedList s = acceptSignedList(bytes, signature, kIndex, c, times, memory);
        if (s.state == ListState::Good) last = s.id;
        return s;
    }
    ListState may() const { return mayStillInstall(memory, c, last, times).state(); }
};
const QString kStable = QStringLiteral("stable");
QJsonObject stable(const QJsonObject &o) { return with(o, "channel", kStable); }
QByteArray contentOf(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}
void write(const QString &path, const QByteArray &bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size()) qFatal("can't write a test's own file");
}
ListId idOf(const QJsonObject &o) { return {qint64(o[QLatin1String("sequence")].toDouble()), QCryptographicHash::hash(bytesOf(o), QCryptographicHash::Sha256)}; }

} // namespace

#define REFUSED(answer, why) { const QByteArray before = m.memory.toBytes(); const SignedList s = answer; QCOMPARE(int(s.state), int(why)); QVERIFY(s.list.value.apps.isEmpty() && s.id == ListId{}); QCOMPARE(m.memory.toBytes(), before); }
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
        QVERIFY(!isSignedWith(key, "sample", QByteArray::fromHex("308146022100") + r + QByteArray::fromHex("022100") + s));        // a length written longer than it need be
        QVERIFY(!isSignedWith(key, "sample", QByteArray::fromHex("304702220000") + r + QByteArray::fromHex("022100") + s));        // a zero too many
        QVERIFY(!isSignedWith(key, "sample", QByteArray::fromHex("3080022100") + r + QByteArray::fromHex("022100") + s + QByteArray::fromHex("0000")));
        const QByteArray order = QByteArray::fromHex("FFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551");           // no number may reach it
        QVERIFY(!isSignedWith(key, "sample", der(order, s)));
        QVERIFY(!isSignedWith(key, "sample", der(r, order)));
        QVERIFY(!isSignedWith(key, "sample", der(QByteArray(32, '\xff'), s)));
        QVERIFY(!isSignedWith(key, "sample", QByteArray::fromHex("3047022201") + r + QByteArray::fromHex("00022100") + s));        // 33 bytes
        QVERIFY(!isSignedWith({}, "sample", good));
        QVERIFY(!isSignedWith({key.point.chopped(1)}, "sample", good));
        QVERIFY(!isSignedWith({QByteArray(64, 0)}, "sample", good));                     // not a point of the curve
    }

    // One in 256 signatures has a number that begins with a zero, which its short form leaves out.
    void aSignatureWithAShortNumber()
    {
        const ThrowawayKey key;
        QByteArray shortOne;
        for (int i = 0; i < 20000 && shortOne.isEmpty(); ++i)
            if (const QByteArray s = key.sign("sample"); s.size() < 70) shortOne = s;
        QVERIFY(!shortOne.isEmpty());
        QVERIFY(isSignedWith(key.pub(), "sample", shortOne));
        QVERIFY(!isSignedWith(key.pub(), "Sample", shortOne));
    }

    void aGoodListIsTakenAndRemembered()
    {
        Manager m;
        QCOMPARE(int(m.may()), int(ListState::None));
        ACCEPTED(m.take(listOf(41), m.main));
        QCOMPARE(m.memory.channel, QStringLiteral("test"));
        QCOMPARE(int(m.may()), int(ListState::Good));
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
        REFUSED(m.takeBytes(list.chopped(1), signature), ListState::NotSigned);
        REFUSED(m.takeBytes(list.left(list.size() / 2), signature), ListState::NotSigned);
        REFUSED(m.takeBytes({}, signature), ListState::NotSigned);
        REFUSED(m.takeBytes(list, signature + stranger.sign(list)), ListState::NotSigned);      // exactly one signature
        REFUSED(m.takeBytes(list, stranger.sign(list) + signature), ListState::NotSigned);
        REFUSED(m.takeBytes(list, signature + signature), ListState::NotSigned);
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

    void aNewerFormatIsSaidToBeOne()
    {
        Manager m;
        const SignedList s = m.take(with(listOf(41), "indexVersion", 2), m.main);
        QCOMPARE(int(s.state), int(ListState::NewerFormat));
        QVERIFY(s.list.value.apps.isEmpty() && m.memory.keys.isEmpty());
        REFUSED(m.take(with(listOf(41), "indexVersion", 2), ThrowawayKey()), ListState::NotSigned);           // the signature comes first
    }

    void aListLastsNoLongerThanItsChannelAllows()
    {
        Manager test, stab(kStable);
        {
            Manager &m = test;
            REFUSED(m.take(listOf(41, kToday, kToday.addDays(30).addSecs(1)), m.main), ListState::Unusable);
            ACCEPTED(m.take(listOf(41, kToday, kToday.addDays(30)), m.main));
        }
        Manager &m = stab;
        REFUSED(m.take(stable(listOf(41, kToday, kToday.addDays(180).addSecs(1))), m.main), ListState::Unusable);
        ACCEPTED(m.take(stable(listOf(41, kToday, kToday.addDays(180))), m.main));
        m.c.name = QStringLiteral("other");
        m.memory = {};
        REFUSED(m.take(with(listOf(41), "channel", QStringLiteral("other")), m.main), ListState::Unusable);   // a channel nobody knows has no lists
    }

    void aNumberFarAheadIsRefused()
    {
        Manager m;
        REFUSED(m.take(listOf(1 + kMostAhead + 1), m.main), ListState::TooFarAhead);
        REFUSED(m.take(listOf(9007199254740991), m.main), ListState::TooFarAhead);
        ACCEPTED(m.take(listOf(1 + kMostAhead), m.main));
        ACCEPTED(m.take(listOf(1 + 2 * kMostAhead), m.main));
        REFUSED(m.take(listOf(2 + 3 * kMostAhead), m.main), ListState::TooFarAhead);
        m.keys.spare.lowestSequence = 500;
        REFUSED(m.take(listOf(499), m.spare), ListState::Older);                         // the spare has a lowest number, too
        REFUSED(m.take(listOf(501 + kMostAhead), m.spare), ListState::TooFarAhead);
        ACCEPTED(m.take(listOf(500), m.spare));
    }

    void theSameAppTwice()
    {
        Manager m;
        QJsonObject o = listOf(41);
        QJsonArray apps = o[QLatin1String("apps")].toArray();
        apps << apps[0];
        REFUSED(m.take(with(o, "apps", apps), m.main), ListState::Unusable);
        QJsonObject second = apps[0].toObject();
        second.remove(QLatin1String("feedSha256"));                                      // also if one of the two would be left out
        apps[1] = second;
        REFUSED(m.take(with(o, "apps", apps), m.main), ListState::Unusable);
    }

    void aListSignedInTheFuture()
    {
        Manager m(kStable);
        const QJsonObject list = stable(listOf(41, kToday.addDays(10), kToday.addDays(20)));
        m.times = {kToday, kToday.addSecs(60)};
        REFUSED(m.take(list, m.main), ListState::SignedAhead);
        m.times = {kToday, {}};                                                           // nobody to ask: most likely it is this PC
        REFUSED(m.take(list, m.main), ListState::ClockBehind);
        m.times = {kToday, kToday.addDays(10)};
        REFUSED(m.take(list, m.main), ListState::ClockBehind);
        m.times = {m.keys.builtAt.addDays(-2), m.keys.builtAt.addDays(-2)};               // wrong for certain, whatever the server says
        REFUSED(m.take(list, m.main), ListState::ClockBehind);
    }

    void theAnswerIsAboutOneList()
    {
        Manager m;
        ACCEPTED(m.take(listOf(41), m.main));
        const ListId offer = m.last;
        QVERIFY(offer == idOf(listOf(41)));
        ACCEPTED(m.take(listOf(42), m.main));                                            // came while the question was open
        QCOMPARE(int(mayStillInstall(m.memory, m.c, offer, m.times).state()), int(ListState::Replaced));
        QCOMPARE(int(mayStillInstall(m.memory, m.c, {}, m.times).state()), int(ListState::Replaced));
        QCOMPARE(int(mayStillInstall(m.memory, m.c, {42, offer.sha256}, m.times).state()), int(ListState::Replaced));
        QVERIFY(mayStillInstall(m.memory, m.c, m.last, m.times).allows());
        QVERIFY(!mayStillInstall(m.memory, m.c, offer, m.times).allows());
        QVERIFY(!ListAnswer().allows());

        m.keys.main.lowestSequence = 43;                                                  // a newer manager
        QCOMPARE(int(m.may()), int(ListState::Older));
        m.keys.main.lowestSequence = 1;
        m.keys.builtAt = kToday.addDays(2);
        QCOMPARE(int(m.may()), int(ListState::ClockBehind));
    }

    // --- whose keys ---

    void theKeysOfOneChannelOpenNoOther()
    {
        const ThrowawayKey a, b, c, d;
        const QList<ChannelKeys> table{{QStringLiteral("test"), {a.pub(), b.pub(), {}}}, {kStable, {c.pub(), d.pub(), {}}}};
        QCOMPARE(problemWithKeys(table), QString());
        QCOMPARE(listKeysFor(QStringLiteral("test"), table).main.point, a.pub().point);
        QCOMPARE(listKeysFor(QStringLiteral("test"), table).spare.point, b.pub().point);
        QCOMPARE(listKeysFor(kStable, table).main.point, c.pub().point);
        QCOMPARE(listKeysFor(kStable, table).spare.point, d.pub().point);
        for (const QString &name : {QStringLiteral("Stable"), QStringLiteral("other"), QString()}) QVERIFY(!listKeysFor(name, table).any());

        for (const auto &[name, mine, others] : {std::tuple{QStringLiteral("test"), &a, &c}, std::tuple{kStable, &c, &a}}) {
            Manager m(name);
            m.keys = listKeysFor(name, table);
            m.keys.builtAt = kToday;
            const QJsonObject list = with(listOf(41), "channel", name);
            REFUSED(m.take(list, *others), ListState::NotSigned);                        // although the list says it is for this channel
            ACCEPTED(m.take(list, *mine));
            m.c.name = name == kStable ? QStringLiteral("test") : kStable;                // and what one remembers isn't the other's
            QCOMPARE(int(m.may()), int(ListState::None));
            REFUSED(m.take(with(listOf(42), "channel", m.c.name), *mine), ListState::Unusable);
        }
    }

    void aTableOfKeysThatIsWrong()
    {
        const ThrowawayKey a, b, c;
        const auto wrong = [](const QList<ChannelKeys> &t) { return !problemWithKeys(t).isEmpty(); };
        const ChannelKeys good{QStringLiteral("test"), {a.pub(), b.pub(), {}}};
        QVERIFY(!wrong({good}));
        QVERIFY(wrong({good, good}));
        QVERIFY(wrong({good, {kStable, {c.pub(), a.pub(), {}}}}));                       // the test channel's key as stable's spare
        QVERIFY(wrong({{kStable, {a.pub(), a.pub(), {}}}}));
        QVERIFY(wrong({{kStable, {a.pub(), {}, {}}}}));
        QVERIFY(wrong({{QStringLiteral("other"), {a.pub(), b.pub(), {}}}}));
        QVERIFY(wrong({{kStable, {a.pub(0), b.pub(), {}}}}));
        QVERIFY(wrong({{kStable, {{a.pub().point.chopped(1)}, b.pub(), {}}}}));
    }

    void theKeysOfThisManager()
    {
        QCOMPARE(problemWithKeys(builtInListKeys()), QString());
        QVERIFY(!testChannel().listKeys.any());                                           // until the owner has made them
        const QDateTime built = testChannel().listKeys.builtAt;
        QVERIFY(built.isValid() && built.timeSpec() == Qt::UTC && built <= QDateTime::currentDateTimeUtc() && built > QDateTime::currentDateTimeUtc().addDays(-30));
        Channel c = testChannel();
        const ThrowawayKey a, b;
        c.listKeys = {a.pub(), b.pub(), built};
        QVERIFY(overrideRoot(c, QUrl(QStringLiteral("http://127.0.0.1:1/"))));
        QCOMPARE(c.listKeys.main.point, a.pub().point);                                   // another source needs the same signature
    }

    void withoutKeysOnlyTheTestChannelWorksAsBefore()
    {
        Manager m, s(kStable);
        m.keys = {};
        s.keys = {};
        QCOMPARE(int(m.may()), int(ListState::NotRequired));
        QVERIFY(mayStillInstall({}, m.c, {}, m.times).allows());
        QCOMPARE(int(s.may()), int(ListState::None));
        m.keys.spare = m.spare.pub();                                                     // one key is enough to require it
        QCOMPARE(int(m.may()), int(ListState::None));
    }

    // --- on disk ---

    void keepingAListIsNotReceivingIt()
    {
        QTemporaryDir dir;
        Manager m(kStable);
        const QByteArray list = bytesOf(stable(listOf(41, kToday, kToday.addDays(180)))), signature = m.main.sign(list);
        const ListStore store(dir.path(), m.c, kIndex);
        QVERIFY(!store.kept().memoryLost && store.kept().list.state != ListState::Good);
        QCOMPARE(int(store.accept(list, signature, m.times).state), int(ListState::Good));
        const QByteArray onDisk = contentOf(store.path());
        QVERIFY(!onDisk.isEmpty());
        for (int start = 1; start <= 10; ++start) {
            const ListStore again(dir.path(), m.c, kIndex);
            const KeptList k = again.kept();
            QCOMPARE(int(k.list.state), int(ListState::Good));
            QCOMPARE(k.list.list.value.apps.size(), qsizetype(1));
            const QDateTime now = kToday.addDays(3 * start).addSecs(start == 10 ? 86400 : 0);
            QCOMPARE(int(again.mayInstall(k.list.id, {now, {}}).state()), int(start == 10 ? ListState::TooLongAgo : ListState::Good));
        }
        QCOMPARE(contentOf(store.path()), onDisk);
    }

    void aKeptListThatWasChanged()
    {
        QTemporaryDir dir;
        Manager m;
        const ListStore store(dir.path(), m.c, kIndex);
        const QByteArray list = bytesOf(listOf(41)), signature = m.main.sign(list);
        QCOMPARE(int(store.accept(list, signature, m.times).state), int(ListState::Good));
        const QJsonObject o = QJsonDocument::fromJson(contentOf(store.path())).object();

        write(store.path(), bytesOf(with(o, "list", QString::fromLatin1(bytesOf(listOf(42)).toBase64()))));
        QCOMPARE(int(store.kept().list.state), int(ListState::NotSigned));
        QVERIFY(store.kept().list.list.value.apps.isEmpty());

        write(store.path(), bytesOf(with(o, "memory", QJsonObject())));                   // the list is fine, but nobody knows when it came
        KeptList k = store.kept();
        QVERIFY(k.memoryLost);
        QCOMPARE(int(k.list.state), int(ListState::Good));
        QCOMPARE(int(store.mayInstall(k.list.id, m.times).state()), int(ListState::None));

        for (const QByteArray &bad : {QByteArray(), QByteArray("{}"), contentOf(store.path()).chopped(5), QByteArray(9 * 1024 * 1024, ' ')}) {
            write(store.path(), bad);
            k = store.kept();
            QVERIFY(k.memoryLost && k.list.state != ListState::Good);
            QVERIFY(!store.mayInstall(idOf(listOf(41)), m.times).allows());
        }
        const SignedList s = store.accept(list, signature, m.times);                      // the server sent one: it starts anew, and says so
        QCOMPARE(int(s.state), int(ListState::Good));
        QVERIFY(s.list.warnings.join(u' ').contains(QStringLiteral("damaged")));
        QVERIFY(!store.kept().memoryLost && store.mayInstall(s.id, m.times).allows());
    }

    void whatIsBuiltInHoldsWithoutTheFile()
    {
        QTemporaryDir dir;
        Manager m;
        m.keys.main.lowestSequence = 41;
        const ListStore store(dir.path(), m.c, kIndex);
        const QByteArray older = bytesOf(listOf(40)), list = bytesOf(listOf(42));
        QCOMPARE(int(store.accept(list, m.main.sign(list), m.times).state), int(ListState::Good));
        QVERIFY(QFile::remove(store.path()));
        QCOMPARE(int(store.mayInstall(idOf(listOf(42)), m.times).state()), int(ListState::None));
        QCOMPARE(int(store.accept(older, m.main.sign(older), m.times).state), int(ListState::Older));
        QCOMPARE(int(store.accept(list, m.main.sign(list), {m.keys.builtAt.addDays(-2), {}}).state), int(ListState::ClockBehind));
        QVERIFY(!QFile::exists(store.path()));
    }

    void aListThatCantBeWrittenDoesntCount()
    {
        QTemporaryDir dir;
        Manager m;
        const ListStore store(dir.path(), m.c, kIndex);
        const QByteArray one = bytesOf(listOf(41)), two = bytesOf(listOf(42));
        QCOMPARE(int(store.accept(one, m.main.sign(one), m.times).state), int(ListState::Good));
        {
            const HANDLE reader = CreateFileW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(store.path()).utf16()), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
            QVERIFY(reader != INVALID_HANDLE_VALUE);
            const SignedList s = store.accept(two, m.main.sign(two), m.times);
            CloseHandle(reader);
            QCOMPARE(int(s.state), int(ListState::NotSaved));
            QVERIFY(s.list.value.apps.isEmpty());
        }
        QVERIFY(store.mayInstall(idOf(listOf(41)), m.times).allows());                    // the one before stays
        QVERIFY(!store.mayInstall(idOf(listOf(42)), m.times).allows());

        QTemporaryDir blocked;
        write(blocked.filePath(QStringLiteral("lists")), "a file where the folder should be");
        const ListStore none(blocked.path(), m.c, kIndex);
        QCOMPARE(int(none.accept(one, m.main.sign(one), m.times).state), int(ListState::NotSaved));
        QVERIFY(!none.mayInstall(idOf(listOf(41)), m.times).allows());
    }

    void twoManagersAtOnce()
    {
        QTemporaryDir dir;
        Manager m;
        const ListStore first(dir.path(), m.c, kIndex), second(dir.path(), m.c, kIndex);
        const QByteArray list = bytesOf(listOf(41)), spares = bytesOf(listOf(7)), late = bytesOf(listOf(42));
        QCOMPARE(int(first.accept(list, m.main.sign(list), m.times).state), int(ListState::Good));
        QCOMPARE(int(second.accept(spares, m.spare.sign(spares), m.times).state), int(ListState::Good));
        QCOMPARE(int(first.accept(late, m.main.sign(late), m.times).state), int(ListState::Retired));           // the first one learns what the second saw
        QCOMPARE(int(first.mayInstall(idOf(listOf(41)), m.times).state()), int(ListState::Replaced));

        {
            const HANDLE other = CreateFileW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(first.path() + QStringLiteral(".lock")).utf16()), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, 0, nullptr);
            QVERIFY(other != INVALID_HANDLE_VALUE);
            const SignedList s = first.accept(spares, m.spare.sign(spares), m.times, 100);
            CloseHandle(other);
            QCOMPARE(int(s.state), int(ListState::NotSaved));                             // somebody is writing and doesn't end
        }

        // many at the same moment: the highest number is left, and nobody fails for another reason
        QVector<QPair<QByteArray, QByteArray>> lists;
        for (int n = 8; n < 48; ++n) { const QByteArray b = bytesOf(listOf(n)); lists << qMakePair(b, m.spare.sign(b)); }
        QAtomicInt strange = 0;
        std::vector<std::unique_ptr<QThread>> threads;
        for (int t = 0; t < 4; ++t)
            threads.emplace_back(QThread::create([&, t] {
                const ListStore mine(dir.path(), m.c, kIndex);
                for (qsizetype i = t; i < lists.size(); i += 4) {
                    const ListState state = mine.accept(lists[i].first, lists[i].second, m.times, 60000).state;
                    if (state != ListState::Good && state != ListState::Older) strange.ref();
                }
            }));
        for (const auto &t : threads) t->start();
        for (const auto &t : threads) QVERIFY(t->wait(60000));
        QCOMPARE(strange.loadRelaxed(), 0);
        QCOMPARE(first.kept().list.id.sequence, qint64(47));
    }

    void twoChannelsShareNothing()
    {
        QTemporaryDir dir;
        Manager m, s(kStable);
        const ListStore test(dir.path(), m.c, kIndex), stab(dir.path(), s.c, kIndex);
        const QByteArray a = bytesOf(listOf(41)), b = bytesOf(stable(listOf(3)));
        QCOMPARE(int(test.accept(a, m.main.sign(a), m.times).state), int(ListState::Good));
        QCOMPARE(int(stab.accept(b, s.main.sign(b), s.times).state), int(ListState::Good));
        QCOMPARE(test.kept().list.id.sequence, qint64(41));
        QCOMPARE(stab.kept().list.id.sequence, qint64(3));
        write(stab.path(), contentOf(test.path()));                                       // one channel's file under the other's name
        QVERIFY(stab.kept().memoryLost && stab.kept().list.state != ListState::Good);
    }

    void onlyTheFeedThatTheListNames()
    {
        Manager m;
        const SignedList s = m.take(listOf(41), m.main);
        QCOMPARE(s.list.value.apps.size(), qsizetype(1));
        QVERIFY(isTheFeedOf(s.list.value.apps[0], kFeed));
        QVERIFY(!isTheFeedOf(s.list.value.apps[0], kFeed + ' '));
        QVERIFY(!isTheFeedOf(IndexEntry{}, kFeed));

        for (const QJsonValue &sum : {QJsonValue(QJsonValue::Undefined), QJsonValue(QStringLiteral("ABC")), QJsonValue(QString(64, u'A')), QJsonValue(7)}) {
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
        ACCEPTED(m.take(listOf(90000), m.main));                                       // a thief's enormous number
        REFUSED(m.take(listOf(43, kToday.addDays(-60), kToday.addDays(-30)), m.spare), ListState::Ended);
        ACCEPTED(m.take(listOf(90001), m.main));                                       // a refused list of the spare retires nobody
        ACCEPTED(m.take(listOf(43), m.spare));                                           // the numbers count for each key
        REFUSED(m.take(listOf(90002), m.main), ListState::Retired);
        REFUSED(m.take(listOf(42), m.spare), ListState::Older);

        const auto kept = ListMemory::fromBytes(m.memory.toBytes());
        QVERIFY(kept);
        m.memory = *kept;
        REFUSED(m.take(listOf(90002), m.main), ListState::Retired);

        // the next manager brings a new pair, with the old spare as its main key
        const ThrowawayKey next;
        m.keys = {m.spare.pub(), next.pub(), kToday};
        QCOMPARE(int(m.may()), int(ListState::Good));
        REFUSED(m.take(listOf(90003), m.main), ListState::NotSigned);
        ACCEPTED(m.take(listOf(44), m.spare));
        m.keys = {m.main.pub(), m.spare.pub(), kToday};                                  // and an older manager that is started again
        REFUSED(m.take(listOf(90003), m.main), ListState::Retired);
    }

    void whatAKeyAcceptedEndsWithTheKey()
    {
        Manager m;
        ACCEPTED(m.take(listOf(41), m.main));
        const ThrowawayKey a, b;
        const ListKeys before = m.keys;
        m.keys = {a.pub(), b.pub(), kToday};
        QCOMPARE(int(m.may()), int(ListState::None));
        m.keys = before;
        m.memory.keys[m.keys.main.id()].retired = true;
        QCOMPARE(int(m.may()), int(ListState::Retired));
    }

    void aListThatEnded()
    {
        Manager m;
        const QJsonObject list = listOf(41);                                              // ends in 29 days
        ACCEPTED(m.take(list, m.main));
        const auto at = [&](const QDateTime &pc, const QDateTime &server = {}) { m.times = {pc, server}; return m.may(); };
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
        Manager m(kStable);
        ACCEPTED(m.take(stable(listOf(41, kToday, kToday.addDays(180))), m.main));
        m.times.pc = kToday.addDays(30);
        QCOMPARE(int(m.may()), int(ListState::Good));
        m.times.pc = kToday.addDays(30).addSecs(1);
        QCOMPARE(int(m.may()), int(ListState::TooLongAgo));
        REFUSED(m.take(stable(listOf(40)), m.main), ListState::Older);                           // a refused one makes it no younger
        QCOMPARE(int(m.may()), int(ListState::TooLongAgo));
        m.times = {kToday, kToday.addDays(31)};
        QCOMPARE(int(m.may()), int(ListState::TooLongAgo));
        m.times = {kToday.addDays(31), {}};
        ACCEPTED(m.take(stable(listOf(41, kToday, kToday.addDays(180))), m.main));                // the same one, fetched again
        QCOMPARE(int(m.may()), int(ListState::Good));
    }

    void aClockThatIsBehind()
    {
        Manager m(kStable);
        m.times.pc = m.keys.builtAt.addDays(-1).addSecs(-1);                              // earlier than the manager itself
        REFUSED(m.take(stable(listOf(41, m.keys.builtAt.addDays(-9), kToday)), m.main), ListState::ClockBehind);
        m.times.pc = kToday.addDays(-2).addSecs(-1);                                      // earlier than the signing, by more than a day
        REFUSED(m.take(stable(listOf(41)), m.main), ListState::ClockBehind);
        m.times.pc = kToday.addDays(-2);
        ACCEPTED(m.take(stable(listOf(41)), m.main));
        QCOMPARE(int(m.may()), int(ListState::Good));
        m.times.pc = kToday.addDays(-3);
        QCOMPARE(int(m.may()), int(ListState::ClockBehind));
        REFUSED(m.take(stable(listOf(42, kToday.addDays(-9))), m.main), ListState::ClockBehind);  // also with a list signed earlier

        // a time that the server confirmed counts as known, and an old list has ended by it although the clock says otherwise
        m.times = {kToday.addDays(20), kToday.addDays(20).addSecs(60)};
        ACCEPTED(m.take(stable(listOf(43, kToday, kToday.addDays(60))), m.main));
        m.times = {kToday.addDays(18), {}};
        QCOMPARE(int(m.may()), int(ListState::ClockBehind));
        m.times = {kToday.addDays(19).addSecs(3600), {}};
        REFUSED(m.take(stable(listOf(44, kToday, kToday.addDays(20))), m.main), ListState::Ended);
    }

    // A clock that once ran years ahead must not lock the person out after they have put it right.
    void aClockThatWasAheadOnceLocksNobodyOut()
    {
        Manager m(kStable);
        const QJsonObject list = stable(listOf(41, kToday, kToday.addDays(180)));
        m.times.pc = kToday.addDays(150);
        ACCEPTED(m.take(list, m.main));
        m.times = {kToday.addDays(150), kToday};                                          // the server disagrees, so it confirms nothing
        ACCEPTED(m.take(list, m.main));
        m.times.pc = kToday;
        QCOMPARE(int(m.may()), int(ListState::TooLongAgo));      // nobody knows when it came
        ACCEPTED(m.take(list, m.main));
        QCOMPARE(int(m.may()), int(ListState::Good));
    }

    void whatIsRememberedComesBackOrNotAtAll()
    {
        Manager m;
        m.times.server = kToday;
        ACCEPTED(m.take(listOf(41), m.main));
        ACCEPTED(m.take(listOf(100001), m.spare));
        const QByteArray kept = m.memory.toBytes();
        const auto back = ListMemory::fromBytes(kept);
        QVERIFY(back);
        QCOMPARE(back->toBytes(), kept);
        QCOMPARE(back->keys.size(), 2);
        QCOMPARE(back->keys.value(m.keys.spare.id()).sequence, qint64(100001));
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
