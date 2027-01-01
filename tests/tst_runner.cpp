// prepare(), run() and recover(): the decisions against a stand-in installer, then the real Windows layer with real
// installers, which CI builds and names in ICESUITE_TEST_INSTALLERS.
//
// One answer is replaced in most tests: whether this program is elevated. GitHub's runner always is, and the product refuses
// there; it has no switch for that. elevatedMeansNo() runs prepare() and recover() with nothing replaced and sees them
// refuse, and the decision itself is a table. What stays untested here is the real answer "normal": that needs the lab.
#include "runner.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>

#include <algorithm>
#include <atomic>
#include <thread>

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>

using namespace icesuite;

namespace {

const QString kApp = QStringLiteral("icesuite-live-test");

QByteArray readFile(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) qFatal("can't read %s", qPrintable(path));
    return f.readAll();
}
void writeFile(const QString &path, const QByteArray &bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size()) qFatal("can't write %s", qPrintable(path));
}
InstalledApp entry(Scope scope, const QString &version, quint64 changed)
{
    InstalledApp a;
    a.scope = scope;
    a.version = version;
    a.location = QStringLiteral("C:\\Somewhere\\");
    a.changed = changed;
    return a;
}
InstallRequest requestFor(const QString &file, const QString &version, const QString &app = kApp)
{
    const QByteArray bytes = readFile(file);
    InstallRequest r;
    r.app = app;
    r.name = app;                                // the test installers are named after their app id
    r.downloadedFile = file;
    r.installer.arch = QStringLiteral("x64");
    r.installer.type = QStringLiteral("exe");
    r.installer.size = bytes.size();
    r.installer.sha256 = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
    r.installer.silentArgs = {QStringLiteral("/VERYSILENT")};
    r.installer.scopes = {Scope::User, Scope::Machine};
    r.installer.identity.uninstallKey = uninstallKeyFor(app);
    r.release.version = version;
    r.channel = testChannel();
    return r;
}

// The PC the stand-in installer works on. Outlives a "crashed" manager.
struct World {
    Inventory entries;
    bool processAlive = false;
    quint32 exitCode = 0;
    std::function<void(World &)> installs;       // what the installer does while it is waited for
    int timeouts = 0;                            // how often waiting runs out of patience first
    int secondProgram = 0;                       // how often something is still seen running from the private folder
    std::function<void(World &)> secondEnds;     // what it does at its end
    bool waitFails = false;
};
struct Crash {};

class StandInProcess : public InstallerProcess
{
public:
    StandInProcess(World &w, bool ours, bool found) : m_w(w), m_ours(ours), m_free(found) {}
    ~StandInProcess() override { if (!m_free) m_w.processAlive = false; }       // the real one ends with us until let go
    quint32 id() const override { return 4242; }
    quint64 startTime() const override { return 77; }
    bool runsFile(const VerifiedFile &) const override { return m_ours; }
    bool letGo() override { return m_free = true; }
    Wait wait(int) override
    {
        if (m_w.waitFails) return Wait::Failed;
        if (m_w.timeouts > 0) { --m_w.timeouts; return Wait::StillRunning; }
        if (m_w.processAlive && m_w.installs) m_w.installs(m_w);
        m_w.processAlive = false;
        return Wait::Ended;
    }
    std::optional<quint32> exitCode() const override { return m_w.exitCode; }

private:
    World &m_w;
    bool m_ours, m_free;
};

class TestSystem : public System
{
public:
    TestSystem(const QString &data, World &w) : System(data), world(w) {}
    World &world;
    Elevation answer = Elevation::Normal;
    OpenPrograms open;
    bool secondUnknown = false;
    QString fileName = kApp, fileVersion = QStringLiteral("1.0.0");
    bool startsOurFile = true, needsElevation = false, wontStart = false, recordFails = false;
    std::optional<Point> crashAt, stopAt;
    QStringList lastArguments;

    Elevation elevation() const override { return answer; }
    Inventory installed(const QString &) const override { return world.entries; }
    OpenPrograms openPrograms(const QString &folder) const override
    {
        if (!folder.contains(QStringLiteral("/runs/run-"))) return open;
        if (secondUnknown) return {{}, false};
        if (world.secondProgram <= 0) return {};
        if (--world.secondProgram == 0 && world.secondEnds) world.secondEnds(world);
        return {{QStringLiteral("setup.tmp")}, true};
    }
    void pause(int) const override {}
    int patienceMs() const override { return 1000; }
    std::function<void()> whenLocked;            // what another manager did just before we got the lock
    std::unique_ptr<Hold> lockApp(const QString &app) override
    {
        auto lock = System::lockApp(app);
        if (lock && whenLocked) whenLocked();
        return lock;
    }
    bool lockedWhenRecordWent = false;
    Product product(const QString &) const override { return {fileName, fileVersion}; }
    Started startPaused(const QString &, const QStringList &arguments, const QString &) override
    {
        lastArguments = arguments;
        Started s;
        s.needsElevation = needsElevation;
        if (needsElevation || wontStart) return s;
        world.processAlive = true;
        s.process = std::make_unique<StandInProcess>(world, startsOurFile, false);
        return s;
    }
    std::unique_ptr<InstallerProcess> findProcess(quint32 id, quint64 start, const QString &) const override
    {
        if (!world.processAlive || id != 4242 || start != 77) return nullptr;
        return std::make_unique<StandInProcess>(world, true, true);
    }
    bool saveRecord(const QString &app, const QByteArray &json) override { return !recordFails && System::saveRecord(app, json); }
    // a crashed program cleans nothing up, whatever its destructors would like
    void removeRecord(const QString &app) override
    {
        if (m_crashed) return;
        lockedWhenRecordWent = !System::lockApp(app);
        System::removeRecord(app);
    }
    void removeRunFolder(const QString &name) override { if (!m_crashed) System::removeRunFolder(name); }
    void reached(Point p) override
    {
        if (stopAt == p) stopWaiting();
        if (crashAt == p) { m_crashed = true; throw Crash(); }
    }

private:
    bool m_crashed = false;
};

// A program that runs from elsewhere and that Windows doesn't let us open, as one of another account.
class ClosedProgram
{
public:
    explicit ClosedProgram(const QString &program)
    {
        if (!QFile::copy(qEnvironmentVariable("SystemRoot") + QStringLiteral("/System32/ping.exe"), program)) return;
        m_process.start(program, {QStringLiteral("-n"), QStringLiteral("60"), QStringLiteral("127.0.0.1")});
        if (!m_process.waitForStarted()) return;
        const DWORD id = DWORD(m_process.processId());
        HANDLE h = OpenProcess(WRITE_DAC, FALSE, id);
        PSECURITY_DESCRIPTOR nobody = nullptr;
        if (!h || !ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(D;;GA;;;WD)", SDDL_REVISION_1, &nobody, nullptr)
            || !SetKernelObjectSecurity(h, DACL_SECURITY_INFORMATION, nobody)) return;
        LocalFree(nobody);
        CloseHandle(h);
        // GitHub's runner holds the debug privilege, which opens everything; an ordinary program doesn't have it
        HANDLE token = nullptr;
        TOKEN_PRIVILEGES off{};
        off.PrivilegeCount = 1;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token)
            || !LookupPrivilegeValueW(nullptr, L"SeDebugPrivilege", &off.Privileges[0].Luid)
            || !AdjustTokenPrivileges(token, FALSE, &off, 0, nullptr, nullptr)) return;
        CloseHandle(token);
        ok = !OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
    }
    ~ClosedProgram() { m_process.kill(); m_process.waitForFinished(); }
    bool ok = false;

private:
    QProcess m_process;
};

// Real in everything but the elevation answer.
class LiveSystem : public System
{
public:
    using System::System;
    std::optional<Point> crashAt;
    Elevation elevation() const override { return Elevation::Normal; }
    int patienceMs() const override { return 60 * 1000; }
    void removeRecord(const QString &app) override { if (!m_crashed) System::removeRecord(app); }
    void removeRunFolder(const QString &name) override { if (!m_crashed) System::removeRunFolder(name); }
    void reached(Point p) override { if (crashAt == p) { m_crashed = true; throw Crash(); } }

private:
    bool m_crashed = false;
};

