// lab-probe: the core with nothing replaced, driven by the lab visit's script (docs/LAB-VISIT.md). Not part of the product and
// never shipped. It can't get around any check; it only chooses when to stop, and prints what the core answered.
//
//   lab-probe rights                          what Windows says about this program; the list of planned changes
//   lab-probe install FILE APP VERSION …      prepare() and run()
//   lab-probe remove APP …                    prepareRemoval() and runRemoval()
//   lab-probe recover [--close-after=MS]
//   lab-probe forget APP                      forgetRemoval()
//   lab-probe state APP [FOLDER]              what is listed, on the disk, and on record
//   lab-probe look SECONDS                    which uninstallers this program can see, and where they run from
//   lab-probe mark FILE                       marks a file for deletion at the next restart
// Options: --out=FILE, --closed, --go-on, --repair (the person's answers), --crash-at=POINT, --close-at=POINT,
//   --close-after=MS (after it was let go), --no-flush (its output isn't forced to the disk, nor what Windows would write with it). POINT: prepared, started, recorded, letgo, ended, judged
#include "removal.h"
#include "runner.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>

#include <cstdio>
#include <io.h>
#include <thread>

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>

using namespace icesuite;

namespace {

const QStringList kRefusals{"AllUsers", "StartedElevated", "AlwaysElevated", "NotInstallable", "Busy", "Unfinished", "RemovalUnfinished", "AppIsBack", "RestartFirst",
    "CantReadInstalled", "InstalledForAll", "AppIsOpen", "CantTellIfOpen", "Older", "FolderFailed", "CheckFailed", "SignatureWithdrawn", "CheckNotCompleted", "WrongApp", "WrongVersion", "Changed",
    "NeedsElevation", "NotStarted", "Closing", "ThisManager", "NotInstalled", "StrangeUninstaller", "UninstallerMissing", "UninstallerBusy", "FolderNotAllowed"};
static_assert(int(Refusal::FolderNotAllowed) == 29);
const QStringList kResults{"Installed", "InstalledRestartNeeded", "RestartFirst", "SeemsInstalled", "NotInstalled", "InstalledForAllUsers", "Failed", "CantCheck",
    "Interrupted", "Removed", "RemovedFilesLeft", "NotRemoved", "EntryLeft", "RemovalUnfinished", "InstalledAgain", "KeepOrRemove"};
static_assert(int(Result::KeepOrRemove) == 15);
const QStringList kPoints{"started", "recorded", "letgo", "ended", "judged"};
static_assert(int(System::Point::Judged) == 4);
const QStringList kWhys{"RecordClosed", "MayStillRun", "NewerManager"};
const QStringList kElevations{"Normal", "StartedElevated", "AlwaysElevated", "Unknown"};

QFile g_out;
bool g_flush = true;
void say(const QString &line)
{
    const QByteArray text = (QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss.zzz ")) + line + u'\n').toUtf8();
    fwrite(text.constData(), 1, size_t(text.size()), stdout);
    fflush(stdout);
    if (!g_out.isOpen()) return;
    g_out.write(text);
    g_out.flush();
    if (g_flush) FlushFileBuffers(HANDLE(_get_osfhandle(g_out.handle())));             // a power cut may be next
}

class LabSystem : public System
{
public:
    using System::System;
    QString crashAt, closeAt;
    int closeAfter = -1;
    int patienceMs() const override { return 30 * 1000; }
    void at(const QString &point)
    {
        say(QStringLiteral("reached ") + point);
        if (crashAt == point) TerminateProcess(GetCurrentProcess(), 99);
        if (closeAt == point) stopWaiting();
        if (point == u"letgo") closeLater();
    }
    void closeLater()
    {
        if (closeAfter >= 0) std::thread([this] { Sleep(DWORD(closeAfter)); say(QStringLiteral("closing")); stopWaiting(); }).detach();
    }
    void reached(Point p) override { at(kPoints.at(int(p))); }
    OpenPrograms openUninstallers(const QString &uninstaller, const QString &runFolder, quint64 since) const override
    {
        return told(System::openUninstallers(uninstaller, runFolder, since));
    }
    OpenPrograms openPrograms(const QString &folder) const override { return told(System::openPrograms(folder)); }

private:
    OpenPrograms told(OpenPrograms o) const
    {
        const QString now = o.none() ? QStringLiteral("none") : (o.names + (o.known ? QStringList() : QStringList(QStringLiteral("(can't tell)")))).join(u' ');
        if (now != m_last) say(QStringLiteral("running: ") + now);
        m_last = now;
        return o;
    }
    mutable QString m_last = QStringLiteral("none");
};

int refused(const Refused &no) { say(QStringLiteral("refused ") + kRefusals.at(int(no.why)) + (no.detail.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(no.detail))); return 0; }
void tell(const Outcome &o)
{
    say(QStringLiteral("result %1 %2 exit=%3%4%5").arg(kResults.at(int(o.result)), o.app, o.exitCode ? QString::number(*o.exitCode) : QStringLiteral("unknown"),
                                                     o.restart ? QStringLiteral(" restart") : QString(), o.removalWaits ? QStringLiteral(" removal-waits") : QString()));
}

int rights(LabSystem &s)
{
    say(QStringLiteral("elevation ") + kElevations.at(int(s.elevation())));
    const auto before = s.plannedChanges();
    say(before ? QStringLiteral("planned changes: readable, %1").arg(before->size()) : QStringLiteral("planned changes: not readable"));
    // can this program add to the list?
    const QString file = QDir::toNativeSeparators(QDir::tempPath() + QStringLiteral("/icesuite-lab-mark.txt"));
    QFile f(file);
    if (!f.open(QIODevice::WriteOnly)) return 1;
    f.close();
    const bool ok = MoveFileExW(reinterpret_cast<LPCWSTR>(file.utf16()), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    const DWORD why = GetLastError();
    say(ok ? QStringLiteral("marking a file: allowed") : QStringLiteral("marking a file: refused, error %1").arg(why));
    if (const auto after = s.plannedChanges()) say(QStringLiteral("planned changes after it: %1").arg(after->size()));
    f.remove();
    return 0;
}

int state(LabSystem &s, const QString &app, QString folder)
{
    const Inventory inv = s.installed(app);
    if (!inv.isKnown()) say(QStringLiteral("list not readable"));
    for (const InstalledApp &a : inv.entries) say(QStringLiteral("listed %1 %2").arg(scopeName(a.scope), a.version));
    if (inv.isKnown() && inv.entries.isEmpty()) say(QStringLiteral("not listed"));
    if (folder.isEmpty()) folder = qEnvironmentVariable("LOCALAPPDATA") + QStringLiteral("\\Programs\\") + app;      // where test-app.iss goes
    const Remains r = s.remains(folder + QStringLiteral("\\unins000.exe"));
    say(QStringLiteral("disk known=%1 folder=%2 exe=%3 dat=%4 app=%5").arg(int(r.known)).arg(int(r.folder)).arg(int(r.exe)).arg(int(r.dat))
            .arg(int(QFile::exists(folder + QStringLiteral("\\app.exe")))));
    say(QStringLiteral("records=%1 runfolders=%2").arg(s.recordedApps().size()).arg(s.runFolders().size()));
    return 0;
}

// Every _unins.tmp and unins000.exe that runs, as an ordinary program sees it. Says what kind of folder, never the path.
int look(int seconds)
{
    const auto real = [](const QString &path) { const QString p = QFileInfo(path).canonicalFilePath(); return QDir::toNativeSeparators(p.isEmpty() ? path : p).toLower() + u'\\'; };
    const QString runs = real(qEnvironmentVariable("LOCALAPPDATA") + QStringLiteral("/IceSuite Manager Lab")), temp = real(QDir::tempPath()),
                  windows = real(qEnvironmentVariable("SystemRoot")), profile = real(QDir::homePath()), users = real(QFileInfo(QDir::homePath()).path());
    QSet<QString> told;
    for (int i = 0; i < seconds * 20; ++i, Sleep(50)) {
        const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        PROCESSENTRY32W e{};
        e.dwSize = sizeof(e);
        for (BOOL more = Process32FirstW(all, &e); more; more = Process32NextW(all, &e)) {
            const QString name = QString::fromWCharArray(e.szExeFile).toLower();
            if (name != u"_unins.tmp" && name != u"unins000.exe") continue;
            QString where = QStringLiteral("its path can't be read");
            if (const HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID)) {
                wchar_t path[2048];
                DWORD n = 2048;
                if (QueryFullProcessImageNameW(h, 0, path, &n)) {
                    const QString p = QString::fromWCharArray(path, int(n)).toLower();
                    where = p.startsWith(runs) ? QStringLiteral("in our run folder") : p.startsWith(temp) ? QStringLiteral("in this account's TEMP")
                          : p.startsWith(windows) ? QStringLiteral("in Windows' TEMP") : p.startsWith(profile) ? QStringLiteral("in this account's profile")
                          : p.startsWith(users) ? QStringLiteral("in another account's profile") : QStringLiteral("somewhere else");
                }
                CloseHandle(h);
            }
            const QString line = name + QStringLiteral(": ") + where;
            if (!told.contains(line)) say(line);
            told << line;
        }
        CloseHandle(all);
    }
    return 0;
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication qt(argc, argv);
    QStringList words;
    QHash<QString, QString> options;
    for (const QString &a : qt.arguments().mid(1)) {
        if (a.startsWith(u"--")) options[a.mid(2).section(u'=', 0, 0)] = a.section(u'=', 1);
        else words << a;
    }
    if (options.contains(QStringLiteral("out"))) {
        g_out.setFileName(options[QStringLiteral("out")]);
        if (!g_out.open(QIODevice::WriteOnly | QIODevice::Append)) return 2;
    }
    g_flush = !options.contains(QStringLiteral("no-flush"));
    LabSystem s(qEnvironmentVariable("LOCALAPPDATA") + QStringLiteral("/IceSuite Manager Lab"));
    s.crashAt = options.value(QStringLiteral("crash-at"));
    s.closeAt = options.value(QStringLiteral("close-at"));
    if (options.contains(QStringLiteral("close-after"))) s.closeAfter = options[QStringLiteral("close-after")].toInt();
    const QString command = words.value(0), app = words.value(command == u"install" ? 2 : 1);
    const auto stillRunning = [] { say(QStringLiteral("still running after 30 s")); };

    int code = 2;
    if (command == u"rights") {
        code = rights(s);
    } else if (command == u"install" && words.size() == 4) {
        QFile f(words[1]);
        if (!f.open(QIODevice::ReadOnly)) { say(QStringLiteral("no such installer")); return 2; }
        const QByteArray bytes = f.readAll();
        f.close();
        InstallRequest r;
        r.app = r.name = app;
        r.downloadedFile = words[1];
        r.installer.arch = QStringLiteral("x64");
        r.installer.type = QStringLiteral("exe");
        r.installer.size = bytes.size();
        r.installer.sha256 = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
        r.installer.silentArgs = {QStringLiteral("/VERYSILENT")};
        r.installer.scopes = {Scope::User};
        r.installer.identity.uninstallKey = uninstallKeyFor(app);
        r.release.version = words[3];
        r.channel = testChannel();
        r.personSaysClosed = options.contains(QStringLiteral("closed"));
        r.personGoesOn = options.contains(QStringLiteral("go-on"));
        r.personWantsRepair = options.contains(QStringLiteral("repair"));
        auto p = prepare(s, r);
        code = 0;
        if (const auto *no = std::get_if<Refused>(&p)) {
            refused(*no);
        } else {
            s.at(QStringLiteral("prepared"));
            const auto done = run(s, std::move(std::get<PreparedInstall>(p)), stillRunning);
            if (const auto *no = std::get_if<Refused>(&done)) refused(*no);
            else tell(std::get<Outcome>(done));
        }
    } else if (command == u"remove" && words.size() == 2) {
        auto p = prepareRemoval(s, {app, options.contains(QStringLiteral("closed"))});
        code = 0;
        if (const auto *no = std::get_if<Refused>(&p)) {
            refused(*no);
        } else {
            s.at(QStringLiteral("prepared"));
            const auto done = runRemoval(s, std::move(std::get<PreparedRemoval>(p)), stillRunning);
            if (const auto *no = std::get_if<Refused>(&done)) refused(*no);
            else tell(std::get<Outcome>(done));
        }
    } else if (command == u"recover") {
        s.closeLater();
        RecoveryNews news;
        news.settled = [](const Outcome &o) { tell(o); };
        news.unresolved = [](const Unresolved &u) { say(QStringLiteral("unresolved %1 %2").arg(u.app, kWhys.at(int(u.why)))); };
        news.stillRunning = [](const QString &a) { say(QStringLiteral("still running ") + a); };
        const Recovery all = recover(s, news);
        if (all.outcomes.empty() && all.unresolved.empty()) say(QStringLiteral("nothing to recover"));
        code = 0;
    } else if (command == u"forget" && words.size() == 2) {
        say(!forgetRemoval(s, app) ? QStringLiteral("forgotten") : QStringLiteral("not forgotten"));
        code = 0;
    } else if (command == u"state" && words.size() >= 2) {
        code = state(s, app, words.value(2));
    } else if (command == u"look" && words.size() == 2) {
        code = look(words[1].toInt());
    } else if (command == u"mark" && words.size() == 2) {
        code = MoveFileExW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(words[1]).utf16()), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT) ? 0 : 1;
        say(code ? QStringLiteral("mark failed") : QStringLiteral("marked"));
    }
    say(QStringLiteral("done"));
    return code;
}
