// prepare(), run() and recover(): the decisions against a stand-in installer, then the real Windows layer with real
// installers, which CI builds and names in ICESUITE_TEST_INSTALLERS.
//
// One answer is replaced in most tests: whether this program is elevated. GitHub's runner always is, and the product refuses
// there; it has no switch for that. elevatedMeansNo() runs prepare() and recover() with nothing replaced and sees them
// refuse, and the decision itself is a table. What stays untested here is the real answer "normal": that needs the lab.
#include "removal.h"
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
#include <tlhelp32.h>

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
    bool tied = false;                           // Windows would end it with us, even once let go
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
    bool endsWithUs() const override { return m_w.tied; }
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
    bool uninstallerUnknown = false;             // someone's uninstaller runs that we may not look at
    OpenPrograms openUninstallers(const QString &, const QString &, quint64) const override
    {
        return uninstallerUnknown ? OpenPrograms{{}, false} : openPrograms(QStringLiteral("/runs/run-"));
    }
    bool oldDriveGone = false;
    Remains remains(const QString &uninstaller) const override
    {
        Remains r;
        r.known = false;
        return oldDriveGone ? r : System::remains(uninstaller);
    }
    std::optional<QStringList> planned = QStringList();
    std::optional<QStringList> plannedChanges() const override { return planned; }
    QString standard;
    QString standardFolder(const QString &) const override { return standard; }
    qint64 started = 1000000;
    qint64 startedAt() const override { return started; }
    std::function<void()> whenPaused;
    void pause(int) const override { if (whenPaused) whenPaused(); }
    std::optional<Point> savesFailFrom;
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
    QString lastProgram;
    Started startPaused(const QString &program, const QStringList &arguments, const QString &) override
    {
        lastProgram = program;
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
        if (savesFailFrom == p) recordFails = true;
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
// The stand-in's app to remove, with real files. Windows' entry names them.
InstalledApp appIn(const QString &folder, quint64 changed = 1)
{
    if (!QDir().mkpath(folder)) qFatal("can't make the app's folder");
    QFile::remove(folder + QStringLiteral("/unins000.exe"));
    if (!QFile::copy(qEnvironmentVariable("SystemRoot") + QStringLiteral("/System32/ping.exe"), folder + QStringLiteral("/unins000.exe"))) qFatal("can't copy a program");
    QFile::setPermissions(folder + QStringLiteral("/unins000.exe"), QFile::ReadOwner | QFile::WriteOwner);
    writeFile(folder + QStringLiteral("/unins000.dat"), "x");
    writeFile(folder + QStringLiteral("/app.exe"), "x");
    InstalledApp a = entry(Scope::User, QStringLiteral("1.0.0"), changed);
    a.location = QDir::toNativeSeparators(folder) + u'\\';
    a.uninstallCommand = u'"' + QDir::toNativeSeparators(folder + QStringLiteral("/unins000.exe")) + u'"';
    return a;
}
// Inno Setup's order: the entry, the files, the .dat, the .exe, the folder
void entryGoes(World &w) { w.entries.entries.clear(); }
void filesGo(const QString &folder) { QFile::remove(folder + QStringLiteral("/app.exe")); }
void datGoes(const QString &folder) { QFile::remove(folder + QStringLiteral("/unins000.dat")); }
void exeGoes(const QString &folder) { QFile::remove(folder + QStringLiteral("/unins000.exe")); }
void allGoes(World &w, const QString &folder)
{
    entryGoes(w);
    filesGo(folder);
    datGoes(folder);
    exeGoes(folder);
    QDir().rmdir(folder);
}
std::optional<Refusal> refusal(const std::variant<PreparedRemoval, Refused> &r)
{
    if (const auto *no = std::get_if<Refused>(&r)) { qInfo("refused: %s", qPrintable(no->detail)); return no->why; }
    return std::nullopt;
}
// Both steps; the refusal or the result as text
QString removed(System &s, const QString &app = kApp, const std::function<void()> &stillRunning = {})
{
    auto p = prepareRemoval(s, {app});
    if (const auto no = refusal(p)) return QStringLiteral("refused %1").arg(int(*no));
    const auto r = runRemoval(s, std::move(std::get<PreparedRemoval>(p)), stillRunning);
    if (const auto no = refusal(r)) return QStringLiteral("refused at the start %1").arg(int(*no));
    return QStringLiteral("result %1").arg(int(std::get<Outcome>(r).result));
}
QString refusedFor(Refusal why) { return QStringLiteral("refused %1").arg(int(why)); }
QString result(Result r) { return QStringLiteral("result %1").arg(int(r)); }
QByteArray raw(const QStringList &texts)      // as Windows keeps them: each with its end, and one more at the end
{
    QString all;
    for (const QString &t : texts) all += t + QChar(u'\0');
    all += QChar(u'\0');
    return QByteArray(reinterpret_cast<const char *>(all.utf16()), all.size() * 2);
}
DWORD programNamed(const wchar_t *name)
{
    const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W e{};
    e.dwSize = sizeof(e);
    DWORD id = 0;
    for (BOOL ok = Process32FirstW(all, &e); ok && !id; ok = Process32NextW(all, &e))
        if (_wcsicmp(e.szExeFile, name) == 0) id = e.th32ProcessID;
    CloseHandle(all);
    return id;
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
        row("failed, though new", inv({}), inv({user("1.0.0", 2)}), 5, Result::SeemsInstalled);
        row("failed, though updated", inv({user("0.9.0", 1)}), inv({user("1.0.0", 2)}), 5, Result::SeemsInstalled);
        row("failed, with another version", inv({}), inv({user("0.9.0", 2)}), 5, Result::Failed);
        row("a repair failed", inv({user("1.0.0", 1)}), inv({user("1.0.0", 1)}), 5, Result::Failed);
        row("a repair failed, though the entry changed", inv({user("1.0.0", 1)}), inv({user("1.0.0", 2)}), 5, Result::Failed);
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
        QVERIFY(s.saveRecord(kApp, QByteArray(ours).replace("\"format\": 2", "\"format\": 3")));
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

    void itSaysWhichWereSkippedAndWhichItWaitsFor()
    {
        const QString busy = QStringLiteral("icesuite-busy"), newer = QStringLiteral("icesuite-newer");
        World w;
        crashDuringInstall(w);
        TestSystem s(data(), w), other(data(), w);
        QVERIFY(s.saveRecord(busy, s.readRecord(kApp).bytes) && s.saveRecord(newer, "{\"format\": 9}"));
        const auto lock = other.lockApp(busy);
        w.timeouts = 1000000;
        QStringList skipped, waitedFor, told;
        int times = 0;
        RecoveryNews news;
        news.unresolved = [&](const Unresolved &u) { told << u.app; };
        news.stillRunning = [&](const QString &) { s.stopWaiting(); };
        news.looked = [&](const QStringList &a, const QStringList &b) { skipped = a; waitedFor = b; ++times; QCOMPARE(told, QStringList{newer}); };
        (void)recover(s, news);
        QCOMPARE(times, 1);
        QCOMPARE(skipped, QStringList{busy});
        QCOMPARE(waitedFor, QStringList{kApp});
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

    // Windows signs the person out and ends the installer a moment before us. It must not look like one that is done: its record
    // is all that the next start has.
    void aSignOutKeepsTheRecord_data()
    {
        QTest::addColumn<QString>("what");
        QTest::addColumn<int>("found");
        QTest::newRow("installing") << QStringLiteral("install") << int(Result::Interrupted);
        QTest::newRow("removing") << QStringLiteral("remove") << int(Result::RemovalUnfinished);
        QTest::newRow("recovering") << QStringLiteral("recover") << int(Result::Interrupted);
    }
    void aSignOutKeepsTheRecord()
    {
        QFETCH(QString, what); QFETCH(int, found);
        World w;
        w.exitCode = 1;
        if (what == u"recover") crashDuringInstall(w);
        w.installs = {};
        if (what == u"remove") {
            w.entries.entries = {appIn(data() + QStringLiteral("-app"))};
            w.installs = [](World &x) { entryGoes(x); };
        }
        {
            TestSystem s(data(), w);
            int pauses = 0;
            s.whenPaused = [&] { if (++pauses == 3) s.stopWaiting(); };   // the sign-out reaches us too
            s.signOutAsked(true);
            if (what == u"install") {
                auto p = prepare(s, requestFor(m_download, QStringLiteral("1.0.0")));
                QVERIFY(!refusal(p));
                QCOMPARE(int(std::get<Outcome>(run(s, std::move(std::get<PreparedInstall>(p)))).result), int(Result::CantCheck));
            } else if (what == u"remove") {
                QCOMPARE(removed(s), ::result(Result::CantCheck));
            } else {
                QVERIFY(recover(s).outcomes.empty());
            }
            QCOMPARE(pauses, 3);
            QCOMPARE(s.recordedApps(), QStringList{kApp});
        }
        TestSystem next(data(), w);
        const auto outcomes = recover(next).outcomes;
        QCOMPARE(outcomes.size(), size_t(1));
        QCOMPARE(int(outcomes[0].result), found);
    }

    // The person stays after all: the result is told, only a little later.
    void aSignOutThatDoesntComeCostsAMoment()
    {
        World w;
        w.installs = [](World &x) { installsFor(x, Scope::User, QStringLiteral("1.0.0")); };
        TestSystem s(data(), w);
        int pauses = 0;
        s.whenPaused = [&] { ++pauses; };
        s.signOutAsked(true);
        auto p = prepare(s, requestFor(m_download, QStringLiteral("1.0.0")));
        QVERIFY(!refusal(p));
        QCOMPARE(int(std::get<Outcome>(run(s, std::move(std::get<PreparedInstall>(p)))).result), int(Result::Installed));
        QVERIFY(pauses > 0 && pauses <= 20);
        QVERIFY(s.recordedApps().isEmpty());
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

    // Nearly every app has one, so someone else's running uninstaller says nothing about this app.
    void someoneElsesUninstallerMeansNothing()
    {
        if (qEnvironmentVariable("ICESUITE_TEST_MAY_CHANGE_SYSTEM") != u"1") QSKIP("CI only");
        System real(data());
        const QString folder = data() + QStringLiteral("-app");
        QVERIFY(QDir().mkpath(folder));
        writeFile(folder + QStringLiteral("/unins000.exe"), "x");
        const ClosedProgram p(m_dir.filePath(QStringLiteral("unins000.exe")));
        QVERIFY(p.ok);
        QVERIFY(real.openPrograms(folder).none());
        {
            // Our uninstaller's second program, if someone gave it administrator rights, runs from another TEMP.
            QProcess second;
            const QString elsewhere = m_dir.filePath(QStringLiteral("_unins.tmp")), exe = QDir::toNativeSeparators(folder + QStringLiteral("/unins001.exe"));
            QVERIFY(QFile::copy(qEnvironmentVariable("SystemRoot") + QStringLiteral("/System32/ping.exe"), elsewhere));
            second.start(elsewhere, {QStringLiteral("-n"), QStringLiteral("60"), QStringLiteral("127.0.0.1")});
            QVERIFY(second.waitForStarted());
            const QString ours = data() + QStringLiteral("/runs/run-gone");
            QVERIFY(!real.openUninstallers(exe, ours, 1).known);
            // but one that ran before ours was started isn't ours
            FILETIME now{};
            GetSystemTimeAsFileTime(&now);
            QVERIFY(real.openUninstallers(exe, ours, (quint64(now.dwHighDateTime) << 32) | now.dwLowDateTime).none());
            // and once ours is known to be over, no name says anything any more
            QVERIFY(real.openUninstallers(exe, {}, 0).none());
            second.kill();
            second.waitForFinished();
            // but in another run folder of ours it is another app's
            QString error;
            const auto run = real.makeRunFolder(&error);
            QVERIFY2(run, qPrintable(error));
            const QString other = run->temp + QStringLiteral("/_unins.tmp");
            QVERIFY(QFile::copy(elsewhere, other));
            QProcess theirs;
            theirs.start(other, {QStringLiteral("-n"), QStringLiteral("60"), QStringLiteral("127.0.0.1")});
            QVERIFY(theirs.waitForStarted());
            QVERIFY(real.openUninstallers(exe, data() + QStringLiteral("/runs/run-gone"), 1).none());
            theirs.kill();
            theirs.waitForFinished();
        }
        // but while this app is being removed, it may be ours with other rights
        const QString exe = QDir::toNativeSeparators(folder + QStringLiteral("/unins000.exe"));
        QVERIFY(!real.openUninstallers(exe, data() + QStringLiteral("/runs/run-gone"), 1).known);
        QVERIFY(real.openUninstallers(exe, {}, 0).none());
        // the exact file always counts
        QVERIFY(QFile::remove(folder + QStringLiteral("/unins000.exe")));
        QVERIFY(QFile::copy(qEnvironmentVariable("SystemRoot") + QStringLiteral("/System32/ping.exe"), folder + QStringLiteral("/unins000.exe")));
        QProcess itself;
        itself.start(folder + QStringLiteral("/unins000.exe"), {QStringLiteral("-n"), QStringLiteral("60"), QStringLiteral("127.0.0.1")});
        QVERIFY(itself.waitForStarted());
        QVERIFY(!real.openUninstallers(exe, {}, 0).names.isEmpty());
        itself.kill();
        itself.waitForFinished();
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

    void aRecordThatIsBeingReadCanBeReplaced()
    {
        System real(data());
        QVERIFY(real.saveRecord(kApp, "{}"));
        const QString path = data() + QStringLiteral("/records/") + kApp + QStringLiteral(".json");
        const HANDLE h = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        QVERIFY(h != INVALID_HANDLE_VALUE);
        std::thread reader([h] { Sleep(200); CloseHandle(h); });
        const bool saved = real.saveRecord(kApp, "{\"a\": 1}");
        reader.join();
        QVERIFY(saved);
        QCOMPARE(real.readRecord(kApp).bytes, QByteArray("{\"a\": 1}"));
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
        const auto ended = [&] {                                          // looked up once: it may be gone at the next call
            const auto p = real.findProcess(id, start, windows);
            return !p || p->wait(0) == InstallerProcess::Wait::Ended;
        };
        QTRY_VERIFY(ended());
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

    // --- removing: judging and refusals ---

    void judgingARemoval_data()
    {
        QTest::addColumn<Inventory>("before");
        QTest::addColumn<Inventory>("after");
        QTest::addColumn<QString>("left");               // f(older), e(xe), d(at), ? for "can't say"
        QTest::addColumn<int>("result");
        const auto inv = [](QList<InstalledApp> l, const QString &error = {}) { Inventory i; i.entries = l; i.error = error; return i; };
        const Inventory there = inv({entry(Scope::User, QStringLiteral("1.0.0"), 1)}), none = inv({});
        const auto row = [&](const char *name, const Inventory &a, const char *left, Result r) { QTest::newRow(name) << there << a << QString::fromLatin1(left) << int(r); };
        row("list unreadable", inv({}, QStringLiteral("x")), "", Result::CantCheck);
        row("folder unreadable", none, "?", Result::CantCheck);
        row("installed again", inv({entry(Scope::User, QStringLiteral("1.0.0"), 2)}), "fed", Result::InstalledAgain);
        row("installed again, the old drive is gone", inv({entry(Scope::User, QStringLiteral("1.0.0"), 2)}), "?", Result::InstalledAgain);
        const InstalledApp everyones = entry(Scope::Machine, QStringLiteral("1.0.0"), 2);      // doesn't touch this user's files
        row("removed, and installed for everyone", inv({everyones}), "", Result::Removed);
        row("stopped halfway, and installed for everyone", inv({everyones}), "fed", Result::RemovalUnfinished);
        row("nothing happened, and installed for everyone", inv({entry(Scope::User, QStringLiteral("1.0.0"), 1), everyones}), "fed", Result::NotRemoved);
        row("nothing happened", there, "fed", Result::NotRemoved);
        row("only the entry", there, "", Result::EntryLeft);
        row("the entry, no uninstaller", there, "fd", Result::EntryLeft);
        row("the entry, no .dat", there, "fe", Result::EntryLeft);
        row("stopped halfway", none, "fed", Result::RemovalUnfinished);
        row("stopped halfway, no uninstaller", none, "fd", Result::RemovalUnfinished);
        row("files left", none, "f", Result::RemovedFilesLeft);
        row("its uninstaller left", none, "fe", Result::RemovedFilesLeft);
        row("all gone", none, "", Result::Removed);
    }
    void judgingARemoval()
    {
        QFETCH(Inventory, before); QFETCH(Inventory, after); QFETCH(QString, left); QFETCH(int, result);
        Remains r;
        r.known = !left.contains(u'?');
        r.folder = left.contains(u'f');
        r.exe = left.contains(u'e');
        r.dat = left.contains(u'd');
        QCOMPARE(int(judgeRemoval(before, after, r)), result);
    }

    void removalRefusals_data()
    {
        QTest::addColumn<int>("which");
        QTest::addColumn<int>("why");
        const auto row = [this](const char *name, Refusal why, std::function<void(TestSystem &, InstallRequest &)> change) {
            m_changes.push_back(change);
            QTest::newRow(name) << int(m_changes.size() - 1) << int(why);
        };
        // the second argument carries: app, and downloadedFile for the app's folder
        const auto command = [](TestSystem &s) -> QString & { return s.world.entries.entries[0].uninstallCommand; };
        m_changes.clear();
        row("as administrator", Refusal::AlwaysElevated, [](TestSystem &s, InstallRequest &) { s.answer = Elevation::AlwaysElevated; });
        row("the manager itself", Refusal::ThisManager, [](TestSystem &, InstallRequest &r) { r.app = QStringLiteral("icesuite-manager"); });
        row("not an app id", Refusal::NotInstalled, [](TestSystem &, InstallRequest &r) { r.app = QStringLiteral("..\\x"); });
        row("not installed", Refusal::NotInstalled, [](TestSystem &s, InstallRequest &) { s.world.entries.entries.clear(); });
        row("list unreadable", Refusal::CantReadInstalled, [](TestSystem &s, InstallRequest &) { s.world.entries.error = QStringLiteral("no"); });
        row("for all users", Refusal::InstalledForAll, [](TestSystem &s, InstallRequest &) { s.world.entries.entries[0].scope = Scope::Machine; });
        row("both ways", Refusal::InstalledForAll, [](TestSystem &s, InstallRequest &) { s.world.entries.entries << entry(Scope::Machine, QStringLiteral("1.0.0"), 1); });
        row("something unfinished", Refusal::Unfinished, [](TestSystem &s, InstallRequest &r) { QVERIFY(s.saveRecord(r.app, "{}")); });
        row("open", Refusal::AppIsOpen, [](TestSystem &s, InstallRequest &) { s.open.names << QStringLiteral("app.exe"); });
        row("open or not, Windows can't say", Refusal::CantTellIfOpen, [](TestSystem &s, InstallRequest &) { s.open.known = false; });
        row("command with /LOG", Refusal::StrangeUninstaller, [command](TestSystem &s, InstallRequest &) { command(s) += QStringLiteral(" /LOG"); });
        row("command without quotes", Refusal::StrangeUninstaller, [command](TestSystem &s, InstallRequest &) { command(s).remove(u'"'); });
        row("another program", Refusal::StrangeUninstaller, [command](TestSystem &s, InstallRequest &) { command(s).replace(QStringLiteral("unins000"), QStringLiteral("app")); });
        row("no command", Refusal::StrangeUninstaller, [command](TestSystem &s, InstallRequest &) { command(s).clear(); });
        row("relative path", Refusal::StrangeUninstaller, [command](TestSystem &s, InstallRequest &) { command(s) = QStringLiteral("\"unins000.exe\""); });
        row("no uninstaller", Refusal::UninstallerMissing, [](TestSystem &, InstallRequest &r) { exeGoes(r.downloadedFile); });
        row("no .dat", Refusal::UninstallerMissing, [](TestSystem &, InstallRequest &r) { datGoes(r.downloadedFile); });
        row("empty .dat", Refusal::UninstallerMissing, [](TestSystem &, InstallRequest &r) { writeFile(r.downloadedFile + QStringLiteral("/unins000.dat"), ""); });
        row("no folder at all", Refusal::UninstallerMissing, [](TestSystem &, InstallRequest &r) { QDir(r.downloadedFile).removeRecursively(); });
        row("the uninstaller is no program", Refusal::UninstallerMissing, [](TestSystem &, InstallRequest &r) { writeFile(r.downloadedFile + QStringLiteral("/unins000.exe"), "x"); });
        row("signed, and its texts are missing", Refusal::UninstallerMissing, [](TestSystem &, InstallRequest &r) {
            exeGoes(r.downloadedFile);
            QVERIFY(QFile::copy(qEnvironmentVariable("ICESUITE_TEST_SIGNED_FILE"), r.downloadedFile + QStringLiteral("/unins000.exe")));
        });
        row("signed, and its texts are empty", Refusal::UninstallerMissing, [](TestSystem &, InstallRequest &r) {
            exeGoes(r.downloadedFile);
            QVERIFY(QFile::copy(qEnvironmentVariable("ICESUITE_TEST_SIGNED_FILE"), r.downloadedFile + QStringLiteral("/unins000.exe")));
            writeFile(r.downloadedFile + QStringLiteral("/unins000.msg"), "");
        });
        row("no location in the entry", Refusal::FolderNotAllowed, [](TestSystem &s, InstallRequest &) { s.world.entries.entries[0].location.clear(); });
        row("the uninstaller is elsewhere", Refusal::FolderNotAllowed, [](TestSystem &s, InstallRequest &r) { s.world.entries.entries[0].location = QFileInfo(r.downloadedFile).path(); });
        row("the folder is a link", Refusal::FolderNotAllowed, [](TestSystem &s, InstallRequest &r) {
            const QString link = r.downloadedFile + QStringLiteral("-link");
            QCOMPARE(QProcess::execute(QStringLiteral("cmd"), {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"), QDir::toNativeSeparators(link), QDir::toNativeSeparators(r.downloadedFile)}), 0);
            InstalledApp &a = s.world.entries.entries[0];
            a.location = QDir::toNativeSeparators(link);
            a.uninstallCommand = u'"' + QDir::toNativeSeparators(link + QStringLiteral("/unins000.exe")) + u'"';
        });
    }
    void removalRefusals()
    {
        QFETCH(int, which); QFETCH(int, why);
        if (QByteArray(QTest::currentDataTag()).startsWith("signed") && qEnvironmentVariable("ICESUITE_TEST_SIGNED_FILE").isEmpty()) QSKIP("ICESUITE_TEST_SIGNED_FILE not set");
        World w;
        TestSystem s(data(), w);
        InstallRequest r;
        r.app = kApp;
        r.downloadedFile = data() + QStringLiteral("-app");
        w.entries.entries = {appIn(r.downloadedFile)};
        QVERIFY(!refusal(prepareRemoval(s, {kApp})));    // fine until something is off
        m_changes[size_t(which)](s, r);
        const auto no = refusal(prepareRemoval(s, {r.app}));
        QVERIFY(no.has_value());
        QCOMPARE(int(*no), why);
        QVERIFY(s.runFolders().isEmpty() && s.lastProgram.isEmpty());
    }

    void aSignedUninstallerWithItsTextsIsFine()
    {
        const QString signedFile = qEnvironmentVariable("ICESUITE_TEST_SIGNED_FILE"), folder = data() + QStringLiteral("-app");
        if (signedFile.isEmpty()) QSKIP("ICESUITE_TEST_SIGNED_FILE not set");
        World w;
        TestSystem s(data(), w);
        w.entries.entries = {appIn(folder)};
        exeGoes(folder);
        QVERIFY(QFile::copy(signedFile, folder + QStringLiteral("/unins000.exe")));
        writeFile(folder + QStringLiteral("/unins000.msg"), "x");
        QVERIFY(!refusal(prepareRemoval(s, {kApp})));
    }

    void aVerdictSaysWhy()
    {
        Verdict v;
        QCOMPARE(int(whyRefused(v)), int(Refusal::CheckFailed));
        v.chain = ChainState::Untrusted;
        QCOMPARE(int(whyRefused(v)), int(Refusal::CheckFailed));
        v.chain = ChainState::Withdrawn;
        QCOMPARE(int(whyRefused(v)), int(Refusal::SignatureWithdrawn));
        v.chain = ChainState::NoAnswer;
        QCOMPARE(int(whyRefused(v)), int(Refusal::CheckNotCompleted));
    }

    void removesOnlyWhatWasAskedAbout()
    {
        World w;
        TestSystem s(data(), w);
        w.entries.entries = {appIn(data() + QStringLiteral("-app"))};
        RemovalRequest r{kApp};
        r.askedAbout = w.entries;
        QVERIFY(!refusal(prepareRemoval(s, r)));
        r.askedAbout->entries[0].uninstallCommand = QStringLiteral("\"C:\\Other\\unins000.exe\"");
        const auto no = refusal(prepareRemoval(s, r));
        QVERIFY(no);
        QCOMPARE(int(*no), int(Refusal::Changed));
        r.askedAbout->entries.clear();                   // nothing was there then
        QCOMPARE(int(refusal(prepareRemoval(s, r)).value()), int(Refusal::Changed));
        QVERIFY(s.runFolders().isEmpty() && s.lastProgram.isEmpty());
    }

    void somethingChangedBeforeTheStart()
    {
        World w;
        TestSystem s(data(), w);
        const QString folder = data() + QStringLiteral("-app");
        w.entries.entries = {appIn(folder)};
        auto p = prepareRemoval(s, {kApp});
        QVERIFY(!refusal(p));
        w.entries.entries[0].changed = 2;
        QCOMPARE(int(refusal(runRemoval(s, std::move(std::get<PreparedRemoval>(p)))).value()), int(Refusal::Changed));
        auto again = prepareRemoval(s, {kApp});
        QVERIFY(!refusal(again));
        datGoes(folder);
        QCOMPARE(int(refusal(runRemoval(s, std::move(std::get<PreparedRemoval>(again)))).value()), int(Refusal::UninstallerMissing));
        QVERIFY(s.runFolders().isEmpty() && s.lastProgram.isEmpty() && s.recordedApps().isEmpty());
    }

    void foldersThatHoldMoreAreNotAllowed()
    {
        System real(data());
        const auto no = [&](const QString &folder) { return !real.folderNotAllowed(QDir::toNativeSeparators(folder), kApp).isEmpty(); };
        const QString profile = qEnvironmentVariable("USERPROFILE"), local = qEnvironmentVariable("LOCALAPPDATA"), windows = qEnvironmentVariable("SystemRoot");
        QVERIFY(no(QStringLiteral("C:\\")));
        QVERIFY(no(windows) && no(windows + QStringLiteral("\\System32")));
        QVERIFY(no(profile) && no(QFileInfo(profile).path()) && no(profile.toUpper()));
        QVERIFY(no(qEnvironmentVariable("ProgramFiles")) && no(qEnvironmentVariable("ProgramFiles(x86)")));
        QVERIFY(no(local));
        QVERIFY(QDir().mkpath(local + QStringLiteral("/Programs/IceSuite")));
        QVERIFY(no(local + QStringLiteral("/Programs")) && no(local + QStringLiteral("/Programs/IceSuite")));
        QVERIFY(!no(local + QStringLiteral("/Programs/IceSuite/An App")));
        QVERIFY(!no(local + QStringLiteral("/Programs/Ice")));           // only the start of a name
    }

    void aFolderWithAnotherAppInItIsNotAllowed()
    {
        System real(data());
        const QString outer = QDir::toNativeSeparators(QFileInfo(m_dir.path()).canonicalFilePath() + QStringLiteral("/outer"));
        QVERIFY(QDir().mkpath(outer + QStringLiteral("/other")));
        QVERIFY(real.folderNotAllowed(outer, kApp).isEmpty());
        const QString key = QStringLiteral("HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\icesuite-made-up-test");
        const auto reg = [](const QStringList &a) { return QProcess::execute(QStringLiteral("reg"), a); };
        QCOMPARE(reg({QStringLiteral("add"), key, QStringLiteral("/v"), QStringLiteral("InstallLocation"), QStringLiteral("/d"), outer + QStringLiteral("\\other"), QStringLiteral("/f")}), 0);
        const QString why = real.folderNotAllowed(outer, kApp), inner = real.folderNotAllowed(outer + QStringLiteral("\\mine"), kApp);
        QCOMPARE(reg({QStringLiteral("delete"), key, QStringLiteral("/f")}), 0);
        QVERIFY(!why.isEmpty() && inner.isEmpty());
        QVERIFY(!why.contains(u'\\'));                                    // no path in a message
    }

    // --- removing: runs ---

    void removalResults_data()
    {
        QTest::addColumn<int>("which");
        QTest::addColumn<int>("result");
        QTest::addColumn<bool>("recordStays");
        const auto row = [this](const char *name, Result r, bool stays, std::function<void(World &, const QString &)> f) {
            m_removals.push_back(f);
            QTest::newRow(name) << int(m_removals.size() - 1) << int(r) << stays;
        };
        m_removals.clear();
        row("removed", Result::Removed, false, allGoes);
        row("a file of the person's stays", Result::RemovedFilesLeft, false, [](World &w, const QString &f) { writeFile(f + QStringLiteral("/mine.txt"), "x"); allGoes(w, f); });
        row("does nothing", Result::NotRemoved, false, [](World &w, const QString &) { w.exitCode = 1; });
        row("says fine, does nothing", Result::NotRemoved, false, [](World &, const QString &) {});
        row("the entry stays", Result::EntryLeft, false, [](World &w, const QString &f) { const auto e = w.entries; allGoes(w, f); w.entries = e; });
        row("the entry stays, .dat empty", Result::EntryLeft, false, [](World &, const QString &f) { writeFile(f + QStringLiteral("/unins000.dat"), ""); });
        row("stops after the entry", Result::RemovalUnfinished, true, [](World &w, const QString &) { entryGoes(w); w.exitCode = 1; });
        row("stops with an empty .dat", Result::RemovedFilesLeft, false, [](World &w, const QString &f) { entryGoes(w); writeFile(f + QStringLiteral("/unins000.dat"), ""); });
        row("installed again", Result::InstalledAgain, false, [](World &w, const QString &f) { allGoes(w, f); w.entries.entries = {appIn(f, 2)}; });
        row("the list can't be read", Result::CantCheck, true, [](World &w, const QString &f) { allGoes(w, f); w.entries.error = QStringLiteral("no"); });
    }
    void removalResults()
    {
        QFETCH(int, which); QFETCH(int, result); QFETCH(bool, recordStays);
        World w;
        TestSystem s(data(), w);
        const QString folder = data() + QStringLiteral("-app");
        w.entries.entries = {appIn(folder)};
        w.timeouts = 3;
        bool canDelete = false;
        w.installs = [&](World &x) {
            canDelete = QFile::rename(folder + QStringLiteral("/unins000.dat"), folder + QStringLiteral("/x")) && QFile::rename(folder + QStringLiteral("/x"), folder + QStringLiteral("/unins000.dat"));
            m_removals[size_t(which)](x, folder);
        };
        auto p = prepareRemoval(s, {kApp});
        QVERIFY(!refusal(p));
        QCOMPARE(int(refusal(prepareRemoval(s, {kApp})).value()), int(Refusal::Busy));
        int told = 0;
        const auto r = runRemoval(s, std::move(std::get<PreparedRemoval>(p)), [&] { ++told; });
        QVERIFY(!refusal(r));
        const Outcome &o = std::get<Outcome>(r);
        QCOMPARE(int(o.result), result);
        QVERIFY(o.kind == Record::Kind::Removal);
        QCOMPARE(told, 1);
        QVERIFY(canDelete);                              // we no longer held its files
        QCOMPARE(s.lastArguments, QStringList({QStringLiteral("/VERYSILENT"), QStringLiteral("/SUPPRESSMSGBOXES"), QStringLiteral("/NORESTART")}));
        QCOMPARE(QFileInfo(s.lastProgram).fileName(), QStringLiteral("unins000.exe"));
        QVERIFY(s.runFolders().isEmpty());
        QCOMPARE(s.recordedApps().size(), qsizetype(recordStays ? 1 : 0));
        QCOMPARE(o.removalWaits, o.result == Result::RemovalUnfinished);
        QVERIFY(!o.forEveryone);
        // where files may be left, for the window; not when the app is listed there, or nothing is left
        const bool named = (o.result == Result::RemovedFilesLeft || o.result == Result::RemovalUnfinished);
        QCOMPARE(o.oldFolder.endsWith(QFileInfo(folder).fileName()), named);
        if (!recordStays) QVERIFY(s.lockedWhenRecordWent);
    }

    void removalStartsNothing_data()
    {
        QTest::addColumn<int>("why");
        QTest::newRow("needs administrator rights") << int(Refusal::NeedsElevation);
        QTest::newRow("another file started") << int(Refusal::NotStarted);
        QTest::newRow("no record possible") << int(Refusal::NotStarted);
        QTest::newRow("closing, paused") << int(Refusal::Closing);
        QTest::newRow("closing, recorded") << int(Refusal::Closing);
    }
    void removalStartsNothing()
    {
        QFETCH(int, why);
        const QByteArray tag(QTest::currentDataTag());
        World w;
        bool ran = false;
        w.installs = [&](World &) { ran = true; };
        TestSystem s(data(), w);
        w.entries.entries = {appIn(data() + QStringLiteral("-app"))};
        auto p = prepareRemoval(s, {kApp});
        QVERIFY(!refusal(p));
        s.needsElevation = tag.startsWith("needs");
        s.startsOurFile = !tag.startsWith("another");
        s.recordFails = tag.startsWith("no record");
        if (tag == "closing, paused") s.stopAt = System::Point::Started;
        if (tag == "closing, recorded") s.stopAt = System::Point::Recorded;
        QCOMPARE(int(refusal(runRemoval(s, std::move(std::get<PreparedRemoval>(p)))).value()), why);
        QVERIFY(!ran && !w.processAlive);
        QVERIFY(s.runFolders().isEmpty() && s.recordedApps().isEmpty());
    }

    void removalCrashes_data()
    {
        QTest::addColumn<int>("point");
        QTest::addColumn<bool>("powerCut");
        QTest::addColumn<int>("result");                 // -1: nothing to report
        using P = System::Point;
        QTest::newRow("before the record") << int(P::Started) << false << -1;
        QTest::newRow("before it may run") << int(P::Recorded) << false << int(Result::NotRemoved);
        QTest::newRow("while it runs") << int(P::LetGo) << false << int(Result::Removed);
        QTest::newRow("while it runs, power cut") << int(P::LetGo) << true << int(Result::NotRemoved);
        QTest::newRow("after it") << int(P::Ended) << false << int(Result::Removed);
        QTest::newRow("before the clean-up") << int(P::Judged) << false << int(Result::Removed);
    }
    void removalCrashes()
    {
        QFETCH(int, point); QFETCH(bool, powerCut); QFETCH(int, result);
        World w;
        const QString folder = data() + QStringLiteral("-app");
        w.entries.entries = {appIn(folder)};
        w.installs = [&](World &x) { allGoes(x, folder); };
        bool crashed = false;
        {
            TestSystem s(data(), w);
            s.crashAt = System::Point(point);
            auto p = prepareRemoval(s, {kApp});
            QVERIFY(!refusal(p));
            try { (void)runRemoval(s, std::move(std::get<PreparedRemoval>(p))); } catch (const Crash &) { crashed = true; }
        }
        QVERIFY(crashed);
        if (powerCut) w.processAlive = false;
        TestSystem next(data(), w);
        if (result >= 0) {
            QCOMPARE(int(refusal(prepareRemoval(next, {kApp})).value()), int(Refusal::Unfinished));
            QCOMPARE(int(refusal(prepare(next, requestFor(m_download, QStringLiteral("1.0.0")))).value()), int(Refusal::Unfinished));
            QVERIFY(forgetRemoval(next, kApp));
        }
        const auto outcomes = recover(next).outcomes;
        QCOMPARE(outcomes.size(), size_t(result >= 0 ? 1 : 0));
        if (result >= 0) QCOMPARE(int(outcomes[0].result), result);
        QVERIFY(next.runFolders().isEmpty() && next.recordedApps().isEmpty());
    }

    // Leaves a removal that stopped after Windows' entry was gone.
    void stopHalfway(World &w, const QString &folder)
    {
        w.entries.entries = {appIn(folder)};
        w.installs = [&](World &x) { entryGoes(x); filesGo(folder); x.exitCode = 1; };
        TestSystem s(data(), w);
        QCOMPARE(removed(s), ::result(Result::RemovalUnfinished));
        w.installs = {};
    }

    void oneThatStoppedHalfwayIsFinished()
    {
        World w;
        const QString folder = data() + QStringLiteral("-app");
        stopHalfway(w, folder);
        TestSystem s(data(), w);
        for (int i = 0; i < 2; ++i) {                                     // named at every start, until it is dealt with
            const Recovery r = recover(s);
            QCOMPARE(r.outcomes.size(), size_t(1));
            QCOMPARE(int(r.outcomes[0].result), int(Result::RemovalUnfinished));
            QVERIFY(r.outcomes[0].removalWaits);
            QCOMPARE(s.recordedApps().size(), qsizetype(1));
        }
        QCOMPARE(int(refusal(prepare(s, requestFor(m_download, QStringLiteral("1.0.0")))).value()), int(Refusal::RemovalUnfinished));
        {
            const auto p = prepareRemoval(s, {kApp});
            QVERIFY(!refusal(p));
            QVERIFY(std::get<PreparedRemoval>(p).finishes());
        }
        s.needsElevation = true;                                          // one that doesn't start forgets nothing
        QVERIFY(removed(s).startsWith(u"refused at the start"));
        s.needsElevation = false;
        s.stopAt = System::Point::Recorded;
        QVERIFY(removed(s).startsWith(u"refused at the start"));
        QCOMPARE(s.recordedApps().size(), qsizetype(1));
        TestSystem next(data(), w);
        QCOMPARE(removed(next), ::result(Result::RemovalUnfinished));     // stopped again
        w.installs = [&](World &x) { allGoes(x, folder); };
        QCOMPARE(removed(next), ::result(Result::Removed));
        QVERIFY(next.recordedApps().isEmpty() && next.runFolders().isEmpty());
    }

    void finishingChecksThePathAgain()
    {
        World w;
        const QString folder = data() + QStringLiteral("-app");
        stopHalfway(w, folder);
        TestSystem s(data(), w);
        writeFile(folder + QStringLiteral("/unins000.dat"), "");
        QCOMPARE(removed(s), refusedFor(Refusal::UninstallerMissing));
        const QByteArray good = s.readRecord(kApp).bytes;
        QVERIFY(good.contains("unins000.exe"));
        QVERIFY(s.saveRecord(kApp, QByteArray(good).replace("unins000.exe", "app.exe")));
        QCOMPARE(removed(s), refusedFor(Refusal::Unfinished));            // a damaged record is none
    }

    void aRepairKeepsTheUnfinishedRemoval_data()
    {
        QTest::addColumn<bool>("crash");
        QTest::newRow("runs through") << false;
        QTest::newRow("crashes") << true;
    }
    void aRepairKeepsTheUnfinishedRemoval()
    {
        QFETCH(bool, crash);
        World w;
        const QString folder = data() + QStringLiteral("-app");
        stopHalfway(w, folder);
        InstallRequest r = requestFor(m_download, QStringLiteral("1.0.0"));
        r.personWantsRepair = true;
        w.installs = [&](World &x) { x.exitCode = 0; x.entries.entries = {appIn(folder, 5)}; };
        {
            TestSystem s(data(), w);
            if (crash) s.crashAt = System::Point::LetGo;
            auto p = prepare(s, r);
            QVERIFY(!refusal(p));
            try {
                const auto done = run(s, std::move(std::get<PreparedInstall>(p)));
                QVERIFY(!refusal(done));
                QCOMPARE(int(std::get<Outcome>(done).result), int(Result::Installed));
                QVERIFY(std::get<Outcome>(done).removalWaits);
            } catch (const Crash &) {}
        }
        TestSystem s(data(), w);
        if (crash) {
            w.processAlive = false;                                       // a power cut, before it did anything
            const auto first = recover(s).outcomes;
            QCOMPARE(first.size(), size_t(1));
            QCOMPARE(int(first[0].result), int(Result::Interrupted));
            QVERIFY(first[0].removalWaits);
            const auto second = recover(s).outcomes;
            QCOMPARE(int(second[0].result), int(Result::RemovalUnfinished));
            w.installs = [&](World &x) { allGoes(x, folder); };
            QCOMPARE(removed(s), ::result(Result::Removed));              // its path was still known
            return;
        }
        // asked once right after the repair; an update waits for the answer
        r.personWantsRepair = false;
        QCOMPARE(int(refusal(prepare(s, r)).value_or(Refusal::Busy)), int(Refusal::AppIsBack));
        const QByteArray record = s.readRecord(kApp).bytes;
        QVERIFY(!forgetRemoval(s, kApp));                                  // kept
        QVERIFY(forgetRemoval(s, kApp));
        QVERIFY(!refusal(prepare(s, r)));
        QVERIFY(s.saveRecord(kApp, record));                              // or not answered: once more at the next start
        const auto outcomes = recover(s).outcomes;
        QCOMPARE(outcomes.size(), size_t(1));
        QCOMPARE(int(outcomes[0].result), int(Result::KeepOrRemove));
        QVERIFY(outcomes[0].oldFolder.isEmpty());
        QVERIFY(recover(s).outcomes.empty());                             // and then silence means keep
        QVERIFY(!refusal(prepare(s, r)));
        QVERIFY(!refusal(prepareRemoval(s, {kApp})));                     // an ordinary app again
        QVERIFY(s.saveRecord(kApp, record));
        w.entries.entries[0].location = QStringLiteral("C:\\Somewhere\\");  // repaired into another folder: the old one is named
        const auto elsewhere = recover(s).outcomes;
        QCOMPARE(int(elsewhere.at(0).result), int(Result::KeepOrRemove));
        QVERIFY(elsewhere.at(0).oldFolder.endsWith(QFileInfo(folder).fileName()));
    }

    void whyItCantBeForgotten()
    {
        World w;
        TestSystem s(data(), w);
        QCOMPARE(int(forgetRemoval(s, kApp).value().why), int(Refusal::Unfinished));        // nothing that could be forgotten
        {
            TestSystem other(data(), w);
            const auto lock = other.lockApp(kApp);
            QCOMPARE(int(forgetRemoval(s, kApp).value().why), int(Refusal::Busy));
        }
        s.answer = Elevation::StartedElevated;
        QCOMPARE(int(forgetRemoval(s, kApp).value().why), int(Refusal::StartedElevated));
    }

    void whatCantBeCheckedCanBeLookedAtAgain()
    {
        World w;
        const QString folder = data() + QStringLiteral("-app");
        w.entries.entries = {appIn(folder)};
        w.installs = [&](World &x) { allGoes(x, folder); x.entries.error = QStringLiteral("no"); };
        TestSystem s(data(), w);
        QCOMPARE(removed(s), ::result(Result::CantCheck));
        QCOMPARE(int(recover(s).outcomes.at(0).result), int(Result::CantCheck));
        w.entries.error.clear();
        QCOMPARE(int(recover(s).outcomes.at(0).result), int(Result::Removed));
        QVERIFY(s.recordedApps().isEmpty());
    }

    void oneThatCantBeCheckedCanBeForgotten()
    {
        World w;
        const QString folder = data() + QStringLiteral("-app");
        w.entries.entries = {appIn(folder)};
        w.installs = [&](World &x) { x.entries.error = QStringLiteral("no"); };
        TestSystem s(data(), w);
        QCOMPARE(removed(s), ::result(Result::CantCheck));
        QVERIFY(!forgetRemoval(s, kApp));
        QVERIFY(s.recordedApps().isEmpty());
    }

    // The record is all that still knows where the files are: a full disk must not cost it.
    void anUnfinishedRemovalSurvivesAFailedSave_data()
    {
        QTest::addColumn<bool>("repair");
        QTest::newRow("after a repair") << true;
        QTest::newRow("when finishing it is given up") << false;
    }
    void anUnfinishedRemovalSurvivesAFailedSave()
    {
        QFETCH(bool, repair);
        World w;
        const QString folder = data() + QStringLiteral("-app");
        stopHalfway(w, folder);
        {
            TestSystem s(data(), w);
            if (repair) {
                InstallRequest r = requestFor(m_download, QStringLiteral("1.0.0"));
                r.personWantsRepair = true;
                w.installs = [](World &x) { x.exitCode = 5; };            // it fails, so the app still isn't listed
                s.savesFailFrom = System::Point::Judged;
                auto p = prepare(s, r);
                QVERIFY(!refusal(p));
                QCOMPARE(int(std::get<Outcome>(run(s, std::move(std::get<PreparedInstall>(p)))).result), int(Result::Failed));
            } else {
                s.savesFailFrom = s.stopAt = System::Point::Recorded;
                QVERIFY(removed(s).startsWith(u"refused at the start"));
            }
            QCOMPARE(s.recordedApps().size(), qsizetype(1));
        }
        TestSystem next(data(), w);
        (void)recover(next);
        QCOMPARE(int(recover(next).outcomes.at(0).result), int(Result::RemovalUnfinished));
        w.installs = [&](World &x) { allGoes(x, folder); };
        QCOMPARE(removed(next), ::result(Result::Removed));
    }

    void aCrashWhileFinishing()
    {
        World w;
        const QString folder = data() + QStringLiteral("-app");
        stopHalfway(w, folder);
        bool crashed = false;
        {
            TestSystem s(data(), w);
            s.crashAt = System::Point::LetGo;
            auto p = prepareRemoval(s, {kApp});
            QVERIFY(!refusal(p));
            try { (void)runRemoval(s, std::move(std::get<PreparedRemoval>(p))); } catch (const Crash &) { crashed = true; }
        }
        QVERIFY(crashed);
        w.processAlive = false;                                           // a power cut
        TestSystem next(data(), w);
        QCOMPARE(int(recover(next).outcomes.at(0).result), int(Result::RemovalUnfinished));
        w.installs = [&](World &x) { allGoes(x, folder); };
        QCOMPARE(removed(next), ::result(Result::Removed));
    }

    void installedAgainByHandIsTheAnswer()
    {
        World w;
        const QString folder = data() + QStringLiteral("-app");
        stopHalfway(w, folder);
        TestSystem s(data(), w);
        const QByteArray record = s.readRecord(kApp).bytes;
        w.entries.entries = {appIn(folder, 7)};
        const auto outcomes = recover(s).outcomes;
        QCOMPARE(outcomes.size(), size_t(1));
        QCOMPARE(int(outcomes[0].result), int(Result::InstalledAgain));
        QVERIFY(!outcomes[0].removalWaits);
        QVERIFY(s.recordedApps().isEmpty());
        QVERIFY(s.saveRecord(kApp, record));                              // also without a new start of the manager
        {
            auto p = prepare(s, requestFor(m_download, QStringLiteral("1.0.0")));
            QVERIFY(!refusal(p));
        }
        QCOMPARE(s.readRecord(kApp).bytes, record);                       // the person didn't go on: still known
        for (const auto point : {System::Point::Started, System::Point::Recorded}) {
            TestSystem closing(data(), w);
            closing.stopAt = point;
            auto p = prepare(closing, requestFor(m_download, QStringLiteral("1.0.0")));
            QVERIFY(!refusal(p));
            QCOMPARE(int(refusal(run(closing, std::move(std::get<PreparedInstall>(p)))).value_or(Refusal::Busy)), int(Refusal::Closing));
            QCOMPARE(closing.readRecord(kApp).bytes, record);
        }
        w.installs = [&](World &x) { x.exitCode = 0; x.entries.entries = {appIn(folder, 9)}; };
        auto p = prepare(s, requestFor(m_download, QStringLiteral("1.0.0")));
        QVERIFY(!refusal(p));
        QCOMPARE(int(std::get<Outcome>(run(s, std::move(std::get<PreparedInstall>(p)))).result), int(Result::Installed));
        QVERIFY(s.recordedApps().isEmpty());                              // the install was the answer
    }

    void aFolderThatIsGoneIsNotNamed()
    {
        World w;
        const QString folder = data() + QStringLiteral("-app");
        stopHalfway(w, folder);
        TestSystem s(data(), w);
        QVERIFY(QDir(folder).removeRecursively());
        w.entries.entries = {entry(Scope::User, QStringLiteral("2.0.0"), 7)};
        const auto outcomes = recover(s).outcomes;
        QCOMPARE(int(outcomes.at(0).result), int(Result::InstalledAgain));
        QVERIFY(outcomes.at(0).oldFolder.isEmpty());
    }

    void theSecondQuestionNeedsNoOldDrive()
    {
        World w;
        const QString folder = data() + QStringLiteral("-app");
        stopHalfway(w, folder);
        TestSystem s(data(), w);
        InstallRequest r = requestFor(m_download, QStringLiteral("1.0.0"));
        r.personWantsRepair = true;
        w.installs = [](World &x) { x.exitCode = 0; x.entries.entries = {entry(Scope::User, QStringLiteral("1.0.0"), 5)}; };
        auto p = prepare(s, r);
        QVERIFY(!refusal(p));
        QCOMPARE(int(std::get<Outcome>(run(s, std::move(std::get<PreparedInstall>(p)))).result), int(Result::Installed));
        s.oldDriveGone = true;
        const auto outcomes = recover(s).outcomes;
        QCOMPARE(int(outcomes.at(0).result), int(Result::KeepOrRemove));
        QVERIFY(outcomes.at(0).oldFolder.endsWith(QFileInfo(folder).fileName()));
        r.personWantsRepair = false;
        QVERIFY(!refusal(prepare(s, r)));                                 // and updates go on
    }

    void anInstallForEveryoneIsNoAnswer()
    {
        World w;
        const QString folder = data() + QStringLiteral("-app");
        stopHalfway(w, folder);
        TestSystem s(data(), w);
        w.entries.entries = {entry(Scope::Machine, QStringLiteral("1.0.0"), 7)};
        // nothing of ours can finish it beside that install, so both refusals say what can be forgotten, and where its files are
        const QString name = QFileInfo(folder).fileName();
        InstallRequest r = requestFor(m_download, QStringLiteral("1.0.0"));
        for (const bool repair : {false, true}) {
            r.personWantsRepair = repair;
            const auto p = prepare(s, r);
            QCOMPARE(int(refusal(p).value_or(Refusal::Busy)), int(Refusal::InstalledForAll));
            QVERIFY(std::get<Refused>(p).removalWaits && std::get<Refused>(p).oldFolder.endsWith(name));
        }
        const auto removing = prepareRemoval(s, {kApp});
        QCOMPARE(int(refusal(removing).value_or(Refusal::Busy)), int(Refusal::InstalledForAll));
        QVERIFY(std::get<Refused>(removing).removalWaits && std::get<Refused>(removing).oldFolder.endsWith(name));
        QCOMPARE(s.recordedApps().size(), qsizetype(1));
        const auto outcomes = recover(s).outcomes;
        QCOMPARE(int(outcomes.at(0).result), int(Result::RemovalUnfinished));
        QVERIFY(outcomes.at(0).forEveryone && outcomes.at(0).oldFolder.endsWith(name));
        QCOMPARE(s.recordedApps().size(), qsizetype(1));                  // this user's old files are still known
        w.entries.entries.clear();
        w.installs = [&](World &x) { allGoes(x, folder); };
        QCOMPARE(removed(s), ::result(Result::Removed));
    }

    void removedForThisUserOnly()
    {
        World w;
        const QString folder = data() + QStringLiteral("-app");
        w.entries.entries = {appIn(folder)};
        TestSystem s(data(), w);
        w.installs = [&](World &x) { allGoes(x, folder); x.entries.entries = {entry(Scope::Machine, QStringLiteral("1.0.0"), 7)}; };
        auto p = prepareRemoval(s, {kApp});
        QVERIFY(!refusal(p));
        const Outcome o = std::get<Outcome>(runRemoval(s, std::move(std::get<PreparedRemoval>(p))));
        QCOMPARE(int(o.result), int(Result::Removed));
        QVERIFY(o.forEveryone);
    }

    // Whatever our repair's result was: if the app is there again, it may be our doing, and the question is due.
    void aRepairThatCouldntBeCheckedIsStillOurs()
    {
        World w;
        const QString folder = data() + QStringLiteral("-app");
        stopHalfway(w, folder);
        TestSystem s(data(), w);
        InstallRequest r = requestFor(m_download, QStringLiteral("1.0.0"));
        r.personWantsRepair = true;
        w.installs = [&](World &x) { x.exitCode = 0; x.entries.entries = {appIn(folder, 5)}; x.entries.error = QStringLiteral("no"); };
        auto p = prepare(s, r);
        QVERIFY(!refusal(p));
        QCOMPARE(int(std::get<Outcome>(run(s, std::move(std::get<PreparedInstall>(p)))).result), int(Result::CantCheck));
        w.entries.error.clear();
        QCOMPARE(int(recover(s).outcomes.at(0).result), int(Result::KeepOrRemove));
    }

    void installedAgainElsewhereNamesTheOldFolder()
    {
        World w;
        const QString folder = data() + QStringLiteral("-app"), name = QFileInfo(folder).fileName();
        stopHalfway(w, folder);
        TestSystem s(data(), w);
        const QByteArray record = s.readRecord(kApp).bytes;
        w.entries.entries = {entry(Scope::User, QStringLiteral("2.0.0"), 7)};
        const auto outcomes = recover(s).outcomes;
        QCOMPARE(int(outcomes.at(0).result), int(Result::InstalledAgain));
        QVERIFY(outcomes.at(0).oldFolder.endsWith(name));
        QVERIFY(s.saveRecord(kApp, record));
        // without a new start of the manager: told with the install's result, and not lost by a refusal before that
        QCOMPARE(int(refusal(prepare(s, requestFor(m_download, QStringLiteral("1.0.0")))).value_or(Refusal::Busy)), int(Refusal::Older));
        QCOMPARE(s.recordedApps().size(), qsizetype(1));
        w.entries.entries = {entry(Scope::User, QStringLiteral("1.0.0"), 7)};
        w.installs = [](World &x) { x.exitCode = 0; x.entries.entries = {entry(Scope::User, QStringLiteral("1.0.0"), 9)}; };
        auto p = prepare(s, requestFor(m_download, QStringLiteral("1.0.0")));
        QVERIFY(!refusal(p));
        const Outcome o = std::get<Outcome>(run(s, std::move(std::get<PreparedInstall>(p))));
        QCOMPARE(int(o.result), int(Result::Installed));
        QVERIFY(!o.removalWaits && o.oldFolder.endsWith(name));
        QVERIFY(s.recordedApps().isEmpty());
    }

    // Windows brings the old entry back (power cut, System Restore): the app isn't there again, its removal is still halfway.
    void theOldEntryComesBack()
    {
        World w;
        const QString folder = data() + QStringLiteral("-app");
        const InstalledApp old = appIn(folder);
        for (const bool finishing : {false, true}) {
            stopHalfway(w, folder);
            TestSystem s(data(), w);
            if (finishing) QCOMPARE(removed(s), ::result(Result::RemovalUnfinished));
            w.entries.entries = {old};
            QCOMPARE(int(refusal(prepare(s, requestFor(m_download, QStringLiteral("1.0.0")))).value()), int(Refusal::RemovalUnfinished));
            QCOMPARE(int(recover(s).outcomes.at(0).result), int(Result::NotRemoved));
            QVERIFY(s.recordedApps().isEmpty());
        }
    }

    void aRepairLooksWhetherTheAppIsOpen()
    {
        World w;
        stopHalfway(w, data() + QStringLiteral("-app"));
        TestSystem s(data(), w);
        InstallRequest r = requestFor(m_download, QStringLiteral("1.0.0"));
        r.personWantsRepair = true;
        auto p = prepare(s, r);
        QVERIFY(!refusal(p));
        s.open.names << QStringLiteral("app.exe");                        // not listed, but it runs from its old folder
        QCOMPARE(int(refusal(run(s, std::move(std::get<PreparedInstall>(p)))).value_or(Refusal::Busy)), int(Refusal::AppIsOpen));
        QCOMPARE(int(refusal(prepare(s, r)).value_or(Refusal::Busy)), int(Refusal::AppIsOpen));
    }

    // An uninstaller with administrator rights that we didn't see deletes its own .exe a moment later.
    void theLastFileMayTakeAMoment()
    {
        World w;
        const QString folder = data() + QStringLiteral("-app");
        w.entries.entries = {appIn(folder)};
        w.installs = [&](World &x) { entryGoes(x); filesGo(folder); datGoes(folder); };
        TestSystem s(data(), w);
        int pauses = 0;
        s.whenPaused = [&] { if (++pauses == 5) { exeGoes(folder); QDir().rmdir(folder); } };
        QCOMPARE(removed(s), ::result(Result::Removed));
        w.entries.entries = {appIn(folder)};                              // and one that never goes isn't waited for for long
        QCOMPARE(removed(s), ::result(Result::RemovedFilesLeft));
        QVERIFY(pauses < 100);
    }

    void oneThatWindowsWouldEndWithUsIsWaitedFor()
    {
        World w;
        const QString folder = data() + QStringLiteral("-app");
        w.entries.entries = {appIn(folder)};
        w.installs = [&](World &x) { allGoes(x, folder); };
        w.tied = true;
        w.timeouts = 10;
        TestSystem s(data(), w);
        bool mayClose = true;
        QCOMPARE(removed(s, kApp, [&] { s.stopWaiting(); mayClose = s.mayClose(); }), ::result(Result::Removed));
        QVERIFY(!mayClose);
        QVERIFY(s.mayClose());                                            // over, so nothing would be ended
    }

    void oneThatCantBeToldKeepsTheWindowForGood()
    {
        World w;
        w.entries.entries = {appIn(data() + QStringLiteral("-app"))};
        w.tied = true;
        TestSystem s(data(), w);
        s.uninstallerUnknown = true;
        QCOMPARE(removed(s), ::result(Result::CantCheck));
        QVERIFY(!s.mayClose());
    }

    // The rule itself has its own tests; here, that both ways into a removal ask it.
    void anotherAppInTheFolderRefusesTheRemoval()
    {
        if (qEnvironmentVariable("ICESUITE_TEST_MAY_CHANGE_SYSTEM") != u"1") QSKIP("writes to Windows' list of installed apps; CI only");
        World w;
        const QString folder = data() + QStringLiteral("-app"), inner = QDir::toNativeSeparators(folder + QStringLiteral("/other"));
        const QString key = QStringLiteral("HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\icesuite-made-up-test");
        const auto reg = [](const QStringList &a) { return QProcess::execute(QStringLiteral("reg"), a); };
        TestSystem s(data(), w);
        w.entries.entries = {appIn(folder)};
        QVERIFY(QDir().mkpath(inner));
        QCOMPARE(reg({QStringLiteral("add"), key, QStringLiteral("/v"), QStringLiteral("InstallLocation"), QStringLiteral("/d"), inner, QStringLiteral("/f")}), 0);
        const auto listed = refusal(prepareRemoval(s, {kApp}));
        const int gone = reg({QStringLiteral("delete"), key, QStringLiteral("/f")});
        stopHalfway(w, folder);
        QCOMPARE(reg({QStringLiteral("add"), key, QStringLiteral("/v"), QStringLiteral("InstallLocation"), QStringLiteral("/d"), inner, QStringLiteral("/f")}), 0);
        const auto finishing = refusal(prepareRemoval(s, {kApp}));
        QCOMPARE(reg({QStringLiteral("delete"), key, QStringLiteral("/f")}) + gone, 0);
        QCOMPARE(int(listed.value_or(Refusal::Busy)), int(Refusal::FolderNotAllowed));
        QCOMPARE(int(finishing.value_or(Refusal::Busy)), int(Refusal::FolderNotAllowed));
        QVERIFY(!refusal(prepareRemoval(s, {kApp})));
    }

    void aLinkIsNoUninstaller_data()
    {
        QTest::addColumn<QString>("name");
        QTest::newRow("the .exe") << QStringLiteral("unins000.exe");
        QTest::newRow("the .dat") << QStringLiteral("unins000.dat");
    }
    void aLinkIsNoUninstaller()
    {
        if (qEnvironmentVariable("ICESUITE_TEST_MAY_CHANGE_SYSTEM") != u"1") QSKIP("making a file link needs administrator rights; CI only");
        QFETCH(QString, name);
        const QString folder = data() + QStringLiteral("-app"), elsewhere = data() + QStringLiteral("-elsewhere");
        World w;
        TestSystem s(data(), w);
        (void)appIn(elsewhere);
        w.entries.entries = {appIn(folder)};
        QVERIFY(QFile::remove(folder + u'/' + name));
        QCOMPARE(QProcess::execute(QStringLiteral("cmd"), {QStringLiteral("/c"), QStringLiteral("mklink"), QDir::toNativeSeparators(folder + u'/' + name), QDir::toNativeSeparators(elsewhere + u'/' + name)}), 0);
        const auto no = refusal(prepareRemoval(s, {kApp}));
        QVERIFY(no == Refusal::FolderNotAllowed || no == Refusal::UninstallerMissing);      // a link to a .dat has no bytes of its own
    }

    void someoneElsesUninstallerDoesntHideThatItIsGone()
    {
        World w;
        const QString folder = data() + QStringLiteral("-app");
        w.entries.entries = {appIn(folder)};
        writeFile(folder + QStringLiteral("/mine.txt"), "x");             // the folder stays, which doesn't count
        w.installs = [&](World &x) { allGoes(x, folder); };
        TestSystem s(data(), w);
        s.uninstallerUnknown = true;
        QCOMPARE(removed(s), ::result(Result::RemovedFilesLeft));
        QVERIFY(s.runFolders().isEmpty() && s.recordedApps().isEmpty());
        // but while something is left, it may be ours
        w.entries.entries = {appIn(folder)};
        w.installs = [&](World &x) { entryGoes(x); };
        QCOMPARE(removed(s), ::result(Result::CantCheck));
        QCOMPARE(named(recover(s)), QStringList{QStringLiteral("%1 %2").arg(kApp).arg(int(Unresolved::MayStillRun))});
        QCOMPARE(s.runFolders().size(), qsizetype(1));
        QVERIFY(forgetRemoval(s, kApp));
    }

    void aRemovalIsOverWhenItsSecondProgramIs()
    {
        World w;
        const QString folder = data() + QStringLiteral("-app");
        w.entries.entries = {appIn(folder)};
        TestSystem s(data(), w);
        // and the app is started again meanwhile, which must not make this endless
        w.installs = [&](World &x) { entryGoes(x); x.exitCode = 1; x.secondProgram = 4; s.open.names << QStringLiteral("app.exe"); };
        w.secondEnds = [&](World &x) { allGoes(x, folder); };
        QCOMPARE(removed(s), ::result(Result::Removed));
        QCOMPARE(w.secondProgram, 0);
    }

    void anOldRecordIsAnInstall()
    {
        World w;
        crashDuringInstall(w);
        w.processAlive = false;
        TestSystem s(data(), w);
        QByteArray old = s.readRecord(kApp).bytes;
        old.replace("\"format\": 2", "\"format\": 1").replace("    \"kind\": \"install\",\n", "");
        QVERIFY(!old.contains("kind"));
        QVERIFY(s.saveRecord(kApp, old));
        const auto outcomes = recover(s).outcomes;
        QCOMPARE(outcomes.size(), size_t(1));
        QCOMPARE(int(outcomes[0].result), int(Result::Interrupted));
        QVERIFY(outcomes[0].kind == Record::Kind::Install);
    }

    // --- changes planned for the next restart ---

    void plannedChangesAreReadWhole()
    {
        const QString a = QStringLiteral("\\??\\C:\\App\\one.dll"), b = QStringLiteral("\\??\\C:\\New\\two.dll"), c = QStringLiteral("!\\??\\C:\\App\\sub\\two.dll");
        QCOMPARE(parsePlannedChanges(raw({a, QString(), b, c, QStringLiteral("\\??\\C:\\Application\\x"), QString()})),
                 QStringList({QStringLiteral("C:\\App\\one.dll"), QStringLiteral("C:\\New\\two.dll"), QStringLiteral("C:\\App\\sub\\two.dll"), QStringLiteral("C:\\Application\\x")}));
        QVERIFY(parsePlannedChanges({}).isEmpty());
        QVERIFY(parsePlannedChanges(raw({})).isEmpty());
        QCOMPARE(inFolder({QStringLiteral("C:\\App\\one.dll"), QStringLiteral("c:\\app"), QStringLiteral("C:\\Application\\x"), QStringLiteral("C:\\")}, QStringLiteral("C:/APP/")),
                 QStringList({QStringLiteral("C:\\App\\one.dll"), QStringLiteral("c:\\app")}));
    }

    void aPlannedDeletionHoldsUpAnInstallOnce()
    {
        World w;
        w.installs = [](World &x) { installsFor(x, Scope::User, QStringLiteral("1.0.0")); };          // in C:\Somewhere
        TestSystem s(data(), w);
        s.standard = QStringLiteral("C:\\Standard");
        InstallRequest r = requestFor(m_download, QStringLiteral("1.0.0"));
        s.planned = std::nullopt;
        QVERIFY(!refusal(prepare(s, r)));                                 // can't be read: goes on
        s.planned = QStringList{QStringLiteral("C:\\Other\\a.dll")};
        QVERIFY(!refusal(prepare(s, r)));
        s.planned = QStringList{QStringLiteral("C:\\Standard\\a.dll")};
        QCOMPARE(int(refusal(prepare(s, r)).value()), int(Refusal::RestartFirst));
        QCOMPARE(int(refusal(prepare(s, r)).value()), int(Refusal::RestartFirst));     // no restart yet
        r.personGoesOn = true;
        QVERIFY(!refusal(prepare(s, r)));
        r.personGoesOn = false;
        s.started += 3600 * 1000;                                         // restarted, and it is still planned
        QVERIFY(!refusal(prepare(s, r)));
        s.planned = QStringList{QStringLiteral("C:\\Standard\\b.dll")};   // something new
        QCOMPARE(int(refusal(prepare(s, r)).value()), int(Refusal::RestartFirst));
    }

    void aPlannedDeletionIsToldAfterwards()
    {
        World w;
        w.installs = [](World &x) { installsFor(x, Scope::User, QStringLiteral("1.0.0")); };
        TestSystem s(data(), w);
        s.planned = QStringList{QStringLiteral("C:\\Somewhere\\a.dll")};
        auto p = prepare(s, requestFor(m_download, QStringLiteral("1.0.0")));
        QVERIFY(!refusal(p));
        const auto r = run(s, std::move(std::get<PreparedInstall>(p)));
        QCOMPARE(int(std::get<Outcome>(r).result), int(Result::Installed));
        QVERIFY(std::get<Outcome>(r).restart);
    }

    void windowsOwnListIsRead()
    {
        if (qEnvironmentVariable("ICESUITE_TEST_MAY_CHANGE_SYSTEM") != u"1") QSKIP("changes what the next restart does; CI only");
        System real(data());
        const QString folder = QDir::toNativeSeparators(data() + QStringLiteral("-app"));
        QVERIFY(QDir().mkpath(folder));
        writeFile(folder + QStringLiteral("/a.dll"), "x");
        const auto before = real.plannedChanges();
        QVERIFY(before.has_value());
        QVERIFY(inFolder(*before, folder).isEmpty());
        QVERIFY(MoveFileExW(reinterpret_cast<LPCWSTR>((folder + QStringLiteral("\\a.dll")).utf16()), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT));
        const auto after = real.plannedChanges();
        QVERIFY(after.has_value());
        QCOMPARE(inFolder(*after, folder).size(), qsizetype(1));
    }

    void oneThatWindowsWouldEndWithUsKeepsTheWindow()
    {
        System real(data());
        QVERIFY(real.mayClose());
        {
            const auto one = real.stayOpen(), two = real.stayOpen();
            QVERIFY(!real.mayClose());
        }
        QVERIFY(real.mayClose());
    }

    void whatIsLeftOnTheDisk()
    {
        System real(data());
        const QString folder = data() + QStringLiteral("-app"), exe = QDir::toNativeSeparators(folder + QStringLiteral("/unins000.exe"));
        const auto look = [&](const QString &p) { const Remains r = real.remains(p); return QStringLiteral("%1%2%3%4").arg(int(r.known)).arg(int(r.folder)).arg(int(r.exe)).arg(int(r.dat)); };
        QCOMPARE(look(exe), QStringLiteral("1000"));
        (void)appIn(folder);
        QCOMPARE(look(exe), QStringLiteral("1111"));
        writeFile(folder + QStringLiteral("/unins000.dat"), "");
        QCOMPARE(look(exe), QStringLiteral("1110"));
        exeGoes(folder);
        QCOMPARE(look(exe), QStringLiteral("1100"));
        QVERIFY(!real.remains(QStringLiteral("Q:\\App\\unins000.exe")).known);      // a drive that isn't there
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

    // --- real uninstallers ---

    // Installs a made-up app; its folder, or nothing.
    QString installed(LiveSystem &s, const char *file, const QString &app)
    {
        auto p = prepare(s, requestFor(installer(file), QStringLiteral("1.0.0"), app));
        if (refusal(p)) return {};
        const auto r = run(s, std::move(std::get<PreparedInstall>(p)), stuck);
        if (refusal(r) || std::get<Outcome>(r).result != Result::Installed) return {};
        return findInstalled(app).entries.value(0).location;
    }

    void aRealAppIsRemoved()
    {
        if (qEnvironmentVariable("ICESUITE_TEST_INSTALLERS").isEmpty()) QSKIP("ICESUITE_TEST_INSTALLERS not set");
        LiveSystem s(data());
        QString folder = installed(s, "good-1.0.0.exe", kApp);
        QVERIFY(!folder.isEmpty());
        QCOMPARE(removed(s, kApp, stuck), ::result(Result::Removed));
        QVERIFY(findInstalled(kApp).entries.isEmpty() && !QDir(folder).exists());

        folder = installed(s, "good-1.0.0.exe", kApp);                    // with a file of the person's own
        writeFile(QDir(folder).filePath(QStringLiteral("mine.txt")), "x");
        QCOMPARE(removed(s, kApp, stuck), ::result(Result::RemovedFilesLeft));
        QCOMPARE(QDir(folder).entryList(QDir::Files), QStringList{QStringLiteral("mine.txt")});
        QVERIFY(QDir(folder).removeRecursively());

        folder = installed(s, "good-1.0.0.exe", kApp);                    // while another program holds one of its files
        const QString held = QDir(folder).filePath(QStringLiteral("app.exe"));
        const HANDLE h = CreateFileW(reinterpret_cast<LPCWSTR>(held.utf16()), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        QVERIFY(h != INVALID_HANDLE_VALUE);
        const QString r = removed(s, kApp, stuck);
        CloseHandle(h);
        QCOMPARE(r, ::result(Result::RemovedFilesLeft));
        QCOMPARE(QDir(folder).entryList(QDir::Files), QStringList{QStringLiteral("app.exe")});
        QVERIFY(QDir(folder).removeRecursively());
        QVERIFY(s.runFolders().isEmpty() && s.recordedApps().isEmpty());
    }

    void aRealRemovalSurvivesOurCrash()
    {
        if (qEnvironmentVariable("ICESUITE_TEST_INSTALLERS").isEmpty()) QSKIP("ICESUITE_TEST_INSTALLERS not set");
        const QString many = QStringLiteral("icesuite-live-many");
        bool crashed = false;
        QString folder;
        {
            LiveSystem s(data());
            folder = installed(s, "many-1.0.0.exe", many);
            QVERIFY(!folder.isEmpty());
            s.crashAt = System::Point::LetGo;
            auto p = prepareRemoval(s, {many});
            QVERIFY(!refusal(p));
            try { (void)runRemoval(s, std::move(std::get<PreparedRemoval>(p))); } catch (const Crash &) { crashed = true; }
        }
        QVERIFY(crashed);
        LiveSystem next(data());
        const auto outcomes = recover(next, {{}, {}, [](const QString &) { stuck(); }}).outcomes;
        QCOMPARE(outcomes.size(), size_t(1));
        QCOMPARE(int(outcomes[0].result), int(Result::Removed));
        QVERIFY(!QDir(folder).exists());
        QVERIFY(next.recordedApps().isEmpty());
        QTRY_VERIFY((recover(next), next.runFolders().isEmpty()));
    }

    // Ends one of the uninstaller's two programs once Windows' entry is gone.
    void aRealRemovalIsStopped_data()
    {
        QTest::addColumn<bool>("first");
        QTest::newRow("the first program ends, the second goes on") << true;
        QTest::newRow("the second ends halfway") << false;
    }
    void aRealRemovalIsStopped()
    {
        if (qEnvironmentVariable("ICESUITE_TEST_INSTALLERS").isEmpty()) QSKIP("ICESUITE_TEST_INSTALLERS not set");
        QFETCH(bool, first);
        const QString many = QStringLiteral("icesuite-live-many");
        LiveSystem s(data());
        const QString folder = installed(s, "many-1.0.0.exe", many);
        QVERIFY(!folder.isEmpty());
        std::atomic<bool> ended{false}, enough{false};
        std::thread killer([&] {
            HANDLE h = nullptr;
            while (!enough && !h) {
                if (const DWORD second = programNamed(L"_unins.tmp"))
                    h = OpenProcess(PROCESS_TERMINATE, FALSE, first ? programNamed(L"unins000.exe") : second);
            }
            while (!enough && !findInstalled(many).entries.isEmpty()) {}
            if (h && !enough) ended = TerminateProcess(h, 1);
            if (h) CloseHandle(h);
        });
        const QString r = removed(s, many, stuck);
        enough = true;
        killer.join();
        QVERIFY(ended);
        if (first) {
            QCOMPARE(r, ::result(Result::Removed));
        } else {
            QCOMPARE(r, ::result(Result::RemovalUnfinished));
            QVERIFY(QFile::exists(QDir(folder).filePath(QStringLiteral("unins000.dat"))));
            QCOMPARE(removed(s, many, stuck), ::result(Result::Removed));              // finished
        }
        QVERIFY(!QDir(folder).exists());
        QVERIFY(s.recordedApps().isEmpty());
        QTRY_VERIFY((recover(s), s.runFolders().isEmpty()));
    }


private:
    std::vector<std::function<void(TestSystem &, InstallRequest &)>> m_changes;
    std::vector<std::function<void(World &, const QString &)>> m_removals;
};

QTEST_GUILESS_MAIN(TstRunner)
#include "tst_runner.moc"
