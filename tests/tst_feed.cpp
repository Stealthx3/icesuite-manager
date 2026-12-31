// The feed parser against today's feeds, the proposed fields, and every way a feed can be wrong (plan, Testing:
// "a missing, wrong or newer-than-understood field, so a feed change can't crash it").
#include "feed.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>
#include <functional>
#include <vector>

using namespace icesuite;
using namespace Qt::StringLiterals;

namespace {
QByteArray fixture(const QString &rel)
{
    QFile f(QStringLiteral(FIXTURES_DIR "/") + rel);
    if (!f.open(QIODevice::ReadOnly)) qFatal("missing fixture %s", qPrintable(rel));
    return f.readAll();
}
QJsonObject obj(const QByteArray &b) { return QJsonDocument::fromJson(b).object(); }
QByteArray bytes(const QJsonObject &o) { return QJsonDocument(o).toJson(); }

// Edit the first installer of the first release of a feed.
QByteArray withInstaller(const QJsonObject &feed, const std::function<void(QJsonObject &)> &edit)
{
    QJsonObject f = feed;
    QJsonArray rels = f[u"releases"].toArray();
    QJsonObject r = rels[0].toObject();
    QJsonArray ins = r[u"installers"].toArray();
    QJsonObject i = ins[0].toObject();
    edit(i);
    ins[0] = i; r[u"installers"] = ins; rels[0] = r; f[u"releases"] = rels;
    return bytes(f);
}
} // namespace

class TstFeed : public QObject
{
    Q_OBJECT
private slots:
    void todaysFeedParses()
    {
        const auto p = parseAppFeed(fixture(u"feeds/v1-today.json"_s));
        QVERIFY2(p.ok(), qPrintable(p.errors.join(u"; ")));
        QCOMPARE(p.value.app, u"icesuite-hello-qt"_s);
        QCOMPARE(p.value.releases.size(), qsizetype(1));
        const Installer &in = p.value.releases[0].installers[0];
        QCOMPARE(in.sha256.size(), qsizetype(32));
        QCOMPARE(in.size, qint64(48213504));
        QVERIFY(!p.value.releases[0].isSigned);
        // listed, but not installable until the feed carries the proposed fields
        QVERIFY(!in.isInstallable());
    }

    void proposedFieldsMakeItInstallable()
    {
        const auto p = parseAppFeed(fixture(u"channel/windows/icesuite-hello-qt.json"_s));
        QVERIFY2(p.ok(), qPrintable(p.errors.join(u"; ")));
        const Installer &in = p.value.releases[0].installers[0];
        QVERIFY(in.isInstallable());
        QCOMPARE(in.silentArgs, QStringList({u"/VERYSILENT"_s, u"/SUPPRESSMSGBOXES"_s, u"/NORESTART"_s}));
        QCOMPARE(in.scopes.value(Scope::Machine), QStringList{u"/ALLUSERS"_s});
        QCOMPARE(in.identity.uninstallKey, u"IceSuite.icesuite-hello-qt_is1"_s);
        QCOMPARE(p.value.publisher, u"CN=Example Publisher"_s);
    }

    void unknownFieldsAreIgnored()
    {
        QJsonObject f = obj(fixture(u"feeds/v1-today.json"_s));
        f[u"somethingNew"] = 42;
        const auto p = parseAppFeed(withInstaller(f, [](QJsonObject &i) { i[u"futureField"] = u"x"_s; }));
        QVERIFY(p.ok());
        QCOMPARE(p.value.releases[0].installers.size(), qsizetype(1));
    }

    void newerFeedVersionIsRefused()
    {
        QJsonObject f = obj(fixture(u"feeds/v1-today.json"_s));
        f[u"feedVersion"] = 2;
        const auto p = parseAppFeed(bytes(f));
        QVERIFY(!p.ok());
        QVERIFY(p.errors.join(u' ').contains(u"newer than this manager understands"));
    }

    void brokenDocumentsAreReportedNotCrashed_data()
    {
        QTest::addColumn<QByteArray>("json");
        QTest::newRow("empty") << QByteArray();
        QTest::newRow("not json") << QByteArray("{nope");
        QTest::newRow("array") << QByteArray("[]");
        QTest::newRow("no version") << QByteArray(R"({"app":"x"})");
        QTest::newRow("version string") << QByteArray(R"({"feedVersion":"1"})");
        QTest::newRow("releases object") << QByteArray(R"({"feedVersion":1,"app":"a","name":"A","channel":"test","updated":"2026-12-20T12:00:00Z","releases":{}})");
        QTest::newRow("bad channel") << QByteArray(R"({"feedVersion":1,"app":"a","name":"A","channel":"beta","updated":"2026-12-20T12:00:00Z","releases":[]})");
    }
    void brokenDocumentsAreReportedNotCrashed()
    {
        QFETCH(QByteArray, json);
        const auto p = parseAppFeed(json);
        QVERIFY(!p.ok());
        QVERIFY(!p.errors.isEmpty());
    }

