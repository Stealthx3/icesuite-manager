// What the window offers and does, against a stand-in for the core; then once with the real core and real installers, where only
// the download and the answer to "is this program elevated" are replaced (as in tst_runner).
#include "actions.h"
#include "fakereply.h"
#include "fakework.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <algorithm>
#include <atomic>

using namespace icesuite;

namespace {

const QString kApp = QStringLiteral("icesuite-live-test"), kFolder = QStringLiteral("D:\\Old");

InstallRequest requestFor(const QString &app, const QString &version)
{
    InstallRequest r;
    r.app = app;
    r.name = app;
    r.release.version = version;
    r.installer.size = 100;
    return r;
}
InstalledApp entry(const QString &version)
{
    InstalledApp a;
    a.version = version;
    return a;
}
Refused no(Refusal why, bool removalWaits = false)
{
    Refused r{why, {}, removalWaits, removalWaits ? kFolder : QString()};
    return r;
}
Outcome outcome(Result result, Record::Kind kind = Record::Kind::Install)
{
    Outcome o{result, kApp, QStringLiteral("1.0.0"), std::nullopt, kind};
    o.removalWaits = result == Result::RemovalUnfinished;
    if (o.removalWaits) o.oldFolder = kFolder;
    return o;
}
bool offers(const Message &m, Choice c)
{
    return std::any_of(m.offers.begin(), m.offers.end(), [c](const Offer &o) { return o.choice == c; });
}

struct Window {
    FakeWork work;
    Inventory now;
    QStringList versions{QStringLiteral("1.0.0")};       // on the channel, the newest first
    QByteArray checksum{"old"};
    bool isSigned = false;
    Actions actions{work, {[this](const QString &app, const QString &version) -> std::optional<InstallRequest> {
                               if (versions.isEmpty()) return std::nullopt;
                               InstallRequest r = requestFor(app, versions.contains(version) ? version : versions.first());
                               r.installer.sha256 = checksum;
                               r.release.isSigned = isSigned;
                               return r;
                           },
                           [](const QString &app) { return app == kApp ? QStringLiteral("Live Test") : app; },
                           [this](const QString &) { return now; }, [this](const QString &) { return listing; }}};
    Listing listing = Listing::Known;

    Message message() const { return actions.message(kApp); }
    void choose(Choice c) { actions.choose(kApp, actions.number(kApp), int(c)); }
    bool quiet() const { return actions.busyText(kApp).isEmpty(); }
    // the answer to each install, one after the other, and what each was asked with
    QList<Work::Done> answers;
    Work::Done next() { return answers.isEmpty() ? Work::Done(Refused{Refusal::Closing, {}}) : answers.takeFirst(); }      // asked though nobody expected it: no crash
    QList<InstallRequest> asked;
    QList<RemovalRequest> askedToRemove;
    Window()
    {
        work.installs = [this](const InstallRequest &r, const std::function<void()> &) { asked << r; return next(); };
        work.removes = [this](const RemovalRequest &r, const std::function<void()> &) { askedToRemove << r; return next(); };
    }
};
#define SETTLED(w) QTRY_VERIFY((w).quiet() && (w).answers.isEmpty())

class LiveSystem : public System
{
public:
    using System::System;
    Elevation elevation() const override { return Elevation::Normal; }
    int patienceMs() const override { return 60 * 1000; }
};
// The real steps; the installers come from CI's folder instead of the network.
class LiveWork : public RealWork
{
public:
    using RealWork::RealWork;
    void fetch(const InstallRequest &r, std::function<void(qint64)>, std::function<void(const QString &, const QString &)> done) override
    {
        QTimer::singleShot(0, this, [done, path = r.downloadedFile] { done(path, {}); });
    }
};

} // namespace

class TstActions : public QObject
{
    Q_OBJECT
private slots:
    void nothingStartsWithoutAYes()
    {
        Window w;
        w.actions.askInstall(kApp);
        QVERIFY(w.message().text.contains(QStringLiteral("Install Live Test 1.0.0?")));
        QVERIFY(w.message().text.contains(QStringLiteral("choose No")));
        w.choose(Choice::Forget);                        // not offered here
        w.choose(Choice::GoOn);
        QVERIFY(w.work.calls().isEmpty());
        w.choose(Choice::Dismiss);
        QVERIFY(w.message().isEmpty() && w.work.calls().isEmpty());
        w.choose(Choice::Start);                         // a click that came too late
        QVERIFY(w.work.calls().isEmpty());

        w.actions.askInstall(kApp);
        w.answers = {outcome(Result::Installed)};
        w.choose(Choice::Start);
        QVERIFY(!w.quiet() && w.actions.isDownloading(kApp));
        QVERIFY(w.actions.busyText(kApp).contains(QStringLiteral("50%")));
        w.actions.askRemove(kApp);                       // one thing at a time
        QVERIFY(w.message().isEmpty());
        SETTLED(w);
        QCOMPARE(w.work.calls(), QStringList({QStringLiteral("fetch ") + kApp, QStringLiteral("install ") + kApp + QStringLiteral(" 1.0.0"), QStringLiteral("discard file.exe")}));
        QCOMPARE(w.asked.first().downloadedFile, QStringLiteral("file.exe"));
        QVERIFY(w.message().text.contains(QStringLiteral("is installed")));
    }