// Which installers and uninstallers are running, and since when.
QByteArray running()
{
    QProcess list;
    list.start(QStringLiteral("pwsh"), {QStringLiteral("-NoProfile"), QStringLiteral("-Command"),
        QStringLiteral("Get-CimInstance Win32_Process | Where-Object { $_.Name -match 'installer|unins|_iu|setup|\\.tmp|WerFault|tst_' } | "
                       "ForEach-Object { \"$($_.ProcessId) parent $($_.ParentProcessId) since $($_.CreationDate.ToString('HH:mm:ss.fff')) threads $($_.ThreadCount) window '$((Get-Process -Id $_.ProcessId).MainWindowTitle)' $($_.CommandLine)\" }")});
    list.waitForFinished(60000);
    return list.readAllStandardOutput();
}
void stuck() { qFatal("the installer didn't end; running:\n%s", running().constData()); }

std::optional<Refusal> refusal(const std::variant<PreparedInstall, Refused> &r)
{
    if (const auto *no = std::get_if<Refused>(&r)) { qInfo("refused: %s", qPrintable(no->detail)); return no->why; }
    return std::nullopt;
}
std::optional<Refusal> refusal(const std::variant<Outcome, Refused> &r)
{
    if (const auto *no = std::get_if<Refused>(&r)) { qInfo("refused: %s", qPrintable(no->detail)); return no->why; }
    return std::nullopt;
}
QStringList named(const Recovery &r)
{
    QStringList l;
    for (const Unresolved &u : r.unresolved) l << QStringLiteral("%1 %2").arg(u.app).arg(int(u.why));
    return l;
}
void installsFor(World &w, Scope scope, const QString &version) { w.entries.entries = {entry(scope, version, 200)}; }

} // namespace
Q_DECLARE_METATYPE(icesuite::Inventory)

class TstRunner : public QObject
{
    Q_OBJECT
    QTemporaryDir m_dir;
    QString m_download;                        // an unsigned program: this one
    int m_uninstalls = 0;