    void badInstallersAreSkipped_data()
    {
        QTest::addColumn<QString>("field");
        QTest::addColumn<QJsonValue>("value");
        QTest::newRow("http url") << "url" << QJsonValue(u"http://example.invalid/x.exe"_s);
        QTest::newRow("short sha") << "sha256" << QJsonValue(u"abc"_s);
        QTest::newRow("upper sha") << "sha256" << QJsonValue(QString(64, u'A'));
        QTest::newRow("zero size") << "size" << QJsonValue(0);
        QTest::newRow("fractional size") << "size" << QJsonValue(1.5);
        QTest::newRow("size string") << "size" << QJsonValue(u"10"_s);
        QTest::newRow("unknown type") << "type" << QJsonValue(u"appx"_s);
        QTest::newRow("unknown arch") << "arch" << QJsonValue(u"x86"_s);
    }
    void badInstallersAreSkipped()
    {
        QFETCH(QString, field); QFETCH(QJsonValue, value);
        const auto p = parseAppFeed(withInstaller(obj(fixture(u"feeds/v1-today.json"_s)),
                                                  [&](QJsonObject &i) { i[field] = value; }));
        // its only installer is unusable, so its only release is skipped, so the feed has nothing to offer
        QVERIFY(!p.ok());
        QVERIFY(p.errors.join(u' ').contains(u"no usable release"));
    }

    void malformedProposedFieldsOnlyBlockInstalling()
    {
        const QJsonObject f = obj(fixture(u"channel/windows/icesuite-hello-qt.json"_s));
        for (const auto &edit : std::vector<std::function<void(QJsonObject &)>>{
                 [](QJsonObject &i) { i[u"scopes"] = u"user"_s; },
                 [](QJsonObject &i) { i[u"silentArgs"] = QJsonArray{1, 2}; },
                 [](QJsonObject &i) { i[u"identity"] = QJsonObject{{u"uninstallKey"_s, u"..\\Run"_s}}; }}) {
            const auto p = parseAppFeed(withInstaller(f, edit));
            QVERIFY(p.ok());
            QVERIFY(!p.value.releases[0].installers[0].isInstallable());
            QVERIFY(!p.warnings.isEmpty());
        }
    }

    void selectsNewestReleaseTheManagerCanInstall()
    {
        const auto p = parseAppFeed(fixture(u"channel/windows/icesuite-hello-qt.json"_s));
        QVERIFY(p.ok());
        QCOMPARE(selectRelease(p.value, u"0.1.0"_s, u"x64"_s), qsizetype(0));           // 0.1.1
        QCOMPARE(selectRelease(p.value, u"0.0.9"_s, u"x64"_s), qsizetype(-1));          // below minManagerVersion
        QCOMPARE(selectRelease(p.value, u"0.1.0"_s, u"arm64"_s), qsizetype(-1));        // no arm64 or neutral installer
    }

    void unsignedOnlyOnTheTestChannel()
    {
        auto p = parseAppFeed(fixture(u"feeds/v1-today.json"_s));
        QVERIFY(unsignedAllowed(p.value, p.value.releases[0]));
        p.value.channel = u"stable"_s;
        QVERIFY(!unsignedAllowed(p.value, p.value.releases[0]));
        p.value.channel = u"test"_s;
        p.value.releases[0].isSigned = true;   // a release that claims to be signed must be verified, not waved through
        QVERIFY(!unsignedAllowed(p.value, p.value.releases[0]));
    }

    void indexResolvesFeedsOnTheSameSite()
    {
        const QUrl base(u"https://example.invalid/channel/windows/index.json"_s);
        const auto p = parseChannelIndex(fixture(u"channel/windows/index.json"_s), base);
        QVERIFY2(p.ok(), qPrintable(p.errors.join(u"; ")));
        QCOMPARE(p.value.apps.size(), qsizetype(2));
        QCOMPARE(p.value.apps[0].feed, QUrl(u"https://example.invalid/channel/windows/icesuite-hello-qt.json"_s));

        QJsonObject idx = obj(fixture(u"channel/windows/index.json"_s));
        QJsonArray apps = idx[u"apps"].toArray();
        QJsonObject a = apps[0].toObject();
        a[u"feed"] = u"https://elsewhere.invalid/evil.json"_s;
        apps[0] = a; idx[u"apps"] = apps;
        const auto q = parseChannelIndex(bytes(idx), base);
        QVERIFY(q.ok());
        QCOMPARE(q.value.apps.size(), qsizetype(1));               // the off-site feed is dropped
        QVERIFY(q.warnings.join(u' ').contains(u"leaves the channel's site"));

        idx[u"indexVersion"] = 9;
        QVERIFY(!parseChannelIndex(bytes(idx), base).ok());
    }
};

QTEST_GUILESS_MAIN(TstFeed)
#include "tst_feed.moc"
