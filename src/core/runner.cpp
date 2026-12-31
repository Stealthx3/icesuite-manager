#include "runner.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

namespace icesuite {

PreparedInstall::PreparedInstall(PreparedInstall &&o) noexcept
    : m_system(o.m_system), m_app(std::move(o.m_app)), m_version(std::move(o.m_version)), m_program(std::move(o.m_program)),
      m_arguments(std::move(o.m_arguments)), m_before(std::move(o.m_before)), m_lock(std::move(o.m_lock)),
      m_folder(std::move(o.m_folder)), m_file(std::move(o.m_file))
{
    o.m_system = nullptr;
}

PreparedInstall::~PreparedInstall()
{
    if (!m_system) return;
    m_file.reset();
    m_folder.inUse.reset();
    m_system->removeRunFolder(m_folder.name);
}

namespace {

std::optional<Refused> refusedForElevation(const System &system)
{
    switch (system.elevation()) {
    case Elevation::Normal: return std::nullopt;
    case Elevation::StartedElevated: return Refused{Refusal::StartedElevated, {}};
    case Elevation::AlwaysElevated: return Refused{Refusal::AlwaysElevated, {}};
    case Elevation::Unknown: break;
    }
    return Refused{Refusal::StartedElevated, QStringLiteral("Windows didn't say whether this program runs as administrator")};
}

// Step 3: nothing for all users, everything readable, and the app closed.
std::optional<Refused> refusedForState(const System &system, const Inventory &now)
{
    if (!now.isKnown()) return Refused{Refusal::CantReadInstalled, now.error};
    QStringList open;
    for (const InstalledApp &a : now.entries) {
        if (a.scope == Scope::Machine) return Refused{Refusal::InstalledForAll, a.version};
        open << system.openPrograms(a.location);
    }
    if (!open.isEmpty()) return Refused{Refusal::AppIsOpen, open.join(QStringLiteral(", "))};
    return std::nullopt;
}

QJsonObject toJson(const InstalledApp &a)
{
    return {{QStringLiteral("scope"), scopeName(a.scope)}, {QStringLiteral("in32BitList"), a.in32BitList},
            {QStringLiteral("name"), a.name}, {QStringLiteral("version"), a.version}, {QStringLiteral("location"), a.location},
            {QStringLiteral("uninstallCommand"), a.uninstallCommand}, {QStringLiteral("changed"), QString::number(a.changed)}};
}
InstalledApp fromJson(const QJsonObject &o)
{
    InstalledApp a;
    a.scope = o.value(u"scope").toString() == scopeName(Scope::Machine) ? Scope::Machine : Scope::User;
    a.in32BitList = o.value(u"in32BitList").toBool();
    a.name = o.value(u"name").toString();
    a.version = o.value(u"version").toString();
    a.location = o.value(u"location").toString();
    a.uninstallCommand = o.value(u"uninstallCommand").toString();
    a.changed = o.value(u"changed").toString().toULongLong();
    return a;
}

// Written before the installer may run, so that a crash at any later moment can be sorted out.
struct Record {
    QString version, folder;
    Inventory before;
    quint32 processId = 0;
    quint64 processStart = 0;

