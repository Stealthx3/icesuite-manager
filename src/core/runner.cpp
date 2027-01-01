#include "removal.h"
#include "version.h"

#include <QSet>

#include <algorithm>

namespace icesuite {

PreparedInstall::PreparedInstall(PreparedInstall &&o) noexcept
    : m_system(o.m_system), m_app(std::move(o.m_app)), m_version(std::move(o.m_version)), m_program(std::move(o.m_program)),
      m_arguments(std::move(o.m_arguments)), m_before(std::move(o.m_before)), m_personSaysClosed(o.m_personSaysClosed),
      m_unfinishedRemoval(std::move(o.m_unfinishedRemoval)), m_answeredRemoval(std::move(o.m_answeredRemoval)), m_oldFolder(std::move(o.m_oldFolder)), m_lock(std::move(o.m_lock)),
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

std::optional<Refused> refusedIfOpen(const System &system, const QString &folder, bool personSaysClosed)
{
    const OpenPrograms open = system.openPrograms(folder);
    if (!open.names.isEmpty()) return Refused{Refusal::AppIsOpen, open.names.join(QStringLiteral(", "))};
    if (!open.known && !personSaysClosed) return Refused{Refusal::CantTellIfOpen, {}};
    return std::nullopt;
}

namespace {

// Step 3: nothing for all users, everything readable, and the app closed.
std::optional<Refused> refusedForState(const System &system, const Inventory &now, bool personSaysClosed)
{
    if (!now.isKnown()) return Refused{Refusal::CantReadInstalled, now.error};
    for (const InstalledApp &a : now.entries)
        if (a.scope == Scope::Machine) return Refused{Refusal::InstalledForAll, a.version};
    for (const InstalledApp &a : now.entries)
        if (auto no = refusedIfOpen(system, a.location, personSaysClosed)) return no;
    return std::nullopt;
}

// The app of an unfinished removal has no entry, but may still run from its old folder.
std::optional<Refused> refusedForRepair(const System &system, const QByteArray &unfinishedRemoval, bool personSaysClosed)
{
    const auto removal = Record::fromBytes(unfinishedRemoval);
    return removal ? refusedIfOpen(system, folderOf(removal->uninstaller), personSaysClosed) : std::nullopt;
}

// Whether a restart would delete or replace something in the app's folder. False for changes that an earlier restart left
// alone, and when the list can't be read: this must never block for good.
bool restartChanges(System &system, const QString &app, const QString &folder)
{
    const auto planned = system.plannedChanges();
    const QStringList here = planned && !folder.isEmpty() ? inFolder(*planned, folder) : QStringList();
    return !here.isEmpty() && !system.outlivedARestart(app, here);
}

bool isThere(Result r) { return r == Result::Installed || r == Result::InstalledRestartNeeded || r == Result::SeemsInstalled; }

// The result of an install that is over, then the clean-up. While the app is locked.
Outcome judged(System &system, const QString &app, const Record &record, std::optional<quint32> exitCode)
{
    const Inventory after = system.installed(app);
    Outcome o{judge(record.before, after, record.version, exitCode), app, record.version, exitCode};
    const auto removal = Record::fromBytes(record.unfinishedRemoval);
    o.removalWaits = removal.has_value();
    if (isThere(o.result)) {
        for (const InstalledApp &a : after.entries) o.restart |= restartChanges(system, app, a.location);
        if (removal) o.oldFolder = oldFolderOf(*removal, after, system.remains(removal->uninstaller));
    }
    return o;
}
// The record goes last, so that a crash before only repeats the judging. A removal that this install repaired is there again. If
// that can't be written, this record stays with the removal inside, and the next start tries again.
// `ran`: our installer was let go, so an app that is there again may be our doing, whatever the result was.
void dropRecord(System &system, const QString &app, const Record &record, bool ran)
{
    auto removal = Record::fromBytes(record.unfinishedRemoval);
    if (!removal) { system.removeRecord(app); return; }
    removal->repaired |= ran;
    system.saveRecord(app, removal->toBytes());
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
    // An installer that fails takes its new entry back. So most likely only its first program was ended. In a repair, the entry
    // for this version was there before and says nothing.
    const bool hadIt = std::any_of(before.entries.begin(), before.entries.end(),
                                   [&](const InstalledApp &a) { return a.scope == Scope::User && a.version == version; });
    return there && !hadIt ? Result::SeemsInstalled : Result::Failed;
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
    std::optional<Record> unfinished;                      // a removal that stopped halfway
    const auto waits = [&](Refused no) { return besideRemoval(system, std::move(no), unfinished); };
    const StoredRecord stored = system.readRecord(r.app);
    if (stored.state != StoredRecord::Missing) {
        const auto record = stored.state == StoredRecord::Read ? Record::fromBytes(stored.bytes) : std::nullopt;
        if (!record || !record->unfinished) return Refused{Refusal::Unfinished, {}};
        unfinished = record;
    }

    // 3. what is there now
    p.m_before = system.installed(r.app);
    p.m_personSaysClosed = r.personSaysClosed;
    if (unfinished && !r.personWantsRepair) {
        if (!p.m_before.isKnown()) return waits({Refusal::CantReadInstalled, p.m_before.error});
        for (const InstalledApp &a : p.m_before.entries)   // another install, and no answer: this user's old files stay known
            if (a.scope == Scope::Machine) return waits({Refusal::InstalledForAll, a.version});
        // installed again by hand: that is an answer, and the removal is forgotten, but only once nothing below refuses
        if (judgeRemoval(unfinished->before, p.m_before, {}) != Result::InstalledAgain) return waits({Refusal::RemovalUnfinished, {}});
        if (unfinished->repaired) {
            Refused no{Refusal::AppIsBack, {}, true};     // here only an old folder that isn't the app's own now matters
            no.oldFolder = oldFolderOf(*unfinished, p.m_before, system.remains(unfinished->uninstaller));
            return no;
        }
        p.m_oldFolder = oldFolderOf(*unfinished, p.m_before, system.remains(unfinished->uninstaller));
        p.m_answeredRemoval = stored.bytes;                // the record itself stays until run() replaces it
        unfinished.reset();
    }
    if (unfinished) p.m_unfinishedRemoval = unfinished->toBytes();
    if (auto no = refusedForState(system, p.m_before, r.personSaysClosed)) return waits(*no);
    if (auto no = refusedForRepair(system, p.m_unfinishedRemoval, r.personSaysClosed)) return waits(*no);
    for (const InstalledApp &a : p.m_before.entries) {
        const InstalledState state = compareInstalled(a.version, r.release.version);
        if ((state == InstalledState::NewerThanOffered || state == InstalledState::UnknownVersion) && !r.personAskedForOlder)
            return waits({Refusal::Older, a.version});
    }

    const QString folderNow = p.m_before.entries.isEmpty() ? system.standardFolder(r.name) : p.m_before.entries.first().location;
    if (!r.personGoesOn && restartChanges(system, r.app, folderNow)) return waits({Refusal::RestartFirst, {}});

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
    if (!verdict.ok) return Refused{whyRefused(verdict), verdict.reason};
    if (!system.isDirectlyIn(*p.m_file, p.m_folder.setup, &p.m_program)) return Refused{Refusal::FolderFailed, QStringLiteral("the copy isn't where it should be")};
    // The file itself must say which app and version it is, exactly. This catches mistakes in publishing. It is no protection
    // against a tampered feed, which can name another app and offer that app's installer; only signed feeds are.
    const System::Product product = system.product(p.m_program);
    if (product.name.isEmpty() || product.name != r.name) return Refused{Refusal::WrongApp, product.name};
    if (product.version != r.release.version) return Refused{Refusal::WrongVersion, product.version};
    return p;
}

Refusal whyRefused(const Verdict &verdict)
{
    switch (verdict.chain) {
    case ChainState::Withdrawn: return Refusal::SignatureWithdrawn;
    case ChainState::NoAnswer: return Refusal::CheckNotCompleted;
    default: return Refusal::CheckFailed;
    }
}

struct Runner {
    static std::variant<Outcome, Refused> run(System &system, PreparedInstall p, const std::function<void()> &stillRunning)
    {
        if (system.stopped()) return Refused{Refusal::Closing, {}};
        // the person may have taken a while to say yes: look again
        if (auto no = refusedForElevation(system)) return *no;
        const Inventory now = system.installed(p.m_app);
        const auto repaired = Record::fromBytes(p.m_unfinishedRemoval);
        if (auto no = refusedForState(system, now, p.m_personSaysClosed)) return besideRemoval(system, *no, repaired);
        if (auto no = refusedForRepair(system, p.m_unfinishedRemoval, p.m_personSaysClosed)) return besideRemoval(system, *no, repaired);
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
        record.unfinishedRemoval = p.m_unfinishedRemoval;
        if (!system.saveRecord(p.m_app, record.toBytes())) return Refused{Refusal::NotStarted, QStringLiteral("can't write the install record")};
        // Nothing was started after all: what was on record before is there again.
        const auto takeBack = [&] {
            if (p.m_answeredRemoval.isEmpty()) dropRecord(system, p.m_app, record, false);
            else system.saveRecord(p.m_app, p.m_answeredRemoval);
        };
        system.reached(System::Point::Recorded);
        if (system.stopped()) {                            // the last chance: it hasn't run yet, and ends with `started`
            takeBack();
            return Refused{Refusal::Closing, {}};
        }
        if (!process.letGo()) {
            takeBack();
            return Refused{Refusal::NotStarted, QStringLiteral("it couldn't be started after the checks")};
        }
        system.reached(System::Point::LetGo);

        // 8. wait, holding the file
        const QString folder = system.runFolderPath(p.m_folder.name);
        const End end = waitUntilOver(system, process, Watch(&process, [&] { return system.openPrograms(folder); }), stillRunning);
        if (!end.over) {
            // it may still run: leave its folder and the record for recover()
            p.m_folder.name.clear();
            return Outcome{Result::CantCheck, p.m_app, p.m_version, std::nullopt};
        }
        system.reached(System::Point::Ended);

        // 9. the result, then clean up: the record last, so that a crash here only repeats this step
        // while the app is still locked, or the record could be the next install's
        Outcome outcome = judged(system, p.m_app, record, end.exitCode);
        if (isThere(outcome.result) && outcome.oldFolder.isEmpty()) outcome.oldFolder = p.m_oldFolder;
        system.reached(System::Point::Judged);
        p.removeFolder();
        dropRecord(system, p.m_app, record, true);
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
    bool allNamed = true;                                  // false: a record speaks for one we can't tell
    std::vector<std::pair<QString, std::unique_ptr<Hold>>> damaged;
    std::vector<Unresolved> stuck;
    QStringList skipped;
    for (const QString &app : system.recordedApps()) {
        auto lock = system.lockApp(app);
        // Another manager is at it. Its record isn't even opened, because that could keep it from being replaced. So nobody knows
        // which folder is its own, and no leftovers are deleted this time.
        if (!lock) { allNamed = false; skipped << app; continue; }
        const StoredRecord stored = system.readRecord(app);
        const auto record = stored.state == StoredRecord::Read ? Record::fromBytes(stored.bytes) : std::nullopt;
        if (record && !record->folder.isEmpty()) owned << record->folder;
        QString newerFolder;
        const bool newer = Record::isNewer(stored.bytes, &newerFolder);
        if (newer) {
            owned << newerFolder;
            allNamed &= isRunFolderName(newerFolder);
        }
        if (stored.state == StoredRecord::Missing) continue;              // another manager finished with it just now
        if (stored.state == StoredRecord::Unreadable) { stuck.push_back({app, Unresolved::RecordClosed}); continue; }
        if (newer) { stuck.push_back({app, Unresolved::NewerManager}); continue; }
        if (!record) { damaged.emplace_back(app, std::move(lock)); continue; }
        Pending p{app, *record, std::move(lock), nullptr, nullptr};
        const QString folder = system.runFolderPath(record->folder);
        if (record->kind == Record::Kind::Removal) {
            if (!record->folder.isEmpty()) p.process = system.findProcess(record->processId, record->processStart, folderOf(record->uninstaller));
            p.watch = std::make_unique<Watch>(watchRemoval(system, p.process.get(), app, *record));
        } else {
            p.process = system.findProcess(record->processId, record->processStart, folder);
            p.watch = std::make_unique<Watch>(p.process.get(), [&system, folder] { return system.openPrograms(folder); });
        }
        pending.push_back(std::move(p));
    }
    for (const Unresolved &u : stuck) giveUp(u.app, u.why);

    const auto lookAtAll = [&] {
        for (size_t i = 0; i < pending.size();) {
            const Watch::State state = pending[i].watch->look(system, 0);
            if (state == Watch::State::Running) { ++i; continue; }
            if (state == Watch::State::Over && endsWithTheSession(system)) return;      // all that is pending stays on record
            std::optional<Outcome> outcome;
            const QString app = pending[i].app;
            {
                const Pending p = std::move(pending[i]);
                pending.erase(pending.begin() + std::ptrdiff_t(i));
                if (state == Watch::State::Over) {
                    const auto exitCode = p.watch->exitCode();
                    if (p.record.kind == Record::Kind::Removal) {
                        outcome = settleRemoval(system, app, p.record, exitCode);
                    } else {
                        outcome = judged(system, app, p.record, exitCode);
                        system.removeRunFolder(p.record.folder);
                        dropRecord(system, app, p.record, true);   // before its lock goes, with p
                    }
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

    if (news.looked) {
        QStringList waitedFor;
        for (const Pending &p : pending) waitedFor << p.app;
        news.looked(skipped, waitedFor);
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