    // Each answer counts for this one install, and ends with it.
    void answersBelongToOneTry()
    {
        Window w;
        w.answers = {no(Refusal::CantTellIfOpen), no(Refusal::RestartFirst), no(Refusal::Older), no(Refusal::AppIsOpen), no(Refusal::CantTellIfOpen)};
        w.actions.askInstall(kApp);
        w.choose(Choice::Start);
        QTRY_VERIFY(offers(w.message(), Choice::SaysClosed));
        w.choose(Choice::SaysClosed);
        QTRY_VERIFY(offers(w.message(), Choice::GoOn));
        w.choose(Choice::GoOn);
        QTRY_VERIFY(offers(w.message(), Choice::InstallAnyway));
        w.choose(Choice::InstallAnyway);
        QTRY_VERIFY(offers(w.message(), Choice::TryAgain));
        QVERIFY(!w.asked[0].personSaysClosed && !w.asked[0].personGoesOn && !w.asked[0].personAskedForOlder);
        QVERIFY(w.asked[1].personSaysClosed && !w.asked[1].personGoesOn);
        QVERIFY(w.asked[3].personSaysClosed && w.asked[3].personGoesOn && w.asked[3].personAskedForOlder);
        w.choose(Choice::TryAgain);                      // it was open after all: asked anew
        QTRY_VERIFY(offers(w.message(), Choice::SaysClosed));
        QVERIFY(!w.asked[4].personSaysClosed && !w.asked[4].personGoesOn && !w.asked[4].personAskedForOlder);
        w.choose(Choice::SaysClosed);
        w.answers = {outcome(Result::Installed)};
        SETTLED(w);
        w.answers = {outcome(Result::Installed)};
        w.actions.askInstall(kApp);
        w.choose(Choice::Start);
        SETTLED(w);
        QVERIFY(!w.asked.last().personSaysClosed && !w.asked.last().personGoesOn && !w.asked.last().personAskedForOlder && !w.asked.last().personWantsRepair);
    }

    void removingSaysWhatItDeletes()
    {
        Window w;
        w.actions.askRemove(kApp);
        QVERIFY(w.message().text.contains(QStringLiteral("including files you put there")));
        QVERIFY(w.work.calls().isEmpty());
        w.answers = {no(Refusal::CantTellIfOpen), outcome(Result::Removed, Record::Kind::Removal), no(Refusal::CantTellIfOpen)};
        w.choose(Choice::Start);
        QTRY_VERIFY(offers(w.message(), Choice::SaysClosed));
        w.choose(Choice::SaysClosed);
        QTRY_VERIFY(w.message().text.contains(QStringLiteral("was removed")));
        QVERIFY(!w.askedToRemove[0].personSaysClosed && w.askedToRemove[1].personSaysClosed);
        w.actions.askRemove(kApp);
        w.choose(Choice::Start);
        SETTLED(w);
        QVERIFY(!w.askedToRemove[2].personSaysClosed);
    }

    // The yes was for what was installed when it was asked.
    void removingAsksAgainWhenTheEntryHasChanged()
    {
        Window w;
        w.now.entries = {entry(QStringLiteral("1.0.0"))};
        w.now.entries[0].uninstallCommand = QStringLiteral("\"C:\\App\\unins000.exe\"");
        const Inventory first = w.now;
        w.answers = {no(Refusal::CantTellIfOpen), no(Refusal::Changed)};
        w.actions.askRemove(kApp);
        w.choose(Choice::Start);
        QTRY_VERIFY(offers(w.message(), Choice::SaysClosed));
        QVERIFY(w.askedToRemove[0].askedAbout && w.askedToRemove[0].askedAbout->entries == first.entries);
        w.now.entries[0].uninstallCommand = QStringLiteral("\"C:\\App\\unins001.exe\"");
        w.choose(Choice::SaysClosed);
        QTRY_VERIFY(offers(w.message(), Choice::TryAgain));
        QVERIFY(w.askedToRemove[1].askedAbout && w.askedToRemove[1].askedAbout->entries == first.entries);     // still what was asked about
        w.choose(Choice::TryAgain);
        QVERIFY(offers(w.message(), Choice::Start) && w.quiet());
        QCOMPARE(w.askedToRemove.size(), 2);
        w.answers = {outcome(Result::Removed, Record::Kind::Removal)};
        w.choose(Choice::Start);
        SETTLED(w);
        QVERIFY(w.askedToRemove.last().askedAbout && w.askedToRemove.last().askedAbout->entries == w.now.entries);
        QVERIFY(!w.askedToRemove.last().personSaysClosed);
    }

    // After two failed tries: no third one, but a repair, and then the question whether to remove or keep.
    void aRepairAfterTwoFailedRemovals()
    {
        Window w;
        w.versions = {QStringLiteral("2.0.0"), QStringLiteral("1.0.0")};
        w.answers = {outcome(Result::RemovalUnfinished, Record::Kind::Removal), outcome(Result::RemovalUnfinished, Record::Kind::Removal)};
        w.actions.askRemove(kApp);
        w.choose(Choice::Start);
        QTRY_VERIFY(offers(w.message(), Choice::FinishRemoval));
        QCOMPARE(w.message().folder, kFolder);
        w.choose(Choice::FinishRemoval);
        SETTLED(w);
        QTRY_VERIFY(!w.message().isEmpty());
        QVERIFY(!offers(w.message(), Choice::FinishRemoval) && offers(w.message(), Choice::Repair) && offers(w.message(), Choice::Forget));

        w.choose(Choice::Repair);
        QVERIFY(w.message().text.contains(QStringLiteral("can install version 1.0.0 again")));
        Outcome repaired = outcome(Result::Installed);
        repaired.removalWaits = true;
        repaired.oldFolder = kFolder;
        w.answers = {repaired};
        w.choose(Choice::Start);
        SETTLED(w);
        QVERIFY(w.asked.last().personWantsRepair);
        QCOMPARE(w.asked.last().release.version, QStringLiteral("1.0.0"));       // the one that was there, not the newest
        QTRY_VERIFY(offers(w.message(), Choice::Keep) && offers(w.message(), Choice::Remove));
        QCOMPARE(w.message().folder, kFolder);
        w.work.clear();
        w.choose(Choice::Keep);
        SETTLED(w);
        QCOMPARE(w.work.calls(), QStringList({QStringLiteral("forget ") + kApp}));
        QTRY_VERIFY(w.message().isEmpty());
    }

