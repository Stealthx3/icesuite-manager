// lab-probe: the core with nothing replaced, driven by the lab visit's script (docs/LAB-VISIT.md). Not part of the product and
// never shipped. It can't get around any check; it only chooses when to stop, and prints what the core answered.
//
//   lab-probe rights                          what Windows says about this program; the list of planned changes
//   lab-probe install FILE APP VERSION …      prepare() and run()
//   lab-probe remove APP …                    prepareRemoval() and runRemoval()
//   lab-probe recover [--close-after=MS]
//   lab-probe state APP                       what is listed, on the disk, and on record
//   lab-probe hold SECONDS                    makes a run folder and says what is seen running from it
//   lab-probe mark FILE                       marks a file for deletion at the next restart
// Options: --out=FILE, --closed, --go-on, --repair (the person's answers), --crash-at=POINT, --close-at=POINT,
//   --close-after=MS (after it was let go). POINT: prepared, started, recorded, letgo, ended, judged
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

using namespace icesuite;

namespace {

const QStringList kRefusals{"AllUsers", "StartedElevated", "AlwaysElevated", "NotInstallable", "Busy", "Unfinished", "RemovalUnfinished", "RestartFirst",
    "CantReadInstalled", "InstalledForAll", "AppIsOpen", "CantTellIfOpen", "Older", "FolderFailed", "CheckFailed", "WrongApp", "WrongVersion", "Changed",
    "NeedsElevation", "NotStarted", "Closing", "ThisManager", "NotInstalled", "StrangeUninstaller", "UninstallerMissing", "UninstallerBusy", "FolderNotAllowed"};
static_assert(int(Refusal::FolderNotAllowed) == 26);
const QStringList kResults{"Installed", "InstalledRestartNeeded", "RestartFirst", "SeemsInstalled", "NotInstalled", "InstalledForAllUsers", "Failed", "CantCheck",
    "Interrupted", "Removed", "RemovedFilesLeft", "NotRemoved", "EntryLeft", "RemovalUnfinished", "InstalledAgain", "KeepOrRemove"};
static_assert(int(Result::KeepOrRemove) == 15);
const QStringList kPoints{"started", "recorded", "letgo", "ended", "judged"};
static_assert(int(System::Point::Judged) == 4);
const QStringList kWhys{"RecordClosed", "MayStillRun", "NewerManager"};
const QStringList kElevations{"Normal", "StartedElevated", "AlwaysElevated", "Unknown"};

QFile g_out;
void say(const QString &line)
{
    const QByteArray text = (QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss.zzz ")) + line + u'\n').toUtf8();
    fwrite(text.constData(), 1, size_t(text.size()), stdout);
    fflush(stdout);
    if (!g_out.isOpen()) return;
    g_out.write(text);
    g_out.flush();
    FlushFileBuffers(HANDLE(_get_osfhandle(g_out.handle())));             // a power cut may be next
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
    OpenPrograms openUninstallers(const QString &uninstaller, const QString &runFolder) const override
    {
        return told(System::openUninstallers(uninstaller, runFolder));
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

int state(LabSystem &s, const QString &app)
{
    const Inventory inv = s.installed(app);
    if (!inv.isKnown()) say(QStringLiteral("list not readable"));
    for (const InstalledApp &a : inv.entries) say(QStringLiteral("listed %1 %2").arg(scopeName(a.scope), a.version));
    if (inv.isKnown() && inv.entries.isEmpty()) say(QStringLiteral("not listed"));
    const QString folder = qEnvironmentVariable("LOCALAPPDATA") + QStringLiteral("\\Programs\\") + app;      // where test-app.iss goes
    const Remains r = s.remains(folder + QStringLiteral("\\unins000.exe"));
    say(QStringLiteral("disk known=%1 folder=%2 exe=%3 dat=%4 app=%5").arg(int(r.known)).arg(int(r.folder)).arg(int(r.exe)).arg(int(r.dat))
            .arg(int(QFile::exists(folder + QStringLiteral("\\app.exe")))));
    say(QStringLiteral("records=%1 runfolders=%2").arg(s.recordedApps().size()).arg(s.runFolders().size()));
    return 0;
}

int hold(LabSystem &s, int seconds)
{
    QString error;
    auto f = s.makeRunFolder(&error);
    if (!f) { say(error); return 1; }
    if (!QFile::copy(qEnvironmentVariable("SystemRoot") + QStringLiteral("/System32/ping.exe"), f->installer)) return 1;
    say(QStringLiteral("holding ") + f->name);
    for (int i = 0; i < seconds * 5; ++i) {
        (void)s.openPrograms(s.runFolderPath(f->name));
        Sleep(200);
    }
    f->inUse.reset();
    s.removeRunFolder(f->name);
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
        const Recovery all = recover(s, {tell, [](const Unresolved &u) { say(QStringLiteral("unresolved %1 %2").arg(u.app, kWhys.at(int(u.why)))); },
                                         [](const QString &a) { say(QStringLiteral("still running ") + a); }});
        if (all.outcomes.empty() && all.unresolved.empty()) say(QStringLiteral("nothing to recover"));
        code = 0;
    } else if (command == u"state" && words.size() == 2) {
        code = state(s, app);
    } else if (command == u"hold" && words.size() == 2) {
        code = hold(s, words[1].toInt());
    } else if (command == u"mark" && words.size() == 2) {
        code = MoveFileExW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(words[1]).utf16()), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT) ? 0 : 1;
        say(code ? QStringLiteral("mark failed") : QStringLiteral("marked"));
    }
    say(QStringLiteral("done"));
    return code;
}
