#include "runner.h"
#include "version.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

namespace icesuite {

PreparedInstall::PreparedInstall(PreparedInstall &&o) noexcept
    : m_system(o.m_system), m_app(std::move(o.m_app)), m_version(std::move(o.m_version)), m_program(std::move(o.m_program)),
      m_arguments(std::move(o.m_arguments)), m_before(std::move(o.m_before)), m_personSaysClosed(o.m_personSaysClosed), m_lock(std::move(o.m_lock)),
      m_folder(std::move(o.m_folder)), m_file(std::move(o.m_file))
{
    o.m_system = nullptr;
}

void PreparedInstall::removeFolder()
{
    m_file.reset();
    m_folder.inUse.reset();
    if (m_system && !m_folder.name.isEmpty()) m_system->removeRunFolder(m_folder.name);
    m_folder.name.clear();
}

PreparedInstall::~PreparedInstall() { removeFolder(); }   // m_lock goes after this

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
std::optional<Refused> refusedForState(const System &system, const Inventory &now, bool personSaysClosed)
{
    if (!now.isKnown()) return Refused{Refusal::CantReadInstalled, now.error};
    for (const InstalledApp &a : now.entries)
        if (a.scope == Scope::Machine) return Refused{Refusal::InstalledForAll, a.version};
    for (const InstalledApp &a : now.entries) {
        const OpenPrograms open = system.openPrograms(a.location);
        if (!open.names.isEmpty()) return Refused{Refusal::AppIsOpen, open.names.join(QStringLiteral(", "))};
        if (!open.known && !personSaysClosed) return Refused{Refusal::CantTellIfOpen, {}};
    }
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

    static constexpr int kFormat = 1;
    // Written by a newer manager: not ours to judge, and not damaged either. Its folder isn't ours to delete, if it names one.
    static bool isNewer(const QByteArray &bytes, QString *folder)
    {
        const QJsonObject o = QJsonDocument::fromJson(bytes).object();
        if (o.value(u"format").toInt() <= kFormat) return false;
        *folder = o.value(u"folder").toString();
        return true;
    }

    QByteArray toBytes() const
    {
        QJsonArray entries;
        for (const InstalledApp &a : before.entries) entries << toJson(a);
        return QJsonDocument(QJsonObject{{QStringLiteral("format"), kFormat}, {QStringLiteral("version"), version},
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
        if (o.value(u"format").toInt() != kFormat || !isValidVersion(r.version) || !isRunFolderName(r.folder) || !o.value(u"before").isArray()) return std::nullopt;
        for (const QJsonValue &v : o.value(u"before").toArray()) r.before.entries << fromJson(v.toObject());
        r.processId = quint32(o.value(u"processId").toInteger());
        r.processStart = o.value(u"processStart").toString().toULongLong();
        return r;
    }
};

// Watches one install until it is over: when nothing runs from its private folder any more. Inno Setup does the work in a
// second program there, which goes on if someone ends the first.
class Watch
{
public:
    Watch(InstallerProcess *process, const QString &folder) : m_process(process), m_folder(folder) {}

    enum class State { Running, Over, CantTell };
    State look(const System &system, int waitMs)
    {
        if (m_process) {
            switch (m_process->wait(waitMs)) {
            case InstallerProcess::Wait::StillRunning: return State::Running;
            case InstallerProcess::Wait::Failed: return State::CantTell;
            case InstallerProcess::Wait::Ended: break;
            }
            m_exitCode = m_process->exitCode();
            m_process = nullptr;
        }
        OpenPrograms open = system.openPrograms(m_folder);
        if (!open.none() && m_exitCode) {                  // one that just ended may be listed for a moment longer
            system.pause(kSecondLookMs);
            open = system.openPrograms(m_folder);
        }
        if (open.none()) return State::Over;
        // Normally the first program waits for the second. Anything still here outlived it, so its answer says nothing.
        m_exitCode.reset();
        if (!open.names.isEmpty()) { m_unknown = 0; return State::Running; }
        return ++m_unknown < kUnknownLooks ? State::Running : State::CantTell;
    }
    bool waitsForProcess() const { return m_process != nullptr; }
    std::optional<quint32> exitCode() const { return m_exitCode; }        // once over

private:
    static constexpr int kUnknownLooks = 10, kSecondLookMs = 100;
    InstallerProcess *m_process;
    QString m_folder;
    std::optional<quint32> m_exitCode;
    int m_unknown = 0;
};
constexpr int kLookEveryMs = 500;

struct End {
    bool over = false;                       // false: it can't be told, so nothing of it may be touched
    std::optional<quint32> exitCode;         // only when the program we started did all of the work
};

// Waits as long as it takes, unless the window closes.
End waitUntilOver(const System &system, InstallerProcess &process, const QString &folder, const std::function<void()> &stillRunning)
{
    Watch watch(&process, folder);
    bool told = false;
    for (qint64 waited = 0; !system.stopped(); waited += kLookEveryMs) {
        const bool onProcess = watch.waitsForProcess();
        switch (watch.look(system, kLookEveryMs)) {
        case Watch::State::Over: return {true, watch.exitCode()};
        case Watch::State::CantTell: return {};
        case Watch::State::Running: break;
        }
        if (!told && waited + kLookEveryMs >= system.patienceMs()) {
            told = true;
            if (stillRunning) stillRunning();
        }
        if (!onProcess || !watch.waitsForProcess()) system.pause(kLookEveryMs);
    }
    return {};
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
    // without its exit code nobody knows whether it got to its end: the entry is written before the last of the work
    if (!exitCode) return there ? Result::SeemsInstalled : Result::Interrupted;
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
    if (system.readRecord(r.app).state != StoredRecord::Missing) return Refused{Refusal::Unfinished, {}};

    // 3. what is there now
    p.m_before = system.installed(r.app);
    p.m_personSaysClosed = r.personSaysClosed;
    if (auto no = refusedForState(system, p.m_before, r.personSaysClosed)) return *no;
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
    const QString copy = p.m_folder.installer;
    if (!system.copyIn(r.downloadedFile, copy, r.installer.size, &error)) return Refused{Refusal::FolderFailed, error};

    // 5. check the copy, and hold it from here on
    p.m_file = VerifiedFile::open(copy, &error);
    if (!p.m_file) return Refused{Refusal::FolderFailed, error};
    const Verdict verdict = verify(*p.m_file, r.installer, r.release, r.channel, r.scope);
    if (!verdict.ok) return Refused{Refusal::CheckFailed, verdict.reason};
    if (!system.isDirectlyIn(*p.m_file, p.m_folder.setup, &p.m_program)) return Refused{Refusal::FolderFailed, QStringLiteral("the copy isn't where it should be")};
    // The file itself must say which app and version it is, exactly. This catches mistakes in publishing. It is no protection
    // against a tampered feed, which can name another app and offer that app's installer; only signed feeds are.
    const System::Product product = system.product(p.m_program);
    if (product.name.isEmpty() || product.name != r.name) return Refused{Refusal::WrongApp, product.name};
    if (product.version != r.release.version) return Refused{Refusal::WrongVersion, product.version};
    return p;
}

struct Runner {
    static std::variant<Outcome, Refused> run(System &system, PreparedInstall p, const std::function<void()> &stillRunning)
    {
        if (system.stopped()) return Refused{Refusal::Closing, {}};
        // the person may have taken a while to say yes: look again
        if (auto no = refusedForElevation(system)) return *no;
        const Inventory now = system.installed(p.m_app);
        if (auto no = refusedForState(system, now, p.m_personSaysClosed)) return *no;
        if (now.entries != p.m_before.entries) return Refused{Refusal::Changed, {}};

        if (system.stopped()) return Refused{Refusal::Closing, {}};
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
        if (system.stopped()) {                            // the last chance: it hasn't run yet, and ends with `started`
            system.removeRecord(p.m_app);
            return Refused{Refusal::Closing, {}};
        }
        if (!process.letGo()) {
            system.removeRecord(p.m_app);
            return Refused{Refusal::NotStarted, QStringLiteral("it couldn't be started after the checks")};
        }
        system.reached(System::Point::LetGo);

        // 8. wait, holding the file
        const End end = waitUntilOver(system, process, system.runFolderPath(p.m_folder.name), stillRunning);
        if (!end.over) {
            // it may still run: leave its folder and the record for recover()
            p.m_folder.name.clear();
            return Outcome{Result::CantCheck, p.m_app, p.m_version, std::nullopt};
        }
        system.reached(System::Point::Ended);

        // 9. the result, then clean up: the record last, so that a crash here only repeats this step
        // while the app is still locked, or the record could be the next install's
        const Outcome outcome{judge(p.m_before, system.installed(p.m_app), p.m_version, end.exitCode), p.m_app, p.m_version, end.exitCode};
        system.reached(System::Point::Judged);
        p.removeFolder();
        system.removeRecord(p.m_app);
        return outcome;
    }
};

std::variant<Outcome, Refused> run(System &system, PreparedInstall &&install, const std::function<void()> &stillRunning)
{
    return Runner::run(system, std::move(install), stillRunning);
}

Recovery recover(System &system, const RecoveryNews &news)
{
    Recovery all;
    // it deletes files in folders the user's programs can change, so never as administrator
    if (system.elevation() != Elevation::Normal) return all;

    // Both only once the app is unlocked and cleaned up: whoever hears it may start a repair at once.
    const auto settle = [&](const Outcome &o) {
        all.outcomes.push_back(o);
        if (news.settled) news.settled(o);
    };
    const auto giveUp = [&](const QString &app, Unresolved::Why why) {
        all.unresolved.push_back({app, why});
        if (news.unresolved) news.unresolved(all.unresolved.back());
    };
    struct Pending {
        QString app;
        Record record;
        std::unique_ptr<Hold> lock;
        std::unique_ptr<InstallerProcess> process;
        std::unique_ptr<Watch> watch;
        bool told = false;
    };
    std::vector<Pending> pending;
    QSet<QString> owned;                                   // folders that a record speaks for
    bool allNamed = true;                                  // false: a newer manager's record speaks for one we can't tell
    std::vector<std::pair<QString, std::unique_ptr<Hold>>> damaged;
    std::vector<Unresolved> stuck;
    for (const QString &app : system.recordedApps()) {
        auto lock = system.lockApp(app);
        // read it only now: until we had the lock, another manager could still finish with it
        const StoredRecord stored = system.readRecord(app);
        const auto record = stored.state == StoredRecord::Read ? Record::fromBytes(stored.bytes) : std::nullopt;
        if (record) owned << record->folder;
        QString newerFolder;
        const bool newer = Record::isNewer(stored.bytes, &newerFolder);
        if (newer) {
            owned << newerFolder;
            allNamed &= isRunFolderName(newerFolder);
        }
        if (!lock || stored.state == StoredRecord::Missing) continue;    // another manager is at it, or was
        if (stored.state == StoredRecord::Unreadable) { stuck.push_back({app, Unresolved::RecordClosed}); continue; }
        if (newer) { stuck.push_back({app, Unresolved::NewerManager}); continue; }
        if (!record) { damaged.emplace_back(app, std::move(lock)); continue; }
        Pending p{app, *record, std::move(lock), nullptr, nullptr};
        const QString folder = system.runFolderPath(record->folder);
        p.process = system.findProcess(record->processId, record->processStart, folder);
        p.watch = std::make_unique<Watch>(p.process.get(), folder);
        pending.push_back(std::move(p));
    }
    for (const Unresolved &u : stuck) giveUp(u.app, u.why);

    const auto lookAtAll = [&] {
        for (size_t i = 0; i < pending.size();) {
            const Watch::State state = pending[i].watch->look(system, 0);
            if (state == Watch::State::Running) { ++i; continue; }
            std::optional<Outcome> outcome;
            const QString app = pending[i].app;
            {
                const Pending p = std::move(pending[i]);
                pending.erase(pending.begin() + std::ptrdiff_t(i));
                if (state == Watch::State::Over) {
                    const auto exitCode = p.watch->exitCode();
                    outcome = Outcome{judge(p.record.before, system.installed(app), p.record.version, exitCode), app, p.record.version, exitCode};
                    system.removeRunFolder(p.record.folder);
                    system.removeRecord(app);              // before its lock goes, with p
                    owned.remove(p.record.folder);
                }
            }
            if (outcome) settle(*outcome);
            else giveUp(app, Unresolved::MayStillRun);
        }
    };
    lookAtAll();                                           // the finished ones, before waiting for anything

    // A damaged record doesn't say which folder is its own. While something runs in one that nobody else speaks for, that may
    // be its installer, and the record stays.
    bool quiet = true;
    for (const QString &name : system.runFolders())
        if (!owned.contains(name) && !system.openPrograms(system.runFolderPath(name)).none()) quiet = false;
    if (quiet)
        for (const auto &[app, lock] : damaged) system.removeRecord(app);
    if (allNamed)
        for (const QString &name : system.runFolders())
            if (!owned.contains(name)) system.removeRunFolder(name);     // leftovers; one in use refuses by itself
    for (auto &[app, lock] : damaged) {
        lock.reset();
        if (quiet) settle({Result::CantCheck, app, {}, std::nullopt});
        else giveUp(app, Unresolved::MayStillRun);
    }

    for (qint64 waited = 0; !pending.empty() && !system.stopped(); waited += kLookEveryMs) {
        system.pause(kLookEveryMs);
        lookAtAll();
        if (waited + kLookEveryMs < system.patienceMs()) continue;
        for (Pending &p : pending)
            if (!p.told) { p.told = true; if (news.stillRunning) news.stillRunning(p.app); }
    }
    return all;
}

} // namespace icesuite