    void aRepairWithoutARecordAsksToo()
    {
        Window w;
        w.now.entries = {entry(QStringLiteral("0.9.0"))};
        w.answers = {no(Refusal::UninstallerMissing), outcome(Result::Installed)};
        w.actions.askRemove(kApp);
        w.choose(Choice::Start);
        QTRY_VERIFY(offers(w.message(), Choice::Repair));
        w.choose(Choice::Repair);
        QVERIFY(w.message().text.contains(QStringLiteral("no longer has version 0.9.0")));
        w.choose(Choice::Start);
        QTRY_VERIFY(offers(w.message(), Choice::Keep));
        w.work.clear();
        w.choose(Choice::Keep);                          // nothing is on record, so there is nothing to forget
        QVERIFY(w.message().isEmpty() && w.work.calls().isEmpty());
    }

    void withoutAVersionToPutBackWindowsListRemains()
    {
        Window w;
        w.versions.clear();
        w.answers = {no(Refusal::UninstallerMissing)};
        w.actions.askRemove(kApp);
        w.choose(Choice::Start);
        QTRY_VERIFY(offers(w.message(), Choice::OpenWindowsList));
        QVERIFY(!offers(w.message(), Choice::Repair));
        w.choose(Choice::OpenWindowsList);
        QVERIFY(w.work.calls().contains(QStringLiteral("windows list")) && !w.message().isEmpty());
        w.actions.askInstall(kApp);
        QVERIFY(!offers(w.message(), Choice::Start));
    }

    // Installed for everyone beside an unfinished removal: nothing finishes that, so forgetting is offered at once.
    void besideAnInstallForEveryoneItCanBeForgotten()
    {
        Window w;
        w.answers = {no(Refusal::InstalledForAll, true)};
        w.actions.askRemove(kApp);
        w.choose(Choice::Start);
        QTRY_VERIFY(offers(w.message(), Choice::Forget));
        QVERIFY(!offers(w.message(), Choice::Repair) && !offers(w.message(), Choice::FinishRemoval));
        QCOMPARE(w.message().folder, kFolder);
        w.work.wontForget = Refused{Refusal::Unfinished, {}};
        w.choose(Choice::Forget);
        QTRY_VERIFY(w.message().text.contains(QStringLiteral("can't be forgotten now")));

        Outcome o = outcome(Result::RemovalUnfinished, Record::Kind::Removal);
        o.forEveryone = true;
        const Message m = about(o, {QStringLiteral("Live Test"), true, true, 0, false});
        QVERIFY(offers(m, Choice::Forget) && !offers(m, Choice::Repair) && !offers(m, Choice::FinishRemoval));
        QVERIFY(!offers(about(no(Refusal::InstalledForAll), {QStringLiteral("Live Test"), true, true, 0, false}), Choice::Forget));
        o.result = Result::Removed;
        QVERIFY(about(o, {QStringLiteral("Live Test"), true, true, 0, false}).text.contains(QStringLiteral("still installed for everyone")));
    }

    void noTextHoldsAPathAndNobodyIsStuck()
    {
        QList<Message> all;
        for (const bool removing : {false, true})
            for (const bool canRepair : {false, true})
                for (const int failed : {0, kTriesToRemove}) {
                    const Situation at{QStringLiteral("Live Test"), removing, canRepair, failed, false};
                    for (int why = 0; why <= int(Refusal::FolderNotAllowed); ++why)
                        for (const bool waits : {false, true}) {
                            Refused r = no(Refusal(why), waits);
                            if (r.why != Refusal::AppIsOpen && r.why != Refusal::Older) r.detail = kFolder;      // those two are shown: names, a version
                            if (r.why != Refusal::Closing) all << about(r, at);
                        }
                    for (int result = 0; result <= int(Result::KeepOrRemove); ++result) {
                        Outcome o = outcome(Result(result), removing ? Record::Kind::Removal : Record::Kind::Install);
                        o.oldFolder = kFolder;
                        o.restart = failed > 0;
                        all << about(o, at);
                    }
                }
        for (const auto why : {Unresolved::RecordClosed, Unresolved::MayStillRun, Unresolved::NewerManager}) all << about(Unresolved{kApp, why}, QStringLiteral("Live Test"));
        for (const Message &m : all) {
            QVERIFY(!m.text.isEmpty() && !m.offers.isEmpty());
            QVERIFY2(!m.text.contains(u'\\') && !m.text.contains(u'%'), qPrintable(m.text));
            for (const Offer &o : m.offers) QVERIFY(!o.label.isEmpty());
            QVERIFY(offers(m, Choice::Dismiss) || offers(m, Choice::Keep));
        }
    }

    void aDownloadThatFailsOrIsWrong()
    {
        Window w;
        w.work.fetchError = QStringLiteral("no network");
        w.actions.askInstall(kApp);
        w.choose(Choice::Start);
        QTRY_VERIFY(w.message().text.contains(QStringLiteral("no network")));
        w.work.fetchError.clear();
        w.answers = {no(Refusal::CheckFailed)};
        w.work.clear();
        w.choose(Choice::TryAgain);
        SETTLED(w);
        QTRY_VERIFY(offers(w.message(), Choice::TryAgain));
        QVERIFY(w.work.calls().contains(QStringLiteral("discard file.exe")));     // or the next try would take it again

        w.work.neverArrives = true;
        w.choose(Choice::TryAgain);
        QVERIFY(w.actions.isDownloading(kApp));
        w.actions.cancelDownload(kApp);
        QVERIFY(w.quiet() && w.work.calls().last().startsWith(u"stop fetching"));
    }

