// The feed parser against today's feeds, the proposed fields, and every way a feed can be wrong (plan, Testing:
// "a missing, wrong or newer-than-understood field, so a feed change can't crash it").
#include "feed.h"

#include <QDir>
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
        QCOMPARE(in.scopes.size(), qsizetype(2));
        QCOMPARE(installArguments(in, Scope::User).value().join(u' '), u"/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /RESTARTEXITCODE=3010 /NOCLOSEAPPLICATIONS /CURRENTUSER"_s);
        QCOMPARE(installArguments(in, Scope::Machine).value().join(u' '), u"/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /RESTARTEXITCODE=3010 /NOCLOSEAPPLICATIONS /ALLUSERS"_s);
        QCOMPARE(in.identity.uninstallKey, u"IceSuite.icesuite-hello-qt_is1"_s);
        QVERIFY(p.value.publisher.isEmpty());   // absent until SignPath, as in real feeds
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
        QTest::newRow("over the limit") << "size" << QJsonValue(double(kMaxInstallerBytes) + 1);
        QTest::newRow("2^63") << "size" << QJsonValue(9223372036854775808.0);
        QTest::newRow("huge") << "size" << QJsonValue(1e300);
        QTest::newRow("negative") << "size" << QJsonValue(-1);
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

    void unsignedOnlyOnTheConfiguredTestChannel()
    {
        auto p = parseAppFeed(fixture(u"feeds/v1-today.json"_s));
        Channel test = testChannel();
        QVERIFY(unsignedAllowed(test, p.value.releases[0]));
        // the feed's own claim doesn't matter: a stable channel never accepts unsigned, whatever the feed says
        Channel stable = test;
        stable.name = u"stable"_s;
        QVERIFY(!unsignedAllowed(stable, p.value.releases[0]));
        p.value.releases[0].isSigned = true;   // a release that claims to be signed must be verified, not waved through
        QVERIFY(!unsignedAllowed(test, p.value.releases[0]));
    }

    void feedMustMatchTheConfiguredChannel()
    {
        auto p = parseAppFeed(fixture(u"feeds/v1-today.json"_s));
        Channel test = testChannel();
        QVERIFY(checkAgainstChannel(p.value, test).isEmpty());
        Channel stable = test;
        stable.name = u"stable"_s;
        QVERIFY(!checkAgainstChannel(p.value, stable).isEmpty());     // a "test" feed on the stable channel
        p.value.publisher = u"CN=Someone Else"_s;
        QVERIFY(!checkAgainstChannel(p.value, test).isEmpty());       // a publisher the manager doesn't pin
        test.publisher = u"CN=Someone Else"_s;
        QVERIFY(checkAgainstChannel(p.value, test).isEmpty());        // equal to the pin
    }

    void onlyListedArgumentsReachAnInstaller_data()
    {
        QTest::addColumn<QString>("field");
        QTest::addColumn<QJsonValue>("value");
        QTest::addColumn<bool>("ok");
        auto silent = [](const char *row, const QStringList &args, bool ok) {
            QTest::newRow(row) << "silentArgs" << QJsonValue(QJsonArray::fromStringList(args)) << ok;
        };
        silent("quiet", {u"/VERYSILENT"_s, u"/SUPPRESSMSGBOXES"_s, u"/NORESTART"_s}, true);
        silent("log file", {u"/VERYSILENT"_s, u"/LOG=C:\\x"_s}, false);
        silent("folder", {u"/VERYSILENT"_s, u"/DIR=C:\\x"_s}, false);
        silent("settings file", {u"/VERYSILENT"_s, u"/LOADINF=x"_s}, false);
        silent("other case", {u"/verysilent"_s}, false);
        silent("trailing space", {u"/VERYSILENT "_s}, false);
        silent("scope hidden in silent", {u"/VERYSILENT"_s, u"/ALLUSERS"_s}, false);
        silent("twice", {u"/VERYSILENT"_s, u"/VERYSILENT"_s}, false);
        auto scopes = [](const char *row, const QJsonObject &o, bool ok) {
            QTest::newRow(row) << "scopes" << QJsonValue(o) << ok;
        };
        scopes("both scopes", {{u"user"_s, QJsonArray{u"/CURRENTUSER"_s}}, {u"machine"_s, QJsonArray{u"/ALLUSERS"_s}}}, true);
        scopes("user that installs for all", {{u"user"_s, QJsonArray{u"/ALLUSERS"_s}}}, false);
        scopes("folder in a scope", {{u"user"_s, QJsonArray{u"/CURRENTUSER"_s, u"/DIR=x"_s}}}, false);
        scopes("unknown scope only", {{u"galaxy"_s, QJsonArray{u"/DIR=x"_s}}}, false);
        QTest::newRow("arguments for an msi") << "type" << QJsonValue(u"msi"_s) << false;
    }
    void onlyListedArgumentsReachAnInstaller()
    {
        QFETCH(QString, field); QFETCH(QJsonValue, value); QFETCH(bool, ok);
        const QJsonObject f = obj(fixture(u"channel/windows/icesuite-hello-qt.json"_s));
        const auto p = parseAppFeed(withInstaller(f, [&](QJsonObject &i) { i[field] = value; }));
        QVERIFY(p.ok());
        QCOMPARE(p.value.releases[0].installers[0].isInstallable(), ok);
    }

    // An Inno Setup installer that isn't told the scope may default to all users and ask for admin rights itself.
    void theScopeSwitchIsNeverLeftOut_data()
    {
        QTest::addColumn<QJsonObject>("scopes");
        QTest::newRow("as published") << QJsonObject{{u"user"_s, QJsonArray{u"/CURRENTUSER"_s}}, {u"machine"_s, QJsonArray{u"/ALLUSERS"_s}}};
        QTest::newRow("left empty") << QJsonObject{{u"user"_s, QJsonArray()}, {u"machine"_s, QJsonArray()}};
    }
    void theScopeSwitchIsNeverLeftOut()
    {
        QFETCH(QJsonObject, scopes);
        const auto p = parseAppFeed(withInstaller(obj(fixture(u"channel/windows/icesuite-hello-qt.json"_s)),
                                                  [&](QJsonObject &i) { i[u"scopes"] = scopes; }));
        QVERIFY(p.ok());
        const Installer &in = p.value.releases[0].installers[0];
        const auto user = installArguments(in, Scope::User), machine = installArguments(in, Scope::Machine);
        QVERIFY(!user || user->contains(u"/CURRENTUSER"));
        QVERIFY(!machine || machine->contains(u"/ALLUSERS"));
        QCOMPARE(user.has_value(), !scopes[u"user"].toArray().isEmpty());
    }

    void whatCantBeInstalledHasNoArguments()
    {
        QVERIFY(!installArguments(Installer(), Scope::User).has_value());
        const auto p = parseAppFeed(fixture(u"feeds/v1-today.json"_s));
        QVERIFY(!installArguments(p.value.releases[0].installers[0], Scope::User).has_value());
    }

    void theManagersSwitchesDontDependOnTheFeed()
    {
        Installer in = parseAppFeed(fixture(u"channel/windows/icesuite-hello-qt.json"_s)).value.releases[0].installers[0];
        in.silentArgs = {u"/SP-"_s};
        const QString args = installArguments(in, Scope::User).value().join(u' ');
        QCOMPARE(args, u"/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /RESTARTEXITCODE=3010 /NOCLOSEAPPLICATIONS /CURRENTUSER /SP-"_s);
    }

    void aFeedCantNameAnotherProgram()
    {
        for (const QString &key : {u"IceSuite.icesuite-hello-compose_is1"_s, u"icesuite.icesuite-hello-qt_is1"_s, u"Firefox"_s}) {
            const auto p = parseAppFeed(withInstaller(obj(fixture(u"channel/windows/icesuite-hello-qt.json"_s)),
                                                      [&](QJsonObject &i) { i[u"identity"] = QJsonObject{{u"uninstallKey"_s, key}}; }));
            QVERIFY(p.ok());
            QVERIFY2(!p.value.releases[0].installers[0].isInstallable(), qPrintable(key));
        }
    }

    void anExeNeedsAnUninstallKey()
    {
        // a product code names an .msi; for an .exe it would leave us unable to find what was installed
        const auto p = parseAppFeed(withInstaller(obj(fixture(u"channel/windows/icesuite-hello-qt.json"_s)), [](QJsonObject &i) {
            i[u"identity"] = QJsonObject{{u"productCode"_s, u"{3F2504E0-4F89-41D3-9A0C-0305E82C3301}"_s}};
        }));
        QVERIFY(p.ok());
        QVERIFY(!p.value.releases[0].installers[0].isInstallable());
    }

    void anIndexCantListEndlessApps()
    {
        const QUrl root(u"https://example.invalid/channel/"_s), at = root.resolved(QUrl(u"windows/index.json"_s));
        QJsonObject o = obj(fixture(u"channel/windows/index.json"_s));
        auto listing = [&](int n) {
            QJsonArray apps;
            for (int i = 0; i < n; ++i) apps << QJsonObject{{u"app"_s, u"app-%1"_s.arg(i)}, {u"name"_s, u"App"_s}, {u"feed"_s, u"app-%1.json"_s.arg(i)}};
            o[u"apps"] = apps;
            return parseChannelIndex(bytes(o), at, root);
        };
        QVERIFY(listing(200).ok());
        QVERIFY(!listing(201).ok());                                  // each listed app is a download of its own
    }

    void sharedExamplesReadTheSameHere()
    {
        const auto feed = parseAppFeed(fixture(u"icesuite-release/windows-feed-v1.example.json"_s));
        QVERIFY2(feed.ok(), qPrintable(feed.errors.join(u"; ")));
        QVERIFY2(feed.warnings.isEmpty(), qPrintable(feed.warnings.join(u"; ")));
        QCOMPARE(feed.value.releases.size(), qsizetype(2));
        QVERIFY(feed.value.releases[0].installers[0].isInstallable());
        QVERIFY(!feed.value.releases[1].installers[0].isInstallable());        // listed only
        const QUrl root(u"https://example.invalid/channel/"_s);
        const auto index = parseChannelIndex(fixture(u"icesuite-release/windows-index-v1.example.json"_s),
                                             root.resolved(QUrl(u"windows/index.json"_s)), root);
        QVERIFY2(index.ok(), qPrintable(index.errors.join(u"; ")));
        QCOMPARE(index.value.apps.size(), qsizetype(1));
    }

    void thePublishersSchemaAllowsWhatWeAllow()
    {
        const QJsonObject schema = obj(fixture(u"icesuite-release/windows-feed-v1.schema.json"_s));
        const QJsonObject installer = schema[u"$defs"][u"installer"][u"properties"].toObject();
        const QJsonArray silent = installer[u"silentArgs"][u"items"][u"enum"].toArray();
        QCOMPARE(silent.size(), qsizetype(5));
        for (const QJsonValue &v : silent) QVERIFY2(isAllowedSilentArg(v.toString()), qPrintable(v.toString()));
        const QJsonObject scopes = installer[u"scopes"][u"properties"].toObject();
        QCOMPARE(scopes.keys(), QStringList({u"machine"_s, u"user"_s}));
        QCOMPARE(scopes[u"user"][u"items"][u"enum"].toArray(), QJsonArray{scopeSwitch(Scope::User)});
        QCOMPARE(scopes[u"machine"][u"items"][u"enum"].toArray(), QJsonArray{scopeSwitch(Scope::Machine)});
    }

    void sharedArgumentListsReadTheSameHere_data()
    {
        QTest::addColumn<QString>("field");
        QTest::addColumn<QJsonValue>("value");
        QTest::addColumn<bool>("ok");
        const QJsonObject all = obj(fixture(u"icesuite-release/windows-args.example.json"_s));
        for (const QString &field : {u"silentArgs"_s, u"scopes"_s}) {
            const QJsonArray valid = all[field][u"valid"].toArray();
            const QJsonObject invalid = all[field][u"invalid"].toObject();
            QVERIFY(!valid.isEmpty() && !invalid.isEmpty());
            for (int i = 0; i < valid.size(); ++i)
                QTest::addRow("%s, valid %d", qPrintable(field), i) << field << valid[i] << true;
            for (auto it = invalid.begin(); it != invalid.end(); ++it)
                QTest::addRow("%s, %s", qPrintable(field), qPrintable(it.key())) << field << QJsonValue(it.value()) << false;
        }
    }
    void sharedArgumentListsReadTheSameHere() { onlyListedArgumentsReachAnInstaller(); }

    void onlyHttpsOrThisMachineCanBeASource_data()
    {
        QTest::addColumn<QString>("text");
        QTest::addColumn<bool>("ok");
        QTest::newRow("https") << "https://example.invalid/channel" << true;
        QTest::newRow("no scheme") << "example.invalid" << false;
        QTest::newRow("http") << "http://example.invalid/channel" << false;
        QTest::newRow("http to this machine") << "http://127.0.0.1:8099/" << true;
        QTest::newRow("http lookalike") << "http://127.0.0.1.example.invalid/" << false;
        QTest::newRow("folder") << QDir::toNativeSeparators(QDir::tempPath()) << true;
        QTest::newRow("network share") << "\\\\server\\share" << false;
        QTest::newRow("network share address") << "file://server/share/" << false;
        QTest::newRow("network share, encoded backslash") << "file:///%5Cserver/share/" << false;
        QTest::newRow("network share, two encoded backslashes") << "file:///%5C%5Cserver/share/" << false;
        QTest::newRow("network share, encoded slash") << "file:///%2Fserver/share/" << false;
        QTest::newRow("network share, encoded device name") << "file:///%3F%3F/UNC/server/share/" << false;
        QTest::newRow("network share behind a dot") << "file:///.//server/share/" << false;
        QTest::newRow("network share, device name with backslashes") << "\\??\\UNC\\server\\share" << false;
        QTest::newRow("network share, device name with slashes") << "/??/UNC/server/share" << false;
        QTest::newRow("no drive letter") << "file:///folder/" << false;
        QTest::newRow("drive address") << "file:///C:/folder/" << true;
        QTest::newRow("device path") << "\\\\?\\C:\\x" << false;
        QTest::newRow("backslash in an address") << "https://example.invalid/a%5Cb/" << false;
        QTest::newRow("ftp") << "ftp://example.invalid/" << false;
        QTest::newRow("query") << "https://example.invalid/?x=1" << false;
    }
    void onlyHttpsOrThisMachineCanBeASource()
    {
#ifndef Q_OS_WIN
        QSKIP("the rows describe Windows paths");
#endif
        QFETCH(QString, text); QFETCH(bool, ok);
        Channel c = testChannel();
        QCOMPARE(overrideRoot(c, sourceFromText(text)), ok);
        QVERIFY(c.overridden);
        QCOMPARE(c.root.isEmpty(), !ok);     // refused means no source at all, never the built-in one
    }

    void underRootRefusesEncodedClimbs_data()
    {
        QTest::addColumn<QString>("url");
        QTest::addColumn<bool>("under");
        QTest::newRow("plain") << "https://example.invalid/channel/windows/a.json" << true;
        QTest::newRow("encoded name") << "https://example.invalid/channel/windows/a%20b.json" << true;
        QTest::newRow("dotdot") << "https://example.invalid/channel/../other/a.json" << false;
        QTest::newRow("encoded dots") << "https://example.invalid/channel/%2e%2e/other/a.json" << false;
        QTest::newRow("upper encoded dots") << "https://example.invalid/channel/%2E%2E/other/a.json" << false;
        QTest::newRow("dots encoded slash") << "https://example.invalid/channel/..%2fother/a.json" << false;
        QTest::newRow("backslash") << "https://example.invalid/channel/..%5cother/a.json" << false;
        QTest::newRow("prefix lookalike") << "https://example.invalid/channel-evil/a.json" << false;
        QTest::newRow("case host") << "https://EXAMPLE.invalid/channel/a.json" << true;
        QTest::newRow("user info") << "https://x@example.invalid/channel/a.json" << false;   // pii-scan: allow (user-info URL test case)
        QTest::newRow("explicit default port") << "https://example.invalid:443/channel/a.json" << true;
    }
    void underRootRefusesEncodedClimbs()
    {
        QFETCH(QString, url); QFETCH(bool, under);
        QCOMPARE(isUnderRoot(QUrl(url), QUrl(u"https://example.invalid/channel/"_s)), under);
    }

    void overridingTheRootIsMarkedAndBlocksElevation()
    {
        Channel c = testChannel();
        QVERIFY(!c.overridden);
        QVERIFY(c.allowsElevated());
        overrideRoot(c, QUrl(u"https://example.invalid/somewhere"_s));
        QVERIFY(c.overridden);
        QVERIFY(!c.allowsElevated());
        QCOMPARE(c.root.path(), u"/somewhere/"_s);
        QCOMPARE(c.name, u"test"_s);      // the name stays, and so does the (empty) publisher pin
        QVERIFY(c.publisher.isEmpty());
    }

    void indexResolvesFeedsOnTheSameSite()
    {
        const QUrl root(u"https://example.invalid/channel/"_s);
        const QUrl base(u"https://example.invalid/channel/windows/index.json"_s);
        const auto p = parseChannelIndex(fixture(u"channel/windows/index.json"_s), base, root);
        QVERIFY2(p.ok(), qPrintable(p.errors.join(u"; ")));
        QCOMPARE(p.value.apps.size(), qsizetype(2));
        QCOMPARE(p.value.apps[0].feed, QUrl(u"https://example.invalid/channel/windows/icesuite-hello-qt.json"_s));

        const QJsonObject idx0 = obj(fixture(u"channel/windows/index.json"_s));
        auto withFirstApp = [&](const char *key, const QString &value) {
            QJsonObject idx = idx0;
            QJsonArray apps = idx[u"apps"].toArray();
            QJsonObject a = apps[0].toObject();
            a[QLatin1String(key)] = value;
            apps[0] = a; idx[u"apps"] = apps;
            return bytes(idx);
        };
        // GitHub Pages serves every project from one host: host alone is not "the channel's site"
        for (const QString &evil : {u"https://elsewhere.invalid/evil.json"_s,
                                    u"https://example.invalid/other-project/windows/evil.json"_s,
                                    u"https://example.invalid:8443/channel/windows/evil.json"_s,
                                    u"http://example.invalid/channel/windows/evil.json"_s,
                                    u"../../other-project/evil.json"_s}) {
            const auto q = parseChannelIndex(withFirstApp("feed", evil), base, root);
            QVERIFY(q.ok());
            QCOMPARE(q.value.apps.size(), qsizetype(1));               // the off-site feed is dropped
            QVERIFY2(q.warnings.join(u' ').contains(u"leaves the channel's site"), qPrintable(evil));
        }
        // an off-site icon is dropped, the app is kept
        const auto i = parseChannelIndex(withFirstApp("icon", u"https://example.invalid/other-project/x.svg"_s), base, root);
        QCOMPARE(i.value.apps.size(), qsizetype(2));
        QVERIFY(i.value.apps[0].icon.isEmpty());
        const auto i2 = parseChannelIndex(withFirstApp("icon", u"../icons/x.svg"_s), base, root);
        QCOMPARE(i2.value.apps[0].icon, QUrl(u"https://example.invalid/channel/icons/x.svg"_s));

        QJsonObject idx = idx0;
        idx[u"indexVersion"] = 9;
        QVERIFY(!parseChannelIndex(bytes(idx), base, root).ok());
    }
};

QTEST_GUILESS_MAIN(TstFeed)
#include "tst_feed.moc"