    QByteArray toBytes() const
    {
        QJsonArray entries;
        for (const InstalledApp &a : before.entries) entries << toJson(a);
        return QJsonDocument(QJsonObject{{QStringLiteral("format"), 1}, {QStringLiteral("version"), version},
                                         {QStringLiteral("scope"), scopeName(Scope::User)}, {QStringLiteral("folder"), folder},
                                         {QStringLiteral("before"), entries}, {QStringLiteral("processId"), qint64(processId)},
                                         {QStringLiteral("processStart"), QString::number(processStart)}}).toJson();
    }
    static std::optional<Record> fromBytes(const QByteArray &bytes)
    {
        const QJsonObject o = QJsonDocument::fromJson(bytes).object();
        Record r;
        r.version = o.value(u"version").toString();
        r.folder = o.value(u"folder").toString();
        if (o.value(u"format").toInt() != 1 || r.version.isEmpty() || !isRunFolderName(r.folder) || !o.value(u"before").isArray()) return std::nullopt;
        for (const QJsonValue &v : o.value(u"before").toArray()) r.before.entries << fromJson(v.toObject());
        r.processId = quint32(o.value(u"processId").toInteger());
        r.processStart = o.value(u"processStart").toString().toULongLong();
        return r;
    }
};

// Waits as long as it takes; false when waiting itself fails.
bool waitFor(const System &system, InstallerProcess &process, const std::function<void()> &stillRunning)
{
    for (bool told = false;;) {
        switch (process.wait(system.patienceMs())) {
        case InstallerProcess::Wait::Ended: return true;
        case InstallerProcess::Wait::Failed: return false;
        case InstallerProcess::Wait::StillRunning:
            if (!told && stillRunning) stillRunning();
            told = true;
        }
    }
}

} // namespace

Result judge(const Inventory &before, const Inventory &after, const QString &version, std::optional<quint32> exitCode)
{
    // First, whatever else is true: did it install for everyone? Any entry for all users that wasn't there exactly so before.
    for (const InstalledApp &a : after.entries)
        if (a.scope == Scope::Machine && !before.entries.contains(a)) return Result::InstalledForAllUsers;
    if (!after.isKnown() || !before.isKnown()) return Result::CantCheck;
    if (exitCode == kRestartFirst) return Result::RestartFirst;

    bool there = false;
    for (const InstalledApp &a : after.entries)
        there |= a.scope == Scope::User && a.version == version && !before.entries.contains(a);
    if (!exitCode) return there ? Result::Installed : Result::Interrupted;
    if (*exitCode == 0) return there ? Result::Installed : Result::NotInstalled;
    if (*exitCode == kRestartNeeded) return there ? Result::InstalledRestartNeeded : Result::NotInstalled;
    return Result::Failed;
}

std::variant<PreparedInstall, Refused> prepare(System &system, const InstallRequest &r)
{
    // 1. never for all users, never as administrator
    if (r.scope != Scope::User) return Refused{Refusal::AllUsers, {}};
    if (auto no = refusedForElevation(system)) return *no;
    const auto arguments = installArguments(r.installer, r.scope);
    if (!arguments) return Refused{Refusal::NotInstallable, QStringLiteral("the feed doesn't say how to install it")};
    if (uninstallKeyFor(r.app).isEmpty() || r.installer.identity.uninstallKey != uninstallKeyFor(r.app))
        return Refused{Refusal::NotInstallable, QStringLiteral("the feed names another program's entry")};

    // 2. one install of an app at a time
    PreparedInstall p(system);
    p.m_app = r.app;
    p.m_version = r.release.version;
    p.m_arguments = *arguments;
    p.m_lock = system.lockApp(r.app);
    if (!p.m_lock) return Refused{Refusal::Busy, {}};
    if (system.records().contains(r.app)) return Refused{Refusal::Unfinished, {}};

    // 3. what is there now
    p.m_before = system.installed(r.app);
    if (auto no = refusedForState(system, p.m_before)) return *no;
    for (const InstalledApp &a : p.m_before.entries) {
        const InstalledState state = compareInstalled(a.version, r.release.version);
        if ((state == InstalledState::NewerThanOffered || state == InstalledState::UnknownVersion) && !r.personAskedForOlder)
            return Refused{Refusal::Older, a.version};
    }

    // 4. a private folder with a copy of the download
    QString error;
    auto folder = system.makeRunFolder(&error);
    if (!folder) return Refused{Refusal::FolderFailed, error};
    p.m_folder = std::move(*folder);
    const QString copy = p.m_folder.setup + QStringLiteral("/installer.exe");
    if (!system.copyIn(r.downloadedFile, copy, r.installer.size, &error)) return Refused{Refusal::FolderFailed, error};

    // 5. check the copy, and hold it from here on
    p.m_file = VerifiedFile::open(copy, &error);
    if (!p.m_file) return Refused{Refusal::FolderFailed, error};
    const Verdict verdict = verify(*p.m_file, r.installer, r.release, r.channel, r.scope);
    if (!verdict.ok) return Refused{Refusal::CheckFailed, verdict.reason};
    if (!system.isDirectlyIn(*p.m_file, p.m_folder.setup, &p.m_program)) return Refused{Refusal::FolderFailed, QStringLiteral("the copy isn't where it should be")};
    // The file itself must say which app and version it is, exactly. The publisher promises both; a tampered feed doesn't.
    const System::Product product = system.product(p.m_program);
    if (product.name.isEmpty() || product.name != r.name) return Refused{Refusal::WrongApp, product.name};
    if (product.version != r.release.version) return Refused{Refusal::WrongVersion, product.version};
    return p;
}

struct Runner {
    static std::variant<Outcome, Refused> run(System &system, PreparedInstall p, const std::function<void()> &stillRunning)
    {
        // the person may have taken a while to say yes: look again
        if (auto no = refusedForElevation(system)) return *no;
        const Inventory now = system.installed(p.m_app);
        if (auto no = refusedForState(system, now)) return *no;
        if (now.entries != p.m_before.entries) return Refused{Refusal::Changed, {}};

        // 7. start it paused, make sure it is our file, write the record, let it go
        auto started = system.startPaused(p.m_program, p.m_arguments, p.m_folder.temp);
        if (!started.process) return Refused{started.needsElevation ? Refusal::NeedsElevation : Refusal::NotStarted, started.error};
        system.reached(System::Point::Started);
        InstallerProcess &process = *started.process;
        if (!process.runsFile(*p.m_file)) return Refused{Refusal::NotStarted, QStringLiteral("Windows started another file")};
        Record record;
        record.version = p.m_version;
        record.folder = p.m_folder.name;
        record.before = p.m_before;
        record.processId = process.id();
        record.processStart = process.startTime();
        if (!system.saveRecord(p.m_app, record.toBytes())) return Refused{Refusal::NotStarted, QStringLiteral("can't write the install record")};
        system.reached(System::Point::Recorded);
        if (!process.letGo()) {
            system.removeRecord(p.m_app);
            return Refused{Refusal::NotStarted, QStringLiteral("it couldn't be started after the checks")};
        }
        system.reached(System::Point::LetGo);

        // 8. wait, holding the file
        if (!waitFor(system, process, stillRunning)) {
            // it may still run: leave its folder and the record for recover()
            p.m_system = nullptr;
            return Outcome{Result::CantCheck, p.m_app, p.m_version, std::nullopt};
        }
        system.reached(System::Point::Ended);

        // 9. the result, then clean up: the record last, so that a crash here only repeats this step
        const Outcome outcome{judge(p.m_before, system.installed(p.m_app), p.m_version, process.exitCode()), p.m_app, p.m_version, process.exitCode()};
        system.reached(System::Point::Judged);
        const QString app = p.m_app;
        {
            const PreparedInstall done = std::move(p);   // deletes the folder; the lock goes with it
        }
        system.removeRecord(app);
        return outcome;
    }
};

std::variant<Outcome, Refused> run(System &system, PreparedInstall &&install, const std::function<void()> &stillRunning)
{
    return Runner::run(system, std::move(install), stillRunning);
}

std::vector<Outcome> recover(System &system, const std::function<void(const QString &)> &stillRunning)
{
    std::vector<Outcome> outcomes;
    // it deletes files in folders the user's programs can change, so never as administrator
    if (system.elevation() != Elevation::Normal) return outcomes;

    QSet<QString> keep;                                    // folders of installs we can't sort out now
    const auto records = system.records();
    for (auto it = records.begin(); it != records.end(); ++it) {
        const QString &app = it.key();
        const auto record = Record::fromBytes(it.value());
        const auto lock = system.lockApp(app);
        if (!lock) {                                       // another manager is at it
            if (record) keep << record->folder;
            continue;
        }
        if (!record) {                                     // unreadable: nothing to compare with
            outcomes.push_back({Result::CantCheck, app, {}, std::nullopt});
            system.removeRecord(app);
            continue;
        }
        std::optional<quint32> exitCode;
        if (const auto process = system.findProcess(record->processId, record->processStart)) {
            if (!waitFor(system, *process, [&] { if (stillRunning) stillRunning(app); })) { keep << record->folder; continue; }
            exitCode = process->exitCode();
        }
        outcomes.push_back({judge(record->before, system.installed(app), record->version, exitCode), app, record->version, exitCode});
        system.removeRunFolder(record->folder);
        system.removeRecord(app);
    }
    for (const QString &name : system.runFolders())
        if (!keep.contains(name)) system.removeRunFolder(name);   // leftovers; one in use refuses by itself
    return outcomes;
}

} // namespace icesuite