    void theWindowStaysWhileClosingWouldStopOne()
    {
        std::atomic<bool> go{false};
        Window w;
        w.work.installs = [&](const InstallRequest &, const std::function<void()> &stillRunning) -> Work::Done {
            stillRunning();
            while (!go && !w.work.stopped) QThread::msleep(10);
            return outcome(Result::CantCheck);
        };
        w.work.closable = false;
        w.actions.askInstall(kApp);
        w.choose(Choice::Start);
        QTRY_VERIFY(w.actions.busyText(kApp).contains(QStringLiteral("Still installing")));
        QVERIFY(!w.actions.busyText(kApp).contains(QStringLiteral("close this window")));       // it would refuse
        w.work.closable = true;
        QVERIFY(w.actions.busyText(kApp).contains(QStringLiteral("close this window")));
        w.work.closable = false;
        QVERIFY(!w.actions.mayClose() && !w.work.stopped);
        QVERIFY(w.actions.closeNotice().contains(QStringLiteral("Live Test is being installed")));
        go = true;
        QTRY_VERIFY(w.quiet());
        QVERIFY(w.actions.closeNotice().isEmpty());      // what it waited for is over
        QVERIFY(!w.actions.mayClose());                  // it can't be told whether it still runs
        QVERIFY(w.actions.closeNotice().contains(QStringLiteral("can't tell whether Live Test")) && w.actions.closeNotice().contains(QStringLiteral("restart your PC")));
        w.work.closable = true;
        QVERIFY(w.actions.mayClose() && w.work.stopped);
        w.work.clear();
        w.actions.askInstall(kApp);                      // nothing begins any more
        QVERIFY(!offers(w.message(), Choice::Start));
    }

    void goingAwayWaitsForTheWorker()
    {
        std::atomic<bool> ended{false};
        {
            Window w;
            w.work.installs = [&](const InstallRequest &, const std::function<void()> &) -> Work::Done {
                while (!w.work.stopped) QThread::msleep(10);
                QThread::msleep(50);
                ended = true;
                return outcome(Result::CantCheck);
            };
            w.actions.askInstall(kApp);
            w.choose(Choice::Start);
            QTRY_VERIFY(w.work.calls().size() == 2);
        }
        QVERIFY(ended);
    }

    void whatRecoveryFindsIsTold()
    {
        Window w;
        const QString gone = QStringLiteral("no-longer-on-the-channel");
        std::atomic<bool> go{false};
        w.work.recovers = [&](const RecoveryNews &news) {
            news.stillRunning(kApp);
            while (!go && !w.work.stopped) QThread::msleep(10);
            news.settled(outcome(Result::KeepOrRemove, Record::Kind::Removal));
            news.unresolved({gone, Unresolved::NewerManager});
        };
        w.actions.recover();
        QTRY_VERIFY(w.message().text.contains(QStringLiteral("still running")));
        go = true;
        QTRY_COMPARE(w.actions.messageCount(), 2);
        QVERIFY(offers(w.message(), Choice::Keep));
        QVERIFY(w.actions.message(gone).text.contains(QStringLiteral("Update IceSuite Manager")));
        w.choose(Choice::Keep);                          // its record is gone already: no call that could fail
        QVERIFY(w.message().isEmpty() && w.work.calls().isEmpty());
    }

    // An install from an earlier run has no request here: "try again" asks first, and never starts an empty one.
    void tryingAgainWhatAnEarlierRunBegan()
    {
        Window w;
        w.work.recovers = [](const RecoveryNews &news) { news.settled(outcome(Result::Failed)); };
        w.actions.recover();
        QTRY_VERIFY(offers(w.message(), Choice::TryAgain));
        w.choose(Choice::TryAgain);
        QVERIFY(offers(w.message(), Choice::Start) && w.work.calls().isEmpty());
        w.answers = {outcome(Result::Installed)};
        w.choose(Choice::Start);
        SETTLED(w);
        QCOMPARE(w.asked.last().app, kApp);
    }