    // one folder per test and row, the same each time it is asked for within one
    QString data()
    {
        const QByteArray tag(QTest::currentDataTag());
        return m_dir.filePath(QStringLiteral("%1-%2").arg(QLatin1String(QTest::currentTestFunction())).arg(qHash(tag, 0), 0, 16));
    }
    static QString installer(const char *name) { return QDir(qEnvironmentVariable("ICESUITE_TEST_INSTALLERS")).filePath(QString::fromLatin1(name)); }
    void uninstall(const QString &app)
    {
        const QString log = QDir::toNativeSeparators(m_dir.filePath(QStringLiteral("uninstall-%1.txt").arg(++m_uninstalls)));
        const QList<InstalledApp> before = findInstalled(app).entries;
        for (const InstalledApp &a : before) {
            // its path comes from the entry: it is unins001.exe when an earlier uninstall was still tidying up
            const int code = QProcess::execute(QString(a.uninstallCommand).remove(u'"'),
                                               {QStringLiteral("/VERYSILENT"), QStringLiteral("/SUPPRESSMSGBOXES"), QStringLiteral("/NORESTART"), QStringLiteral("/LOG=") + log});
            if (code != 0) qWarning("the uninstaller answered %d; its log:\n%s", code, QFile::exists(log) ? readFile(log).constData() : "(none)");
        }
        // Inno's uninstaller goes on in a copy of itself after the first program has ended: wait for the folder too
        const auto gone = [&] {
            return findInstalled(app).entries.isEmpty()
                && std::none_of(before.begin(), before.end(), [](const InstalledApp &a) { return QDir(a.location).exists(); });
        };
        if (!QTest::qWaitFor(gone, 20000))
        {
            const InstalledApp a = findInstalled(app).entries.value(0);
            const qint64 ms = qint64(a.changed / 10000) - 11644473600000;
            qFatal("still listed: version %s, changed %s\nfolder: %s\nrunning:\n%s", qPrintable(a.version),
                   qPrintable(QDateTime::fromMSecsSinceEpoch(ms, QTimeZone::utc()).toString(QStringLiteral("HH:mm:ss.zzz"))),
                   qPrintable(QDir(a.location).entryList(QDir::Files).join(u' ')), running().constData());
        }
    }

private slots:
    void initTestCase()
    {
        m_download = m_dir.filePath(QStringLiteral("download.exe"));
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), m_download));
    }

    // --- judging ---

    void judging_data()
    {
        QTest::addColumn<Inventory>("before");
        QTest::addColumn<Inventory>("after");
        QTest::addColumn<int>("exitCode");           // -1: not known
        QTest::addColumn<int>("result");
        const auto inv = [](QList<InstalledApp> l, const QString &error = {}) { Inventory i; i.entries = l; i.error = error; return i; };
        const auto user = [](const char *v, quint64 t) { return entry(Scope::User, QString::fromLatin1(v), t); };
        const auto all = [](const char *v, quint64 t) { return entry(Scope::Machine, QString::fromLatin1(v), t); };
        const auto row = [](const char *name, const Inventory &b, const Inventory &a, int code, Result r) { QTest::newRow(name) << b << a << code << int(r); };
        row("new", inv({}), inv({user("1.0.0", 2)}), 0, Result::Installed);
        row("update", inv({user("0.9.0", 1)}), inv({user("1.0.0", 2)}), 0, Result::Installed);
        row("repair", inv({user("1.0.0", 1)}), inv({user("1.0.0", 2)}), 0, Result::Installed);
        row("says fine, did nothing", inv({user("1.0.0", 1)}), inv({user("1.0.0", 1)}), 0, Result::NotInstalled);
        row("says fine, not there", inv({}), inv({}), 0, Result::NotInstalled);
        row("says fine, another version", inv({}), inv({user("0.9.0", 2)}), 0, Result::NotInstalled);
        row("restart needed", inv({}), inv({user("1.0.0", 2)}), 3010, Result::InstalledRestartNeeded);
        row("restart needed, not there", inv({}), inv({}), 3010, Result::NotInstalled);
        row("restart first", inv({}), inv({}), 8, Result::RestartFirst);
        row("failed", inv({}), inv({}), 5, Result::Failed);
        row("failed, though listed", inv({}), inv({user("1.0.0", 2)}), 5, Result::Failed);
        row("for everyone", inv({}), inv({all("1.0.0", 2)}), 0, Result::InstalledForAllUsers);
        row("for this user and for everyone", inv({}), inv({user("1.0.0", 2), all("1.0.0", 2)}), 0, Result::InstalledForAllUsers);
        row("for everyone, changed", inv({all("1.0.0", 1)}), inv({all("1.0.0", 2)}), 0, Result::InstalledForAllUsers);
        row("for everyone, and it failed", inv({}), inv({all("1.0.0", 2)}), 5, Result::InstalledForAllUsers);
        row("for everyone, partly readable", inv({}), inv({all("1.0.0", 2)}, QStringLiteral("x")), 0, Result::InstalledForAllUsers);
        row("unreadable", inv({}), inv({}, QStringLiteral("x")), 0, Result::CantCheck);
        row("unreadable, though listed", inv({}), inv({user("1.0.0", 2)}, QStringLiteral("x")), 0, Result::CantCheck);
        row("after a crash, there", inv({}), inv({user("1.0.0", 2)}), -1, Result::SeemsInstalled);
        row("after a crash, not there", inv({}), inv({}), -1, Result::Interrupted);
        row("after a crash, unchanged", inv({user("1.0.0", 1)}), inv({user("1.0.0", 1)}), -1, Result::Interrupted);
        row("after a crash, for everyone", inv({}), inv({all("1.0.0", 2)}), -1, Result::InstalledForAllUsers);
    }
    void judging()
    {
        QFETCH(Inventory, before); QFETCH(Inventory, after); QFETCH(int, exitCode); QFETCH(int, result);
        const auto code = exitCode < 0 ? std::nullopt : std::optional<quint32>(quint32(exitCode));
        QCOMPARE(int(judge(before, after, QStringLiteral("1.0.0"), code)), result);
    }

    // --- refusals before anything starts ---

    void refusals_data()
    {
        using Change = std::function<void(TestSystem &, InstallRequest &)>;
        QTest::addColumn<int>("which");
        QTest::addColumn<int>("why");
        const auto row = [this](const char *name, Refusal why, Change change) {
            m_changes.push_back(change);
            QTest::newRow(name) << int(m_changes.size() - 1) << int(why);
        };
        m_changes.clear();
        row("for all users", Refusal::AllUsers, [](TestSystem &, InstallRequest &r) { r.scope = Scope::Machine; });
        row("started as administrator", Refusal::StartedElevated, [](TestSystem &s, InstallRequest &) { s.answer = Elevation::StartedElevated; });
        row("always administrator", Refusal::AlwaysElevated, [](TestSystem &s, InstallRequest &) { s.answer = Elevation::AlwaysElevated; });
        row("elevation unknown", Refusal::StartedElevated, [](TestSystem &s, InstallRequest &) { s.answer = Elevation::Unknown; });
        row("feed says nothing about installing", Refusal::NotInstallable, [](TestSystem &, InstallRequest &r) { r.installer.scopes.clear(); });
        row("another program's entry", Refusal::NotInstallable, [](TestSystem &, InstallRequest &r) { r.installer.identity.uninstallKey = QStringLiteral("Firefox"); });
        row("not an app id", Refusal::NotInstallable, [](TestSystem &, InstallRequest &r) { r.app = QStringLiteral("..\\x"); });
        row("interrupted before", Refusal::Unfinished, [](TestSystem &s, InstallRequest &r) { QVERIFY(s.saveRecord(r.app, "{}")); });
        row("list unreadable", Refusal::CantReadInstalled, [](TestSystem &s, InstallRequest &) { s.world.entries.error = QStringLiteral("no"); });
        row("there for all users", Refusal::InstalledForAll, [](TestSystem &s, InstallRequest &) { s.world.entries.entries = {entry(Scope::Machine, QStringLiteral("0.9.0"), 1)}; });
        row("open", Refusal::AppIsOpen, [](TestSystem &s, InstallRequest &) { s.world.entries.entries = {entry(Scope::User, QStringLiteral("0.9.0"), 1)}; s.open.names << QStringLiteral("app.exe"); });
        row("open or not, Windows can't say", Refusal::CantTellIfOpen, [](TestSystem &s, InstallRequest &) { s.world.entries.entries = {entry(Scope::User, QStringLiteral("0.9.0"), 1)}; s.open.known = false; });
        row("older", Refusal::Older, [](TestSystem &s, InstallRequest &) { s.world.entries.entries = {entry(Scope::User, QStringLiteral("1.1.0"), 1)}; });
        row("installed version unreadable", Refusal::Older, [](TestSystem &s, InstallRequest &) { s.world.entries.entries = {entry(Scope::User, QStringLiteral("?"), 1)}; });
        row("download gone", Refusal::FolderFailed, [](TestSystem &, InstallRequest &r) { r.downloadedFile += QStringLiteral(".missing"); });
        row("download longer than the feed says", Refusal::FolderFailed, [](TestSystem &, InstallRequest &r) { r.installer.size -= 1; });
        row("wrong checksum", Refusal::CheckFailed, [](TestSystem &, InstallRequest &r) { r.installer.sha256[0] = char(r.installer.sha256[0] ^ 1); });
        row("another app's installer", Refusal::WrongApp, [](TestSystem &s, InstallRequest &) { s.fileName = QStringLiteral("IceFin Player"); });
        row("the name in other letters", Refusal::WrongApp, [](TestSystem &s, InstallRequest &) { s.fileName = kApp.toUpper(); });
        row("no name in the file or the feed", Refusal::WrongApp, [](TestSystem &s, InstallRequest &r) { s.fileName.clear(); r.name.clear(); });
        row("another version in the file", Refusal::WrongVersion, [](TestSystem &s, InstallRequest &) { s.fileVersion = QStringLiteral("0.9.0"); });
        row("no version in the file", Refusal::WrongVersion, [](TestSystem &s, InstallRequest &) { s.fileVersion.clear(); });
    }
    void refusals()
    {
        QFETCH(int, which); QFETCH(int, why);
        World w;
        TestSystem s(data(), w);
        InstallRequest r = requestFor(m_download, QStringLiteral("1.0.0"));
        m_changes[size_t(which)](s, r);
        const auto no = refusal(prepare(s, r));
        QVERIFY(no.has_value());
        QCOMPARE(int(*no), why);
        QVERIFY(s.runFolders().isEmpty());               // nothing left behind
        QVERIFY(s.lastArguments.isEmpty());              // nothing started
    }

    void askedForOlderIsAllowed()
    {
        World w;
        w.entries.entries = {entry(Scope::User, QStringLiteral("1.1.0"), 1)};
        TestSystem s(data(), w);
        InstallRequest r = requestFor(m_download, QStringLiteral("1.0.0"));
        r.personAskedForOlder = true;
        QVERIFY(!refusal(prepare(s, r)));
    }

    void oneInstallOfAnAppAtATime()
    {
        World w;
        TestSystem s(data(), w), other(data(), w);
        const InstallRequest r = requestFor(m_download, QStringLiteral("1.0.0"));
        {
            const auto first = prepare(s, r);
            QVERIFY(!refusal(first));
            QCOMPARE(int(refusal(prepare(other, r)).value()), int(Refusal::Busy));
            QVERIFY(recover(other).outcomes.empty());                 // and cleaning up leaves its folder alone
            QCOMPARE(s.runFolders().size(), qsizetype(1));
            QVERIFY(QFile::exists(std::get<PreparedInstall>(first).program()));
        }
        QVERIFY(s.runFolders().isEmpty());
        QVERIFY(!refusal(prepare(other, r)));
    }

    // --- refusals and results of running ---

    void refusalsAtTheStart_data()
    {
        QTest::addColumn<int>("which");
        QTest::addColumn<int>("why");
        const auto row = [this](const char *name, Refusal why, std::function<void(TestSystem &, InstallRequest &)> change) {
            m_changes.push_back(change);
            QTest::newRow(name) << int(m_changes.size() - 1) << int(why);
        };
        m_changes.clear();
        row("elevated meanwhile", Refusal::StartedElevated, [](TestSystem &s, InstallRequest &) { s.answer = Elevation::StartedElevated; });
        row("installed meanwhile", Refusal::Changed, [](TestSystem &s, InstallRequest &) { installsFor(s.world, Scope::User, QStringLiteral("1.0.0")); });
        row("for all users meanwhile", Refusal::InstalledForAll, [](TestSystem &s, InstallRequest &) { installsFor(s.world, Scope::Machine, QStringLiteral("1.0.0")); });
        row("needs administrator rights", Refusal::NeedsElevation, [](TestSystem &s, InstallRequest &) { s.needsElevation = true; });
        row("doesn't start", Refusal::NotStarted, [](TestSystem &s, InstallRequest &) { s.wontStart = true; });
        row("another file started", Refusal::NotStarted, [](TestSystem &s, InstallRequest &) { s.startsOurFile = false; });
        row("no record possible", Refusal::NotStarted, [](TestSystem &s, InstallRequest &) { s.recordFails = true; });
    }
    void refusalsAtTheStart()
    {
        QFETCH(int, which); QFETCH(int, why);
        World w;
        w.installs = [](World &x) { installsFor(x, Scope::User, QStringLiteral("9.9.9")); };
        TestSystem s(data(), w);
        InstallRequest r = requestFor(m_download, QStringLiteral("1.0.0"));
        auto p = prepare(s, r);
        QVERIFY(!refusal(p));
        m_changes[size_t(which)](s, r);
        const auto no = refusal(run(s, std::move(std::get<PreparedInstall>(p))));
        QVERIFY(no.has_value());
        QCOMPARE(int(*no), why);
        QVERIFY(!w.processAlive);                        // what was started paused is gone
        QVERIFY(s.runFolders().isEmpty());
        QVERIFY(s.recordedApps().isEmpty());
    }

    void aRunEndsWithItsResultAndNothingLeft()
    {
        World w;
        w.timeouts = 3;
        w.installs = [](World &x) { installsFor(x, Scope::User, QStringLiteral("1.0.0")); };
        TestSystem s(data(), w);
        auto p = prepare(s, requestFor(m_download, QStringLiteral("1.0.0")));
        QVERIFY(!refusal(p));
        int told = 0;
        const auto r = run(s, std::move(std::get<PreparedInstall>(p)), [&] { ++told; });
        QVERIFY(std::holds_alternative<Outcome>(r));
        QCOMPARE(int(std::get<Outcome>(r).result), int(Result::Installed));
        QCOMPARE(told, 1);                               // "still running" is said once
        QVERIFY(s.lastArguments.contains(QStringLiteral("/CURRENTUSER")) && s.lastArguments.contains(QStringLiteral("/NORESTART")));
        QVERIFY(s.runFolders().isEmpty());
        QVERIFY(s.recordedApps().isEmpty());
        QVERIFY(!refusal(prepare(s, requestFor(m_download, QStringLiteral("1.0.0")))));     // the lock is free again
    }

    void whenWaitingFailsNothingIsCleanedUp()
    {
        World w;
        w.waitFails = true;
        TestSystem s(data(), w);
        auto p = prepare(s, requestFor(m_download, QStringLiteral("1.0.0")));
        const auto r = run(s, std::move(std::get<PreparedInstall>(p)));
        QCOMPARE(int(std::get<Outcome>(r).result), int(Result::CantCheck));
        QVERIFY(w.processAlive);                         // it may still be working
        QCOMPARE(s.runFolders().size(), qsizetype(1));
        QCOMPARE(s.recordedApps().size(), qsizetype(1));
        QVERIFY(recover(s).outcomes.empty());                     // still can't: leave it
        QCOMPARE(s.runFolders().size(), qsizetype(1));
        w.waitFails = false;
        w.installs = [](World &x) { installsFor(x, Scope::User, QStringLiteral("1.0.0")); };
        const auto later = recover(s).outcomes;
        QCOMPARE(later.size(), size_t(1));
        QCOMPARE(int(later[0].result), int(Result::Installed));
        QVERIFY(s.runFolders().isEmpty() && s.recordedApps().isEmpty());
    }

    // --- crashes ---

    void crashes_data()
    {
        QTest::addColumn<int>("point");
        QTest::addColumn<bool>("powerCut");              // the installer is gone too
        QTest::addColumn<int>("result");                 // -1: nothing to report
        using P = System::Point;
        QTest::newRow("before the record") << int(P::Started) << false << -1;
        QTest::newRow("after the record, before it may run") << int(P::Recorded) << false << int(Result::Interrupted);
        QTest::newRow("during the install, it goes on") << int(P::LetGo) << false << int(Result::Installed);
        QTest::newRow("during the install, power cut") << int(P::LetGo) << true << int(Result::Interrupted);
        QTest::newRow("after the install") << int(P::Ended) << false << int(Result::SeemsInstalled);
        QTest::newRow("before the clean-up") << int(P::Judged) << false << int(Result::SeemsInstalled);
    }
    void crashes()
    {
        QFETCH(int, point); QFETCH(bool, powerCut); QFETCH(int, result);
        World w;
        w.installs = [](World &x) { installsFor(x, Scope::User, QStringLiteral("1.0.0")); };
        const InstallRequest request = requestFor(m_download, QStringLiteral("1.0.0"));
        bool crashed = false;
        {
            TestSystem s(data(), w);
            s.crashAt = System::Point(point);
            auto p = prepare(s, request);
            QVERIFY(!refusal(p));
            try { (void)run(s, std::move(std::get<PreparedInstall>(p))); } catch (const Crash &) { crashed = true; }
        }
        QVERIFY(crashed);
        if (powerCut) w.processAlive = false;
        TestSystem next(data(), w);
        QCOMPARE(next.runFolders().size(), qsizetype(1));                 // the crash did leave it
        if (result >= 0) QCOMPARE(int(refusal(prepare(next, request)).value()), int(Refusal::Unfinished));
        const auto outcomes = recover(next).outcomes;
        QCOMPARE(outcomes.size(), size_t(result >= 0 ? 1 : 0));
        if (result >= 0) QCOMPARE(int(outcomes[0].result), result);
        QVERIFY(next.runFolders().isEmpty());
        QVERIFY(next.recordedApps().isEmpty());
        QVERIFY(recover(next).outcomes.empty());
        QVERIFY(!refusal(prepare(next, request)));                        // the same version again: a repair
    }

    // Leaves what a manager leaves that crashed while its installer goes on.
    void crashDuringInstall(World &w)
    {
        TestSystem s(data(), w);
        s.crashAt = System::Point::LetGo;
        auto p = prepare(s, requestFor(m_download, QStringLiteral("1.0.0")));
        QVERIFY(!refusal(p));
        try { (void)run(s, std::move(std::get<PreparedInstall>(p))); } catch (const Crash &) { return; }
        QFAIL("it didn't crash");
    }

    void aDamagedRecordDoesntCostARunningInstallerItsFolder()
    {
        World w;
        crashDuringInstall(w);
        w.secondProgram = 1000;                                           // the installer goes on
        TestSystem s(data(), w);
        QVERIFY(s.saveRecord(kApp, "{ damaged"));
        (void)recover(s);
        QCOMPARE(s.runFolders().size(), qsizetype(1));
        QCOMPARE(s.recordedApps().size(), qsizetype(1));                       // without it, the folder would be a mere leftover
        w.secondProgram = 0;
        const auto outcomes = recover(s).outcomes;
        QCOMPARE(outcomes.size(), size_t(1));
        QCOMPARE(int(outcomes[0].result), int(Result::CantCheck));
        QVERIFY(s.runFolders().isEmpty() && s.recordedApps().isEmpty());
    }

    void anInstallIsOverWhenNothingOfItRuns()
    {
        World w;                                                          // someone ends the first program; the second goes on
        w.installs = [](World &x) { x.exitCode = 1; x.secondProgram = 3; };
        w.secondEnds = [](World &x) { installsFor(x, Scope::User, QStringLiteral("1.0.0")); };
        TestSystem s(data(), w);
        auto p = prepare(s, requestFor(m_download, QStringLiteral("1.0.0")));
        QVERIFY(!refusal(p));
        const auto r = run(s, std::move(std::get<PreparedInstall>(p)));
        QVERIFY(std::holds_alternative<Outcome>(r));
        QCOMPARE(w.secondProgram, 0);                                     // it waited for the second
        QCOMPARE(int(std::get<Outcome>(r).result), int(Result::SeemsInstalled));   // the first one's exit code says nothing
        QVERIFY(!std::get<Outcome>(r).exitCode);
        QVERIFY(s.runFolders().isEmpty() && s.recordedApps().isEmpty());
    }

    void whatCantBeToldIsLeftAlone()
    {
        World w;
        w.installs = [](World &x) { installsFor(x, Scope::User, QStringLiteral("1.0.0")); };
        TestSystem s(data(), w);
        auto p = prepare(s, requestFor(m_download, QStringLiteral("1.0.0")));
        QVERIFY(!refusal(p));
        s.secondUnknown = true;                                           // does anything still run from its folder? no idea
        const auto r = run(s, std::move(std::get<PreparedInstall>(p)));
        QCOMPARE(int(std::get<Outcome>(r).result), int(Result::CantCheck));
        const auto all = recover(s);
        QVERIFY(all.outcomes.empty());
        QCOMPARE(named(all), QStringList{QStringLiteral("%1 %2").arg(kApp).arg(int(Unresolved::MayStillRun))});
        QCOMPARE(s.runFolders().size(), qsizetype(1));
        QCOMPARE(s.recordedApps().size(), qsizetype(1));
        s.secondUnknown = false;
        QCOMPARE(recover(s).outcomes.size(), size_t(1));
        QVERIFY(s.runFolders().isEmpty() && s.recordedApps().isEmpty());
    }

    void aRecordThatCantBeOpenedStays()
    {
        World w;
        crashDuringInstall(w);
        w.processAlive = false;
        TestSystem s(data(), w);
        {
            const QString path = data() + QStringLiteral("/records/") + kApp + QStringLiteral(".json");
            const HANDLE h = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            QVERIFY(h != INVALID_HANDLE_VALUE);
            const auto all = recover(s);
            CloseHandle(h);
            QVERIFY(all.outcomes.empty());
            QCOMPARE(named(all), QStringList{QStringLiteral("%1 %2").arg(kApp).arg(int(Unresolved::RecordClosed))});
        }
        QCOMPARE(s.recordedApps().size(), qsizetype(1));
        QCOMPARE(recover(s).outcomes.size(), size_t(1));
    }

    void aNewerManagersRecordStays()
    {
        World w;
        crashDuringInstall(w);
        w.processAlive = false;
        TestSystem s(data(), w);
        const QByteArray ours = s.readRecord(kApp).bytes;
        QVERIFY(s.saveRecord(kApp, QByteArray(ours).replace("\"format\": 1", "\"format\": 2")));
        const auto all = recover(s);
        QVERIFY(all.outcomes.empty());
        QCOMPARE(named(all), QStringList{QStringLiteral("%1 %2").arg(kApp).arg(int(Unresolved::NewerManager))});
        QCOMPARE(s.recordedApps().size(), qsizetype(1));
        QCOMPARE(s.runFolders().size(), qsizetype(1));                    // nor is its folder ours to delete
    }

    void aRecordCantPutTextInTheWindow()
    {
        World w;
        crashDuringInstall(w);
        w.processAlive = false;
        TestSystem s(data(), w);
        const QByteArray good = s.readRecord(kApp).bytes;
        QVERIFY(good.contains("1.0.0"));
        QVERIFY(s.saveRecord(kApp, QByteArray(good).replace("\"version\": \"1.0.0\"", "\"version\": \"call 555 now\"")));
        const auto outcomes = recover(s).outcomes;
        QCOMPARE(outcomes.size(), size_t(1));
        QCOMPARE(int(outcomes[0].result), int(Result::CantCheck));
        QVERIFY(outcomes[0].version.isEmpty());
    }

    void thePersonCanSayItIsClosed()
    {
        World w;
        w.entries.entries = {entry(Scope::User, QStringLiteral("0.9.0"), 1)};
        w.installs = [](World &x) { installsFor(x, Scope::User, QStringLiteral("1.0.0")); };
        TestSystem s(data(), w);
        s.open.known = false;
        InstallRequest r = requestFor(m_download, QStringLiteral("1.0.0"));
        QCOMPARE(int(refusal(prepare(s, r)).value()), int(Refusal::CantTellIfOpen));
        r.personSaysClosed = true;
        auto p = prepare(s, r);
        QVERIFY(!refusal(p));
        const auto done = run(s, std::move(std::get<PreparedInstall>(p)));
        QVERIFY(!refusal(done));                                          // nor does run() ask again
        s.open.names << QStringLiteral("app.exe");                        // but an app that is seen open is open
        QCOMPARE(int(refusal(prepare(s, r)).value()), int(Refusal::AppIsOpen));
    }

    void oneThatDoesntEndHoldsUpNoOther()
    {
        const QString other = QStringLiteral("icesuite-other");           // after kApp in every list
        World w;
        crashDuringInstall(w);
        TestSystem s(data(), w);
        // the other app's installer is long gone
        QVERIFY(s.saveRecord(other, s.readRecord(kApp).bytes.replace("4242", "1").replace(s.runFolders().value(0).toLatin1(), "run-" + QByteArray(32, 'b'))));
        w.timeouts = 20;
        QStringList settled, still;
        const auto outcomes = recover(s, {[&](const Outcome &o) { settled << o.app; }, {}, [&](const QString &app) { still << app; }}).outcomes;
        QCOMPARE(settled, QStringList({other, kApp}));                    // each told as soon as it was known
        QCOMPARE(still, QStringList{kApp});
        QCOMPARE(outcomes.size(), size_t(2));
        QCOMPARE(outcomes[0].app, other);
        QCOMPARE(outcomes[1].app, kApp);
    }

    void whatCantBeSortedOutIsToldAtOnce()
    {
        const QString newer = QStringLiteral("icesuite-newer");
        World w;
        crashDuringInstall(w);
        TestSystem s(data(), w);
        QVERIFY(s.saveRecord(newer, "{\"format\": 9}"));
        w.timeouts = 1000000;                                             // the first app's installer never ends
        QStringList news;
        const auto all = recover(s, {{}, [&](const Unresolved &u) { news << u.app; }, [&](const QString &app) { news << app; s.stopWaiting(); }});
        QCOMPARE(news, QStringList({newer, kApp}));
        QCOMPARE(named(all), QStringList{QStringLiteral("%1 %2").arg(newer).arg(int(Unresolved::NewerManager))});
    }

    // A newer manager may keep its folder's name elsewhere: then no folder is known to be a leftover.
    void aNewerRecordWithoutAFolderKeepsThemAll()
    {
        World w;
        crashDuringInstall(w);
        w.processAlive = false;
        TestSystem s(data(), w);
        QVERIFY(s.saveRecord(kApp, "{\"format\": 9}"));
        (void)recover(s);
        QCOMPARE(s.runFolders().size(), qsizetype(1));
    }

    void closingTheWindowEndsTheWaitNotTheInstall()
    {
        World w;
        w.timeouts = 1000000;
        w.installs = [](World &x) { installsFor(x, Scope::User, QStringLiteral("1.0.0")); };
        {
            TestSystem s(data(), w);
            auto p = prepare(s, requestFor(m_download, QStringLiteral("1.0.0")));
            QVERIFY(!refusal(p));
            const auto r = run(s, std::move(std::get<PreparedInstall>(p)), [&] { s.stopWaiting(); });
            QCOMPARE(int(std::get<Outcome>(r).result), int(Result::CantCheck));
            QVERIFY(recover(s).outcomes.empty());                         // it doesn't start waiting again either
        }
        QVERIFY(w.processAlive);
        w.timeouts = 0;
        TestSystem next(data(), w);
        const auto outcomes = recover(next).outcomes;
        QCOMPARE(outcomes.size(), size_t(1));
        QCOMPARE(int(outcomes[0].result), int(Result::Installed));
    }

    void aKilledFirstProgramsCodeIsNeverUsed()
    {
        World w;                                                          // the second ends soon after
        w.installs = [](World &x) { x.exitCode = 1; x.secondProgram = 2; };
        w.secondEnds = [](World &x) { installsFor(x, Scope::User, QStringLiteral("1.0.0")); };
        TestSystem s(data(), w);
        auto p = prepare(s, requestFor(m_download, QStringLiteral("1.0.0")));
        const auto r = run(s, std::move(std::get<PreparedInstall>(p)));
        QCOMPARE(int(std::get<Outcome>(r).result), int(Result::SeemsInstalled));
    }

    void oneSightingDoesntCostTheExitCode()
    {
        World w;                                                          // still listed for a moment after its end
        w.installs = [](World &x) { installsFor(x, Scope::User, QStringLiteral("1.0.0")); x.secondProgram = 1; };
        TestSystem s(data(), w);
        auto p = prepare(s, requestFor(m_download, QStringLiteral("1.0.0")));
        const auto r = run(s, std::move(std::get<PreparedInstall>(p)));
        QCOMPARE(int(std::get<Outcome>(r).result), int(Result::Installed));
    }

    void closingTheWindowStartsNothing_data()
    {
        QTest::addColumn<int>("point");
        QTest::newRow("while preparing") << -1;
        QTest::newRow("started, still paused") << int(System::Point::Started);
        QTest::newRow("just before it runs") << int(System::Point::Recorded);
    }
    void closingTheWindowStartsNothing()
    {
        QFETCH(int, point);
        World w;
        bool ran = false;
        w.installs = [&](World &) { ran = true; };
        TestSystem s(data(), w);
        auto p = prepare(s, requestFor(m_download, QStringLiteral("1.0.0")));
        QVERIFY(!refusal(p));
        if (point < 0) s.stopWaiting();
        else s.stopAt = System::Point(point);
        const auto r = run(s, std::move(std::get<PreparedInstall>(p)));
        QCOMPARE(int(refusal(r).value()), int(Refusal::Closing));
        QVERIFY(!ran && !w.processAlive);
        QVERIFY(s.recordedApps().isEmpty() && s.runFolders().isEmpty());
    }

    void aRepairCanStartAsSoonAsTheResultIsTold()
    {
        World w;
        crashDuringInstall(w);
        w.processAlive = false;
        TestSystem s(data(), w);
        std::optional<Refusal> no = Refusal::NotStarted;
        (void)recover(s, {[&](const Outcome &) { no = refusal(prepare(s, requestFor(m_download, QStringLiteral("1.0.0")))); }, {}, {}});
        QVERIFY(!no);
    }

    void theRecordGoesBeforeTheLock()
    {
        World w;
        w.installs = [](World &x) { installsFor(x, Scope::User, QStringLiteral("1.0.0")); };
        TestSystem s(data(), w);
        auto p = prepare(s, requestFor(m_download, QStringLiteral("1.0.0")));
        QVERIFY(!refusal(p));
        (void)run(s, std::move(std::get<PreparedInstall>(p)));
        QVERIFY(s.recordedApps().isEmpty());
        QVERIFY(s.lockedWhenRecordWent);
    }

    void aRecordAnotherManagerFinishedIsNotJudgedAgain()
    {
        World w;
        crashDuringInstall(w);
        w.processAlive = false;
        TestSystem s(data(), w), other(data(), w);
        s.whenLocked = [&] { other.System::removeRecord(kApp); };
        QVERIFY(recover(s).outcomes.empty());
    }

    void recoveringDoesNothingAsAdministrator()
    {
        World w;
        TestSystem s(data(), w);
        QVERIFY(s.saveRecord(kApp, "{}"));
        s.answer = Elevation::AlwaysElevated;
        QVERIFY(recover(s).outcomes.empty());
        QCOMPARE(s.recordedApps().size(), qsizetype(1));
        s.answer = Elevation::Normal;
        const auto outcomes = recover(s).outcomes;                                 // an unreadable record: said, and gone
        QCOMPARE(outcomes.size(), size_t(1));
        QCOMPARE(int(outcomes[0].result), int(Result::CantCheck));
        QVERIFY(s.recordedApps().isEmpty());
    }

    // --- the real Windows layer ---

    void theElevatedDecision_data()
    {
        QTest::addColumn<bool>("answered");
        QTest::addColumn<bool>("flag");
        QTest::addColumn<bool>("administrator");
        QTest::addColumn<bool>("highIntegrity");
        QTest::addColumn<bool>("byPrompt");
        QTest::addColumn<int>("elevation");
        const auto row = [](const char *name, bool answered, bool flag, bool admin, bool high, bool prompt, Elevation e) {
            QTest::newRow(name) << answered << flag << admin << high << prompt << int(e);
        };
        row("an ordinary program", true, false, false, false, false, Elevation::Normal);
        row("only Windows' flag", true, true, false, false, false, Elevation::AlwaysElevated);
        row("only the group", true, false, true, false, false, Elevation::AlwaysElevated);
        row("only the integrity", true, false, false, true, false, Elevation::AlwaysElevated);
        row("only a start by prompt", true, false, false, false, true, Elevation::StartedElevated);
        row("run as administrator", true, true, true, true, true, Elevation::StartedElevated);
        row("no UAC, or the built-in Administrator", true, true, true, true, false, Elevation::AlwaysElevated);
        row("no answer", false, false, false, false, false, Elevation::Unknown);
    }
    void theElevatedDecision()
    {
        QFETCH(bool, answered); QFETCH(bool, flag); QFETCH(bool, administrator); QFETCH(bool, highIntegrity); QFETCH(bool, byPrompt); QFETCH(int, elevation);
        const auto signs = answered ? std::optional(RightsSigns{flag, administrator, highIntegrity, byPrompt}) : std::nullopt;
        QCOMPARE(int(judgeElevation(signs)), elevation);
    }

    void elevatedMeansNo()
    {
        if (qEnvironmentVariable("ICESUITE_TEST_MAY_CHANGE_SYSTEM") != u"1") QSKIP("expects GitHub's runner, where everything is elevated");
        System real(data());                                              // nothing replaced
        QCOMPARE(int(real.elevation()), int(Elevation::AlwaysElevated));
        QCOMPARE(int(refusal(prepare(real, requestFor(m_download, QStringLiteral("1.0.0")))).value()), int(Refusal::AlwaysElevated));
        QVERIFY(real.runFolders().isEmpty());
        QVERIFY(real.saveRecord(kApp, "{}"));
        QVERIFY(recover(real).outcomes.empty());
        QCOMPARE(real.recordedApps().size(), qsizetype(1));               // it touched nothing
    }

    void whatRunsFromAFolderIsSeen()
    {
        System real(data());
        QVERIFY(real.openPrograms(data() + QStringLiteral("/nowhere")).none());
        QVERIFY(!real.openPrograms(QString()).known);
        QString error;
        auto f = real.makeRunFolder(&error);
        QVERIFY2(f, qPrintable(error));
        const QString program = f->temp + QStringLiteral("/second.exe"), folder = real.runFolderPath(f->name);
        QVERIFY(QFile::copy(qEnvironmentVariable("SystemRoot") + QStringLiteral("/System32/ping.exe"), program));
        QVERIFY(real.openPrograms(folder).none());
        QProcess second;
        second.start(program, {QStringLiteral("-n"), QStringLiteral("60"), QStringLiteral("127.0.0.1")});
        QVERIFY(second.waitForStarted());
        QCOMPARE(real.openPrograms(folder).names, QStringList{QStringLiteral("second.exe")});
        f->inUse.reset();                                                 // as after a crash of ours
        real.removeRunFolder(f->name);
        QVERIFY(QFile::exists(program));
        QCOMPARE(real.runFolders().size(), qsizetype(1));
        second.kill();
        QVERIFY(second.waitForFinished());
        QTRY_VERIFY((real.removeRunFolder(f->name), real.runFolders().isEmpty()));
    }

    // As an installer looks that runs with another account's administrator rights: there, but not to be opened.
    void anInstallerWeCantOpenMeansCantTell()
    {
        if (qEnvironmentVariable("ICESUITE_TEST_MAY_CHANGE_SYSTEM") != u"1") QSKIP("CI only");
        System real(data());
        QString error;
        auto f = real.makeRunFolder(&error), other = real.makeRunFolder(&error);
        QVERIFY2(f && other, qPrintable(error));
        const QString mine = installerName(f->name);
        QCOMPARE(QFileInfo(f->installer).fileName(), mine + QStringLiteral(".exe"));
        for (const QString &ending : {QStringLiteral(".exe"), QStringLiteral(".tmp")}) {
            const ClosedProgram p(m_dir.filePath(mine + ending));
            QVERIFY(p.ok);
            QVERIFY(!real.openPrograms(real.runFolderPath(f->name)).known);
            QVERIFY(real.openPrograms(real.runFolderPath(other->name)).none());   // it holds up no other install
        }
        QVERIFY(real.openPrograms(real.runFolderPath(f->name)).none());
    }

    void someoneElsesInstallerHoldsUpNothing()
    {
        if (qEnvironmentVariable("ICESUITE_TEST_MAY_CHANGE_SYSTEM") != u"1") QSKIP("CI only");
        System real(data());
        QString error;
        auto f = real.makeRunFolder(&error);
        QVERIFY2(f, qPrintable(error));
        const ClosedProgram p(m_dir.filePath(QStringLiteral("installer.exe")));
        QVERIFY(p.ok);
        QVERIFY(real.openPrograms(real.runFolderPath(f->name)).none());
    }

    // The app is open in another account: we see a program of that name and nothing more, so the person is asked.
    void anAppOpenInAnotherAccountMeansCantTell()
    {
        if (qEnvironmentVariable("ICESUITE_TEST_MAY_CHANGE_SYSTEM") != u"1") QSKIP("CI only");
        System real(data());
        const QString folder = data() + QStringLiteral("-app");
        QVERIFY(QDir().mkpath(folder + QStringLiteral("/bin")));
        const ClosedProgram p(m_dir.filePath(QStringLiteral("someones-app.exe")));
        QVERIFY(p.ok);
        QVERIFY(real.openPrograms(folder).none());
        writeFile(folder + QStringLiteral("/bin/Someones-App.exe"), "x");
        QVERIFY(!real.openPrograms(folder).known);
    }

    void aRecordThatIsBeingReadGoesAllTheSame()
    {
        System real(data());
        QVERIFY(real.saveRecord(kApp, "{}"));
        const QString path = data() + QStringLiteral("/records/") + kApp + QStringLiteral(".json");
        const HANDLE h = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        QVERIFY(h != INVALID_HANDLE_VALUE);
        std::thread reader([h] { Sleep(200); CloseHandle(h); });
        real.removeRecord(kApp);
        reader.join();
        QVERIFY(real.recordedApps().isEmpty());
    }

    void messagesHoldNoPath()
    {
        QString error;
        QVERIFY(!VerifiedFile::open(QStringLiteral("C:/Users/someone/a.exe"), &error));   // pii-scan: allow (a made-up name)
        QVERIFY(!error.isEmpty());
        QVERIFY2(!error.contains(u"someone") && !error.contains(u':'), qPrintable(error));
    }

    void cleaningUpNeverFollowsALink()
    {
        System real(data());
        QString error;
        auto f = real.makeRunFolder(&error);
        QVERIFY2(f, qPrintable(error));
        const QString outside = data() + QStringLiteral("-outside");
        QVERIFY(QDir().mkpath(outside));
        writeFile(outside + QStringLiteral("/keep.txt"), "x");
        QCOMPARE(QProcess::execute(QStringLiteral("cmd"), {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
                                                           QDir::toNativeSeparators(f->temp + QStringLiteral("/link")), QDir::toNativeSeparators(outside)}), 0);
        real.removeRunFolder(f->name);
        QCOMPARE(real.runFolders().size(), qsizetype(1));                 // in use: left alone
        f->inUse.reset();
        real.removeRunFolder(f->name);
        QVERIFY(real.runFolders().isEmpty());
        QVERIFY(QFile::exists(outside + QStringLiteral("/keep.txt")));
        // a link that has the name of a run folder is no run folder
        const QString name = QStringLiteral("run-") + QString(32, u'a');
        QCOMPARE(QProcess::execute(QStringLiteral("cmd"), {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
                                                           QDir::toNativeSeparators(data() + QStringLiteral("/runs/") + name), QDir::toNativeSeparators(outside)}), 0);
        real.removeRunFolder(name);
        QVERIFY(QFile::exists(outside + QStringLiteral("/keep.txt")));
        QDir().rmdir(data() + QStringLiteral("/runs/") + name);
    }

    void aLinkIsNoDownload()
    {
        if (qEnvironmentVariable("ICESUITE_TEST_MAY_CHANGE_SYSTEM") != u"1") QSKIP("making a file link needs administrator rights; CI only");
        World w;
        TestSystem s(data(), w);
        const QString link = m_dir.filePath(QStringLiteral("link.exe"));
        QCOMPARE(QProcess::execute(QStringLiteral("cmd"), {QStringLiteral("/c"), QStringLiteral("mklink"), QDir::toNativeSeparators(link), QDir::toNativeSeparators(m_download)}), 0);
        QCOMPARE(int(refusal(prepare(s, requestFor(link, QStringLiteral("1.0.0")))).value()), int(Refusal::FolderFailed));
    }

    void aPausedProgramEndsWithUsAndGetsACleanEnvironment()
    {
        System real(data());
        QVERIFY(QDir().mkpath(data()));
        qputenv("ICESUITE_TEST_LEAK", "1");
        qputenv("__COMPAT_LAYER", "RunAsInvoker");
        const QString cmd = qEnvironmentVariable("SystemRoot") + QStringLiteral("\\System32\\cmd.exe"), out = QDir::toNativeSeparators(data() + QStringLiteral("/env.txt"));
        const QStringList args{QStringLiteral("/c"), QStringLiteral("set>") + out};
        QVERIFY2(!out.contains(u' '), "the test's own folder has a space");
        const QString windows = qEnvironmentVariable("SystemRoot");
        quint32 id = 0;
        quint64 start = 0;
        {
            auto s = real.startPaused(cmd, args, m_dir.path());
            QVERIFY2(s.process, qPrintable(s.error));
            id = s.process->id();
            start = s.process->startTime();
            QVERIFY(real.findProcess(id, start, windows) != nullptr);
            QVERIFY(real.findProcess(id, start + 1, windows) == nullptr); // the same number, another program
            QVERIFY(real.findProcess(id, start, m_dir.path()) == nullptr); // a program, but not from our folder
            QVERIFY(s.process->wait(200) == InstallerProcess::Wait::StillRunning);
        }
        QTRY_VERIFY(!real.findProcess(id, start, windows) || real.findProcess(id, start, windows)->wait(0) == InstallerProcess::Wait::Ended);
        QVERIFY(!QFile::exists(out));                                     // it never ran
        auto s = real.startPaused(cmd, args, m_dir.path());
        QVERIFY2(s.process, qPrintable(s.error));
        QVERIFY(s.process->letGo());
        QVERIFY(s.process->wait(20000) == InstallerProcess::Wait::Ended);
        QCOMPARE(s.process->exitCode().value(), quint32(0));
        const QString env = QString::fromLocal8Bit(readFile(out));
        QVERIFY2(env.contains(QStringLiteral("TEMP=") + QDir::toNativeSeparators(m_dir.path()), Qt::CaseInsensitive), qPrintable(env));
        QVERIFY(!env.contains(u"ICESUITE_TEST_LEAK") && !env.contains(u"__COMPAT_LAYER"));
        QVERIFY(env.contains(u"SystemRoot=", Qt::CaseInsensitive) && env.contains(u"LOCALAPPDATA=", Qt::CaseInsensitive));
        qunsetenv("__COMPAT_LAYER");
    }

    // --- real installers ---

    void aRealAppInstallsRepairsAndUpdates()
    {
        if (qEnvironmentVariable("ICESUITE_TEST_INSTALLERS").isEmpty()) QSKIP("ICESUITE_TEST_INSTALLERS not set");
        LiveSystem s(data());
        const auto install = [&](const char *file, const QString &version, bool older = false) -> std::variant<Outcome, Refused> {
            InstallRequest r = requestFor(installer(file), version);
            r.personAskedForOlder = older;
            auto p = prepare(s, r);
            if (auto *no = std::get_if<Refused>(&p)) return *no;
            return run(s, std::move(std::get<PreparedInstall>(p)), stuck);
        };
        const auto result = [](const std::variant<Outcome, Refused> &r) {
            if (const auto *no = std::get_if<Refused>(&r)) { qWarning("refused %d: %s", int(no->why), qPrintable(no->detail)); return -1; }
            return int(std::get<Outcome>(r).result);
        };
        QCOMPARE(result(install("good-1.0.0.exe", QStringLiteral("1.0.0"))), int(Result::Installed));
        QCOMPARE(result(install("good-1.0.0.exe", QStringLiteral("1.0.0"))), int(Result::Installed));       // a repair
        QCOMPARE(int(refusal(install("good-1.0.0.exe", QStringLiteral("9.0.0"))).value()), int(Refusal::WrongVersion));
        QCOMPARE(int(refusal(install("admin-1.0.0.exe", QStringLiteral("1.0.0"))).value()), int(Refusal::WrongApp));
        QCOMPARE(result(install("good-1.1.0.exe", QStringLiteral("1.1.0"))), int(Result::Installed));       // an update
        QCOMPARE(int(refusal(install("good-1.0.0.exe", QStringLiteral("1.0.0"))).value()), int(Refusal::Older));
        const Inventory inv = findInstalled(kApp);
        QCOMPARE(inv.entries.size(), qsizetype(1));
        QVERIFY(inv.entries[0].scope == Scope::User);
        QCOMPARE(inv.entries[0].version, QStringLiteral("1.1.0"));
        {
            QProcess open;                                                // the app is a copy of ping.exe
            open.start(QDir(inv.entries[0].location).filePath(QStringLiteral("app.exe")), {QStringLiteral("-n"), QStringLiteral("60"), QStringLiteral("127.0.0.1")});
            QVERIFY(open.waitForStarted());
            QCOMPARE(int(refusal(install("good-1.1.0.exe", QStringLiteral("1.1.0"))).value()), int(Refusal::AppIsOpen));
            open.kill();
            open.waitForFinished();
        }
        QVERIFY(s.runFolders().isEmpty() && s.recordedApps().isEmpty());
        uninstall(kApp);
    }

    void aRealInstallSurvivesOurCrash()
    {
        if (qEnvironmentVariable("ICESUITE_TEST_INSTALLERS").isEmpty()) QSKIP("ICESUITE_TEST_INSTALLERS not set");
        bool crashed = false;
        {
            LiveSystem s(data());
            s.crashAt = System::Point::LetGo;
            auto p = prepare(s, requestFor(installer("good-1.0.0.exe"), QStringLiteral("1.0.0")));
            QVERIFY(!refusal(p));
            try { (void)run(s, std::move(std::get<PreparedInstall>(p))); } catch (const Crash &) { crashed = true; }
        }
        QVERIFY(crashed);
        LiveSystem next(data());
        const auto outcomes = recover(next, {{}, {}, [](const QString &) { stuck(); }}).outcomes;
        QCOMPARE(outcomes.size(), size_t(1));
        QCOMPARE(int(outcomes[0].result), int(Result::Installed));
        QCOMPARE(outcomes[0].exitCode.value(), quint32(0));              // it waited for the installer, not only for the entry
        QVERIFY(next.runFolders().isEmpty() && next.recordedApps().isEmpty());
        uninstall(kApp);
    }

    // One app's interrupted install is waited for on a second thread, again and again, while another app is installed.
    void recoveringBesideAnInstall()
    {
        if (qEnvironmentVariable("ICESUITE_TEST_INSTALLERS").isEmpty()) QSKIP("ICESUITE_TEST_INSTALLERS not set");
        const QString slow = QStringLiteral("icesuite-live-slow");
        {
            LiveSystem s(data());
            s.crashAt = System::Point::LetGo;
            auto p = prepare(s, requestFor(installer("slow-1.0.0.exe"), QStringLiteral("1.0.0"), slow));
            QVERIFY(!refusal(p));
            try { (void)run(s, std::move(std::get<PreparedInstall>(p))); } catch (const Crash &) {}
        }
        LiveSystem s(data());
        std::atomic<bool> enough{false};
        std::vector<Outcome> outcomes;
        qsizetype unresolved = 0;
        int rounds = 0;
        std::thread second([&] {
            do {
                const Recovery r = recover(s);
                outcomes.insert(outcomes.end(), r.outcomes.begin(), r.outcomes.end());
                unresolved += qsizetype(r.unresolved.size());
                ++rounds;
            } while (!enough);
        });
        QList<int> results;
        for (int i = 0; i < 4; ++i) {                                     // the first beside the waiting, the last beside many short rounds
            auto p = prepare(s, requestFor(installer("good-1.0.0.exe"), QStringLiteral("1.0.0")));
            if (refusal(p)) { results << -1; continue; }
            const auto r = run(s, std::move(std::get<PreparedInstall>(p)), stuck);
            results << (refusal(r) ? -2 : int(std::get<Outcome>(r).result));
            if (i == 0) QTest::qWait(8000);
        }
        enough = true;
        second.join();
        qInfo("%d rounds", rounds);
        QCOMPARE(results, QList<int>(4, int(Result::Installed)));
        QCOMPARE(outcomes.size(), size_t(1));                             // the interrupted one, once
        QCOMPARE(outcomes[0].app, slow);
        QCOMPARE(int(outcomes[0].result), int(Result::Installed));
        QCOMPARE(unresolved, qsizetype(0));
        QVERIFY(s.recordedApps().isEmpty() && s.runFolders().isEmpty());
        uninstall(kApp);
        uninstall(slow);
    }

    // Someone ends the installer in Task Manager; its second program goes on and finishes.
    void aRealInstallWhoseFirstProgramIsEnded()
    {
        if (qEnvironmentVariable("ICESUITE_TEST_INSTALLERS").isEmpty()) QSKIP("ICESUITE_TEST_INSTALLERS not set");
        const QString app = QStringLiteral("icesuite-live-slow");         // sleeps 8 seconds before it copies its files
        LiveSystem s(data());
        auto p = prepare(s, requestFor(installer("slow-1.0.0.exe"), QStringLiteral("1.0.0"), app));
        QVERIFY(!refusal(p));
        const QString folder = s.runFolderPath(s.runFolders().value(0)), name = installerName(s.runFolders().value(0));
        bool ended = false;
        std::thread killer([&] {
            for (int i = 0; i < 100 && !ended; ++i) {
                Sleep(200);
                if (!s.openPrograms(folder).names.contains(name + QStringLiteral(".tmp"), Qt::CaseInsensitive)) continue;
                ended = QProcess::execute(QStringLiteral("taskkill"), {QStringLiteral("/F"), QStringLiteral("/IM"), name + QStringLiteral(".exe")}) == 0;
            }
        });
        const auto r = run(s, std::move(std::get<PreparedInstall>(p)), stuck);
        killer.join();
        QVERIFY(ended);
        QVERIFY(std::holds_alternative<Outcome>(r));
        QCOMPARE(int(std::get<Outcome>(r).result), int(Result::SeemsInstalled));
        QVERIFY(!std::get<Outcome>(r).exitCode);
        const Inventory inv = findInstalled(app);
        QCOMPARE(inv.entries.size(), qsizetype(1));
        QVERIFY(QFile::exists(QDir(inv.entries[0].location).filePath(QStringLiteral("app.exe"))));
        QVERIFY(s.recordedApps().isEmpty());
        QTRY_VERIFY((recover(s), s.runFolders().isEmpty()));              // what the ended program couldn't tidy up goes too
        uninstall(app);
    }

    // Built to demand administrator rights and to ignore /CURRENTUSER. This runner has the rights, so it does install for
    // everyone, and that must be noticed.
    void anInstallForEveryoneIsNoticed()
    {
        if (qEnvironmentVariable("ICESUITE_TEST_INSTALLERS").isEmpty()) QSKIP("ICESUITE_TEST_INSTALLERS not set");
        const QString app = QStringLiteral("icesuite-live-admin");
        LiveSystem s(data());
        auto p = prepare(s, requestFor(installer("admin-1.0.0.exe"), QStringLiteral("1.0.0"), app));
        QVERIFY(!refusal(p));
        const auto r = run(s, std::move(std::get<PreparedInstall>(p)), stuck);
        QVERIFY(std::holds_alternative<Outcome>(r));
        QCOMPARE(int(std::get<Outcome>(r).result), int(Result::InstalledForAllUsers));
        QCOMPARE(int(refusal(prepare(s, requestFor(installer("admin-1.0.0.exe"), QStringLiteral("1.0.0"), app))).value()), int(Refusal::InstalledForAll));
        uninstall(app);
    }

private:
    std::vector<std::function<void(TestSystem &, InstallRequest &)>> m_changes;
};

QTEST_GUILESS_MAIN(TstRunner)
#include "tst_runner.moc"