    // Only what the manager put there itself, only with normal rights, and never through a link.
    void oldDownloadsGoWhenTheWorkBegins()
    {
        const QString hex(32, u'a'), ours = QStringLiteral("icesuite-old-%1.exe").arg(hex), part = ours + QStringLiteral(".partial"), mine = QStringLiteral("setup.exe"),
                      fresh = QStringLiteral("icesuite-new-%1.exe").arg(hex);
        const auto fill = [&](const QString &folder) {
            bool ok = QDir().mkpath(folder);
            for (const QString &name : {ours, part, mine, fresh}) {
                QFile f(QDir(folder).filePath(name));
                ok = ok && f.open(QIODevice::WriteOnly) && f.write("x") == 1;
                if (name != fresh) ok = ok && f.setFileTime(QDateTime::currentDateTime().addDays(-30), QFileDevice::FileModificationTime);
            }
            return ok;
        };
        const auto names = [](const QString &folder) { return QDir(folder).entryList(QDir::Files, QDir::Name); };
        const QUrl url(QStringLiteral("https://github.com/Stealthx3/icesuite-test/releases/download/x/a.exe"));
        InstallRequest r = requestFor(kApp, QStringLiteral("1.0.0"));
        r.installer.url = url;
        r.installer.sha256 = QCryptographicHash::hash("a", QCryptographicHash::Sha256);
        r.channel = testChannel();
        const auto fetched = [&](RealWork &work) {
            bool done = false;
            work.fetch(r, [](qint64) {}, [&](const QString &, const QString &) { done = true; });
            return QTest::qWaitFor([&] { return done; });
        };
        QTemporaryDir data, linked, elsewhere;
        const QString downloads = data.filePath(QStringLiteral("downloads"));
        QVERIFY(fill(downloads) && fill(elsewhere.path()));
        FakeNetwork network(url, QByteArray(100, 'a'));
        {
            struct Elevated : LiveSystem { using LiveSystem::LiveSystem; Elevation elevation() const override { return Elevation::StartedElevated; } } system(data.path());
            RealWork work(system, &network, data.path());
            QVERIFY(fetched(work));
            QCOMPARE(names(downloads).size(), 4);        // as they were, and nothing new
        }
        LiveSystem system(data.path());
        RealWork work(system, &network, data.path());
        QCOMPARE(names(downloads).size(), 4);            // not before there is work
        QVERIFY(fetched(work));
        QVERIFY(!names(downloads).contains(ours) && !names(downloads).contains(part));
        QVERIFY(names(downloads).contains(mine) && names(downloads).contains(fresh));

        const QString link = linked.filePath(QStringLiteral("downloads"));
        QCOMPARE(QProcess::execute(QStringLiteral("cmd"), {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"), QDir::toNativeSeparators(link), QDir::toNativeSeparators(elsewhere.path())}), 0);
        LiveSystem there(linked.path());
        RealWork through(there, &network, linked.path());
        QVERIFY(fetched(through));
        QVERIFY(names(elsewhere.path()).contains(ours) && names(elsewhere.path()).contains(part));
        QVERIFY(QDir().rmdir(link));                     // the link, not what it leads to
    }

    // A file that isn't right has to go, or every new try finds it again. It is one file, of our own, by its name.
    void aBadFileGoesAlsoBehindALink_data()
    {
        QTest::addColumn<bool>("above");
        QTest::newRow("the downloads folder is a link") << false;
        QTest::newRow("a folder above the data folder is a link") << true;
    }
    void aBadFileGoesAlsoBehindALink()
    {
        QFETCH(bool, above);
        const auto junction = [](const QString &link, const QString &to) {
            return QProcess::execute(QStringLiteral("cmd"), {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"), QDir::toNativeSeparators(link), QDir::toNativeSeparators(to)}) == 0;
        };
        const QUrl url(QStringLiteral("https://github.com/Stealthx3/icesuite-test/releases/download/x/a.exe"));
        InstallRequest r = requestFor(kApp, QStringLiteral("1.0.0"));
        r.installer.url = url;
        r.installer.sha256 = QCryptographicHash::hash("a", QCryptographicHash::Sha256);
        r.channel = testChannel();
        FakeNetwork network(url, QByteArray(100, 'b'));
        QTemporaryDir place, elsewhere;
        const QString link = place.filePath(QStringLiteral("link")), data = above ? link + QStringLiteral("/data") : place.path();
        const QString there = elsewhere.filePath(QStringLiteral("data/downloads")), made = above ? link : place.filePath(QStringLiteral("downloads")), old = there + QStringLiteral("/icesuite-old-%1.exe").arg(QString(32, u'a')),
                      mine = there + QStringLiteral("/setup.exe");
        QVERIFY(QDir().mkpath(there));
        QVERIFY(junction(made, above ? elsewhere.path() : there));
        for (const QString &name : {old, mine}) {
            QFile f(name);
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write("x") == 1 && f.setFileTime(QDateTime::currentDateTime().addDays(-30), QFileDevice::FileModificationTime));
        }
        LiveSystem system(data);
        RealWork work(system, &network, data);
        QString path;
        work.fetch(r, [](qint64) {}, [&](const QString &p, const QString &) { path = p; });
        QTRY_VERIFY(!path.isEmpty());
        QVERIFY(QFile::exists(path));
        work.discard(QFileInfo(mine).fileName().prepend(QFileInfo(path).path() + u'/'));
        QVERIFY(QFile::exists(mine));                    // not ours
        work.discard(path);
        QVERIFY(!QFile::exists(path));
        QVERIFY(QFile::exists(old));                     // tidying up by age is another matter: never through a link
        QVERIFY(QDir().rmdir(made));
    }

    void downloadsAreKeptUntilTheyAreDiscarded()
    {
        QTemporaryDir data;
        LiveSystem system(data.path());
        const QUrl url(QStringLiteral("https://github.com/Stealthx3/icesuite-test/releases/download/x/a.exe"));
        FakeNetwork network(url, QByteArray(100, 'a')), broken(url, QByteArray(40, 'b'));
        InstallRequest r = requestFor(kApp, QStringLiteral("1.0.0"));
        r.installer.url = url;
        r.installer.sha256 = QCryptographicHash::hash("a", QCryptographicHash::Sha256);
        r.channel = testChannel();
        QString path, error;
        int ends = 0;
        const auto done = [&](const QString &p, const QString &e) { path = p; error = e; ++ends; };

        RealWork work(system, &network, data.path());
        work.fetch(r, [](qint64) {}, done);
        QCOMPARE(ends, 0);                               // never from inside fetch()
        QTRY_COMPARE(ends, 1);
        QVERIFY2(QFile::exists(path), qPrintable(error));
        QVERIFY(QFileInfo(path).absolutePath().startsWith(QFileInfo(data.path()).absoluteFilePath()));

        RealWork again(system, &broken, data.path());    // the complete file is taken as it is
        again.fetch(r, [](qint64) {}, done);
        QTRY_COMPARE(ends, 2);
        QVERIFY(QFile::exists(path));
        const QString elsewhere = data.filePath(QStringLiteral("mine.exe"));
        QVERIFY(QFile::copy(path, elsewhere));
        again.discard(elsewhere);
        QVERIFY(QFile::exists(elsewhere));
        const QString file = path;
        again.discard(file);
        QVERIFY(!QFile::exists(file));
        again.fetch(r, [](qint64) {}, done);             // too short: an error, and no file
        QTRY_COMPARE(ends, 3);
        QVERIFY(path.isEmpty() && !error.isEmpty() && !QFile::exists(file));

        work.fetch(r, [](qint64) {}, done);
        work.stopFetching(kApp);
        QTest::qWait(200);
        QCOMPARE(ends, 3);                               // cancelled: nobody is told
        r.app = QStringLiteral("..\\..\\x");
        work.fetch(r, [](qint64) {}, done);
        QTRY_COMPARE(ends, 4);
        QVERIFY(path.isEmpty());
    }

    void anAnswerCountsForItsOwnMessageOnly()
    {
        Window w;
        w.actions.askInstall(kApp);
        const int first = w.actions.number(kApp);
        w.actions.askRemove(kApp);                       // another question, which also has a "Start"
        w.actions.choose(kApp, first, int(Choice::Start));
        QVERIFY(w.quiet() && w.work.calls().isEmpty());
        QVERIFY(w.message().text.contains(QStringLiteral("Remove Live Test")));
    }

    void questionsNameTheVersions()
    {
        Window w;
        w.now.entries = {entry(QStringLiteral("2.0.0"))};
        w.actions.askRemove(kApp);
        QVERIFY2(w.message().text.contains(QStringLiteral("Remove Live Test 2.0.0?")), qPrintable(w.message().text));
        w.answers = {Refused{Refusal::Older, QStringLiteral("2.0.0")}};
        w.actions.askInstall(kApp);
        QVERIFY(w.message().text.contains(QStringLiteral("from 2.0.0 to 1.0.0")));
        QVERIFY(w.message().text.contains(QStringLiteral("isn't signed yet")));
        w.choose(Choice::Start);
        QTRY_VERIFY(offers(w.message(), Choice::InstallAnyway));
        QVERIFY(w.message().text.contains(QStringLiteral("2.0.0")) && w.message().text.contains(QStringLiteral("offered here is 1.0.0")));
        QCOMPARE(w.message().offers.first().label, QStringLiteral("Install 1.0.0"));
        QVERIFY(askToInstall(Install::RepairToRemove, kApp, QStringLiteral("1.0.0"), QStringLiteral("1.0.0"), false).text.contains(QStringLiteral("1.0.0")));
        QVERIFY(askToInstall(Install::Repair, kApp, QStringLiteral("1.0.0"), {}, false).text.contains(QStringLiteral("1.0.0")));
        QVERIFY(askToRemove(kApp, {}).text.contains(QStringLiteral("version isn't known")));
    }

    void recoveryNeverReplacesAQuestion()
    {
        Window w;
        w.work.recovers = [](const RecoveryNews &news) { news.settled(outcome(Result::RemovalUnfinished, Record::Kind::Removal)); news.unresolved({QStringLiteral("other"), Unresolved::MayStillRun}); };
        w.actions.askInstall(kApp);
        const QString question = w.message().text;
        w.actions.recover();
        QTRY_VERIFY(!w.actions.message(QStringLiteral("other")).isEmpty());        // told after the first one
        QCOMPARE(w.message().text, question);
        w.choose(Choice::Dismiss);                       // now it is told
        QVERIFY(offers(w.message(), Choice::FinishRemoval));
        w.choose(Choice::Dismiss);
        QVERIFY(w.message().isEmpty());                  // once
    }

    // What the person did meanwhile is newer than what recovery found.
    void oldNewsGoesWithANewResult()
    {
        Window w;
        w.work.recovers = [](const RecoveryNews &news) { news.settled(outcome(Result::Interrupted)); news.unresolved({QStringLiteral("other"), Unresolved::MayStillRun}); };
        w.actions.askInstall(kApp);
        w.actions.recover();
        QTRY_VERIFY(!w.actions.message(QStringLiteral("other")).isEmpty());
        w.answers = {outcome(Result::Installed)};
        w.choose(Choice::Start);
        SETTLED(w);
        QTRY_VERIFY(w.message().text.contains(QStringLiteral("is installed")));
        QCOMPARE(w.asked.last().app, kApp);              // the question's own request
        w.choose(Choice::Dismiss);
        QVERIFY(w.message().isEmpty());
    }

    void anOldRecordBeforeRecoveryIsNoReasonToRestart()
    {
        std::atomic<bool> go{false};
        Window w;
        w.work.recovers = [&](const RecoveryNews &news) { while (!go && !w.work.stopped) QThread::msleep(10); news.settled(outcome(Result::Interrupted)); };
        w.answers = {no(Refusal::Unfinished)};
        w.actions.askInstall(kApp);
        w.choose(Choice::Start);
        SETTLED(w);
        QTRY_VERIFY(!w.message().isEmpty());
        const QString text = w.message().text;
        go = true;                                       // recovery was started by that, and its news takes the place
        QVERIFY2(text.contains(QStringLiteral("still being checked")) && !text.contains(QStringLiteral("Restart")), qPrintable(text));
        QTRY_VERIFY(w.message().text.contains(QStringLiteral("was interrupted")));
        w.answers = {no(Refusal::Unfinished)};           // it has looked by now: a restart is the way
        w.actions.askInstall(kApp);
        w.choose(Choice::Start);
        QTRY_VERIFY(w.message().text.contains(QStringLiteral("Restart your PC")));
    }

    void reasonsAreTheRightOnes()
    {
        Window w;
        w.versions.clear();
        w.listing = Listing::Loading;
        w.actions.askInstall(kApp);
        QVERIFY(w.message().text.contains(QStringLiteral("still loading")));
        w.listing = Listing::Unreachable;
        w.actions.askInstall(kApp);
        QVERIFY(w.message().text.contains(QStringLiteral("couldn't be read")));
        w.listing = Listing::Known;
        w.actions.askInstall(kApp);
        QVERIFY(w.message().text.contains(QStringLiteral("has no version")));

        QVERIFY(cantForget(kApp, no(Refusal::StartedElevated)).text.contains(QStringLiteral("runs as administrator")));
        const Message busy = cantForget(kApp, no(Refusal::Busy));
        QVERIFY(busy.text.contains(QStringLiteral("is going on")) && !busy.text.contains(QStringLiteral("Restart")));
        QVERIFY(offers(busy, Choice::Forget));
        QVERIFY(cantForget(kApp, no(Refusal::Unfinished)).text.contains(QStringLiteral("Restart your PC")));
    }

    // After a refresh the channel may have put the checksum right, or offer another version.
    void tryingAgainTakesTheCurrentList()
    {
        Window w;
        w.answers = {no(Refusal::CheckFailed), no(Refusal::CheckFailed)};
        w.actions.askInstall(kApp);
        w.choose(Choice::Start);
        QTRY_VERIFY(offers(w.message(), Choice::TryAgain));
        w.checksum = "new";
        w.choose(Choice::TryAgain);
        QTRY_COMPARE(w.asked.size(), 2);
        QCOMPARE(w.asked[0].installer.sha256, QByteArray("old"));
        QCOMPARE(w.asked[1].installer.sha256, QByteArray("new"));
        QTRY_VERIFY(offers(w.message(), Choice::TryAgain));
        w.versions.prepend(QStringLiteral("1.1.0"));
        w.work.clear();
        w.choose(Choice::TryAgain);                      // nobody has said yes to that one
        QVERIFY(w.quiet() && w.work.calls().isEmpty());
        QVERIFY(offers(w.message(), Choice::Start) && w.message().text.contains(QStringLiteral("1.1.0")));
    }

    void tryingAgainAsksWhenItIsNoLongerSigned()
    {
        Window w;
        w.isSigned = true;
        w.answers = {no(Refusal::CheckFailed)};
        w.actions.askInstall(kApp);
        QVERIFY(!w.message().text.contains(QStringLiteral("isn't signed")));
        w.choose(Choice::Start);
        QTRY_VERIFY(offers(w.message(), Choice::TryAgain));
        w.isSigned = false;
        w.work.clear();
        w.choose(Choice::TryAgain);
        QVERIFY(w.quiet() && w.work.calls().isEmpty());
        QVERIFY(offers(w.message(), Choice::Start) && w.message().text.contains(QStringLiteral("isn't signed")));
    }

    void aRepairTriedAgainStaysARepair()
    {
        Window w;
        w.versions = {QStringLiteral("2.0.0"), QStringLiteral("1.0.0")};
        w.now.entries = {entry(QStringLiteral("1.0.0"))};
        w.answers = {no(Refusal::AppIsOpen), outcome(Result::Installed)};
        w.actions.askRepair(kApp);
        w.choose(Choice::Start);
        QTRY_VERIFY(offers(w.message(), Choice::TryAgain));
        w.choose(Choice::TryAgain);
        QTRY_COMPARE(w.asked.size(), 2);
        QVERIFY(w.asked[1].personWantsRepair);
        QCOMPARE(w.asked[1].release.version, QStringLiteral("1.0.0"));
        SETTLED(w);
    }

    void anAdministratorIsRefusedBeforeTheDownload()
    {
        Window w;
        w.work.atOnce = no(Refusal::StartedElevated);
        w.actions.askInstall(kApp);
        QVERIFY2(w.message().text.contains(QStringLiteral("runs as administrator")), qPrintable(w.message().text));
        QVERIFY(!offers(w.message(), Choice::Start));
        w.choose(Choice::Dismiss);
        w.actions.askRemove(kApp);
        QVERIFY(w.message().text.contains(QStringLiteral("runs as administrator")) && !offers(w.message(), Choice::Start));
        QVERIFY(w.work.calls().isEmpty());
    }

    // One app's installer may run for hours. What is known about the others is told meanwhile.
    void oneThatStillRunsHidesNothingAboutTheOthers()
    {
        const QString running = QStringLiteral("running"), skipped = QStringLiteral("skipped");
        std::atomic<bool> go{false}, late{false};
        Window w;
        w.work.recovers = [&](const RecoveryNews &news) {
            news.unresolved({kApp, Unresolved::MayStillRun});
            if (news.looked) news.looked({skipped}, {running});
            while (!late && !w.work.stopped) QThread::msleep(10);
            news.stillRunning(running);
            while (!go && !w.work.stopped) QThread::msleep(10);
        };
        w.actions.recover();
        QTRY_VERIFY(w.message().text.contains(QStringLiteral("Restart your PC")));
        const auto trying = [&](const QString &app) {
            w.answers = {no(Refusal::Unfinished)};
            w.actions.askInstall(app);
            w.actions.choose(app, w.actions.number(app), int(Choice::Start));
            (void)QTest::qWaitFor([&] { return w.answers.isEmpty() && w.actions.busyText(app).isEmpty() && !w.actions.message(app).isEmpty(); });
            return w.actions.message(app).text;
        };
        QString text = trying(kApp);
        QVERIFY2(text.contains(QStringLiteral("Restart your PC")), qPrintable(text));
        text = trying(running);
        QVERIFY2(text.contains(QStringLiteral("still being checked")), qPrintable(text));
        late = true;
        QTRY_VERIFY(w.actions.message(running).text.contains(QStringLiteral("still running")));
        text = trying(running);
        QVERIFY2(text.contains(QStringLiteral("still running")), qPrintable(text));
        text = trying(skipped);                          // opening the manager again is enough
        QVERIFY2(text.contains(QStringLiteral("open it again")) && !text.contains(QStringLiteral("Restart")), qPrintable(text));
        go = true;
    }

    // A refusal changed nothing, so what recovery found is still true. Its record is gone: nobody else would tell it.
    void aRefusalKeepsWhatRecoveryFound()
    {
        Window w;
        Outcome left = outcome(Result::RemovedFilesLeft, Record::Kind::Removal);
        left.oldFolder = kFolder;
        w.work.recovers = [&](const RecoveryNews &news) { news.settled(left); news.unresolved({QStringLiteral("other"), Unresolved::MayStillRun}); };
        w.actions.askInstall(kApp);
        w.actions.recover();
        QTRY_VERIFY(!w.actions.message(QStringLiteral("other")).isEmpty());
        w.answers = {no(Refusal::AppIsOpen)};
        w.choose(Choice::Start);
        QTRY_VERIFY(w.message().text.contains(QStringLiteral("is open")));
        w.choose(Choice::Dismiss);
        QCOMPARE(w.message().folder, kFolder);
        QVERIFY(offers(w.message(), Choice::OpenFolder));
    }

    void errorsAreMarkedAndRiskyQuestionsAreCareful()
    {
        const Situation at{QStringLiteral("Live Test"), false, true, 0, false, QStringLiteral("1.0.0")};
        for (const Refusal why : {Refusal::CheckFailed, Refusal::NotStarted, Refusal::StartedElevated, Refusal::FolderFailed, Refusal::Unfinished}) QVERIFY2(about(no(why), at).isError, qPrintable(about(no(why), at).text));
        for (const Refusal why : {Refusal::AppIsOpen, Refusal::Busy, Refusal::Older, Refusal::CantTellIfOpen, Refusal::RestartFirst}) QVERIFY2(!about(no(why), at).isError, qPrintable(about(no(why), at).text));
        for (const Result r : {Result::Failed, Result::NotInstalled, Result::CantCheck, Result::NotRemoved, Result::EntryLeft, Result::InstalledForAllUsers}) QVERIFY(about(outcome(r), at).isError);
        for (const Result r : {Result::Installed, Result::Removed, Result::Interrupted, Result::RestartFirst, Result::KeepOrRemove}) QVERIFY(!about(outcome(r), at).isError);
        QVERIFY(cantDownload(kApp, kApp).isError);
        QVERIFY(about(no(Refusal::Older), at).isCareful && askToRemove(kApp, {}).isCareful);
        QVERIFY(!askToInstall(Install::New, kApp, QStringLiteral("1.0.0"), {}, false).isCareful);
    }

    void aSignatureThatWasWithdrawnOrCantBeChecked()
    {
        const Situation at{QStringLiteral("Live Test"), false, true, 0, false, QStringLiteral("1.0.0")};
        const Message gone = about(no(Refusal::SignatureWithdrawn), at), unsure = about(no(Refusal::CheckNotCompleted), at);
        QVERIFY2(gone.text.contains(QStringLiteral("was withdrawn")) && gone.text.contains(QStringLiteral("wasn't started")), qPrintable(gone.text));
        QVERIFY(gone.isError && !offers(gone, Choice::TryAgain) && !offers(gone, Choice::InstallAnyway) && !offers(gone, Choice::GoOn));      // no way round it
        QVERIFY2(unsure.text.contains(QStringLiteral("couldn't be completed")) && unsure.text.contains(QStringLiteral("another network")) && unsure.text.contains(QStringLiteral("your PC's date")), qPrintable(unsure.text));
        QVERIFY(offers(unsure, Choice::TryAgain) && !offers(unsure, Choice::InstallAnyway) && !offers(unsure, Choice::GoOn));       // not before feeds are signed
    }

    void onlyAnUnsignedAppIsCalledThat()
    {
        QVERIFY(askToInstall(Install::New, kApp, QStringLiteral("1.0.0"), {}, false).text.contains(QStringLiteral("isn't signed yet")));
        QVERIFY(!askToInstall(Install::New, kApp, QStringLiteral("1.0.0"), {}, true).text.contains(QStringLiteral("signed")));
    }

    void realAppsInstallUpdateAndGo()
    {
        const QString installers = qEnvironmentVariable("ICESUITE_TEST_INSTALLERS");
        if (installers.isEmpty()) QSKIP("ICESUITE_TEST_INSTALLERS not set");
        QTemporaryDir data;
        LiveSystem system(data.path());
        LiveWork work(system, nullptr, data.path());
        QString version = QStringLiteral("1.0.0");
        Actions actions(work, {[&](const QString &app, const QString &) -> std::optional<InstallRequest> {
                                   InstallRequest r = requestFor(app, version);
                                   r.downloadedFile = QDir(installers).filePath(QStringLiteral("good-%1.exe").arg(version));
                                   QFile f(r.downloadedFile);
                                   if (!f.open(QIODevice::ReadOnly)) return std::nullopt;
                                   const QByteArray bytes = f.readAll();
                                   r.installer.arch = QStringLiteral("x64");
                                   r.installer.type = QStringLiteral("exe");
                                   r.installer.size = bytes.size();
                                   r.installer.sha256 = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
                                   r.installer.silentArgs = {QStringLiteral("/VERYSILENT")};
                                   r.installer.scopes = {Scope::User};
                                   r.installer.identity.uninstallKey = uninstallKeyFor(app);
                                   r.channel = testChannel();
                                   return r;
                               },
                               [](const QString &app) { return app; }, [](const QString &app) { return findInstalled(app); }, [](const QString &) { return Listing::Known; }});
        const auto said = [&](const QString &text) { return actions.busyText(kApp).isEmpty() && actions.message(kApp).text.contains(text); };
        QVERIFY(findInstalled(kApp).entries.isEmpty());
        for (const QString &v : {QStringLiteral("1.0.0"), QStringLiteral("1.1.0")}) {
            version = v;
            actions.askInstall(kApp);
            actions.choose(kApp, actions.number(kApp), int(Choice::Start));
            QTRY_VERIFY2_WITH_TIMEOUT(said(v + QStringLiteral(" is installed")), qPrintable(actions.message(kApp).text), 120000);
            QCOMPARE(findInstalled(kApp).entries.value(0).version, v);
        }
        QVERIFY(QFile::exists(QDir(installers).filePath(QStringLiteral("good-1.1.0.exe"))));      // discard() only deletes its own downloads
        actions.askRemove(kApp);
        actions.choose(kApp, actions.number(kApp), int(Choice::Start));
        QTRY_VERIFY2_WITH_TIMEOUT(said(QStringLiteral("was removed")), qPrintable(actions.message(kApp).text), 120000);
        QVERIFY(findInstalled(kApp).entries.isEmpty());
        QVERIFY(system.recordedApps().isEmpty() && system.runFolders().isEmpty());
        QVERIFY(actions.mayClose());
    }
};

QTEST_MAIN(TstActions)
#include "tst_actions.moc"
