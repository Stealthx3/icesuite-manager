#include "removal.h"
#include "pe.h"
#include "version.h"

#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

#include <algorithm>

namespace icesuite {

namespace {

const QString kThisManager = QStringLiteral("icesuite-manager");

// Everything that must hold right before the start. The two files are held for as long as this lives.
struct Checked {
    Inventory before;
    QString uninstaller, version;
    bool finishes = false;
    Inventory beforeTheFirstTry;                 // finishing only
    QByteArray earlier;                          // the record of a removal that stopped halfway, if there is one
    std::unique_ptr<VerifiedFile> exe, dat;
};

// An uninstaller that was signed keeps its texts in a .msg file beside it, and can't run without them.
bool missesItsTexts(const QString &program, bool *readable)
{
    QFile f(program);
    if (!(*readable = f.open(QIODevice::ReadOnly))) return false;
    const PeSignature s = inspectPe([&f](qint64 at, void *out, qint64 n) { return f.seek(at) && f.read(static_cast<char *>(out), n) == n; }, f.size());
    *readable = s == PeSignature::Unsigned || s == PeSignature::Signed;
    return s == PeSignature::Signed && QFileInfo(program.chopped(4) + QStringLiteral(".msg")).size() <= 0;
}

std::variant<Checked, Refused> checkAll(System &system, const QString &app, bool personSaysClosed, const std::optional<Inventory> &askedAbout, std::optional<Record> &unfinished)
{
    if (auto no = refusedForElevation(system)) return *no;
    Checked c;
    const StoredRecord stored = system.readRecord(app);
    if (stored.state != StoredRecord::Missing) {
        unfinished = stored.state == StoredRecord::Read ? Record::fromBytes(stored.bytes) : std::nullopt;
        if (!unfinished || !unfinished->unfinished) { unfinished.reset(); return Refused{Refusal::Unfinished, {}}; }
        c.earlier = stored.bytes;
    }

    c.before = system.installed(app);
    if (!c.before.isKnown()) return Refused{Refusal::CantReadInstalled, c.before.error};
    for (const InstalledApp &a : c.before.entries)
        if (a.scope == Scope::Machine) return Refused{Refusal::InstalledForAll, a.version};
    if (c.before.entries.size() > 1) return Refused{Refusal::Changed, {}};       // it changed while we read it
    if (c.before.entries.isEmpty() && !unfinished) return Refused{Refusal::NotInstalled, {}};
    if (askedAbout && askedAbout->entries != c.before.entries) return Refused{Refusal::Changed, {}};         // the yes was for something else

    QString named;
    QString location;
    if (c.before.entries.isEmpty()) {                     // no entry to go by: what we wrote down, with the same checks
        c.finishes = true;
        c.beforeTheFirstTry = unfinished->before;
        c.version = unfinished->version;
        named = unfinished->uninstaller;
        location = QFileInfo(named).path();
    } else {
        const InstalledApp &a = c.before.entries.first();
        c.version = a.version;
        static const QRegularExpression quoted(QStringLiteral("\\A\"([^\"]+)\"\\z"));
        named = quoted.match(a.uninstallCommand).captured(1);
        location = a.location;
        if (!isUninstallerPath(named)) return Refused{Refusal::StrangeUninstaller, {}};
    }
    if (location.isEmpty()) return Refused{Refusal::FolderNotAllowed, QStringLiteral("the entry names no folder")};

    const Remains there = system.remains(named);
    if (!there.known) return Refused{Refusal::FolderNotAllowed, QStringLiteral("the app's folder can't be read")};
    if (!there.exe || !there.dat) return Refused{Refusal::UninstallerMissing, {}};
    QString error, realDat;
    c.exe = VerifiedFile::open(named, &error);
    c.dat = VerifiedFile::open(named.chopped(4) + QStringLiteral(".dat"), &error);
    if (!c.exe || !c.dat) return Refused{Refusal::UninstallerBusy, error};
    // By their real paths. A link, as the folder or as one of the files, leads somewhere else or to another name.
    const QString name = QFileInfo(named).fileName();
    if (!system.isDirectlyIn(*c.exe, location, &c.uninstaller) || !system.isDirectlyIn(*c.dat, location, &realDat)
        || !isUninstallerPath(c.uninstaller) || QFileInfo(c.uninstaller).fileName().compare(name, Qt::CaseInsensitive) != 0
        || realDat.compare(c.uninstaller.chopped(4) + QStringLiteral(".dat"), Qt::CaseInsensitive) != 0)
        return Refused{Refusal::FolderNotAllowed, QStringLiteral("the uninstaller isn't directly in the app's folder, or there is a link")};
    if (const QString why = system.folderNotAllowed(folderOf(c.uninstaller), app); !why.isEmpty()) return Refused{Refusal::FolderNotAllowed, why};
    bool readable = false;
    if (missesItsTexts(c.uninstaller, &readable) || !readable) return Refused{Refusal::UninstallerMissing, {}};

    if (auto no = refusedIfOpen(system, folderOf(c.uninstaller), personSaysClosed)) return *no;
    return c;
}

std::variant<Checked, Refused> check(System &system, const QString &app, bool personSaysClosed, const std::optional<Inventory> &askedAbout)
{
    std::optional<Record> unfinished;
    auto checked = checkAll(system, app, personSaysClosed, askedAbout, unfinished);
    if (auto *no = std::get_if<Refused>(&checked)) return besideRemoval(system, *no, unfinished);
    return checked;
}

// Whether this user has an entry. One for everyone is another install, which doesn't touch this user's files.
bool listedForUser(const Inventory &now)
{
    return std::any_of(now.entries.begin(), now.entries.end(), [](const InstalledApp &a) { return a.scope == Scope::User; });
}

// Nothing was started after all: an earlier unfinished removal is there again. If that can't be written, the new record stays,
// and recover() comes to the same answer; without any, nobody would know where the files are.
void putBack(System &system, const QString &app, const QByteArray &earlier)
{
    if (earlier.isEmpty()) system.removeRecord(app);
    else system.saveRecord(app, earlier);
}

} // namespace

Result judgeRemoval(const Inventory &before, const Inventory &after, const Remains &left)
{
    if (!after.isKnown() || !before.isKnown()) return Result::CantCheck;
    for (const InstalledApp &a : after.entries)            // needs no disk: the old drive may be gone for good
        if (a.scope == Scope::User && !before.entries.contains(a)) return Result::InstalledAgain;
    if (!left.known) return Result::CantCheck;
    if (listedForUser(after)) return left.exe && left.dat ? Result::NotRemoved : Result::EntryLeft;
    // Inno Setup takes the entry away first, so that it is gone proves nothing yet
    if (left.dat) return Result::RemovalUnfinished;
    return left.folder ? Result::RemovedFilesLeft : Result::Removed;
}

std::variant<PreparedRemoval, Refused> prepareRemoval(System &system, const RemovalRequest &r)
{
    if (auto no = refusedForElevation(system)) return *no;
    if (r.app == kThisManager) return Refused{Refusal::ThisManager, {}};
    if (uninstallKeyFor(r.app).isEmpty()) return Refused{Refusal::NotInstalled, {}};
    PreparedRemoval p;
    p.m_app = r.app;
    p.m_personSaysClosed = r.personSaysClosed;
    p.m_lock = system.lockApp(r.app);
    if (!p.m_lock) return Refused{Refusal::Busy, {}};
    auto checked = check(system, r.app, r.personSaysClosed, r.askedAbout);
    if (auto *no = std::get_if<Refused>(&checked)) return *no;
    const Checked &c = std::get<Checked>(checked);
    p.m_before = c.before;
    p.m_uninstaller = c.uninstaller;
    p.m_finishes = c.finishes;
    return p;
}

std::variant<Outcome, Refused> runRemoval(System &system, PreparedRemoval &&removal, const std::function<void()> &stillRunning)
{
    const PreparedRemoval p = std::move(removal);          // and its lock, until the end
    if (!p.m_lock) return Refused{Refusal::Changed, {}};   // used before
    if (system.stopped()) return Refused{Refusal::Closing, {}};
    auto checked = check(system, p.m_app, p.m_personSaysClosed, std::nullopt);
    if (auto *no = std::get_if<Refused>(&checked)) return *no;
    Checked &c = std::get<Checked>(checked);
    if (c.before.entries != p.m_before.entries || c.uninstaller != p.m_uninstaller || c.finishes != p.m_finishes) return Refused{Refusal::Changed, {}};

    QString error;
    auto folder = system.makeRunFolder(&error);
    if (!folder) return Refused{Refusal::FolderFailed, error};
    const auto dropFolder = [&] {
        folder->inUse.reset();
        system.removeRunFolder(folder->name);
    };
    const auto refuse = [&](Refusal why, const QString &detail) -> Refused { dropFolder(); return {why, detail}; };
    if (system.stopped()) return refuse(Refusal::Closing, {});

    auto started = system.startPaused(c.uninstaller, {QStringLiteral("/VERYSILENT"), QStringLiteral("/SUPPRESSMSGBOXES"), QStringLiteral("/NORESTART")}, folder->temp);
    if (!started.process) return refuse(started.needsElevation ? Refusal::NeedsElevation : Refusal::NotStarted, started.error);
    system.reached(System::Point::Started);
    InstallerProcess &process = *started.process;
    // a paused program would hold up the clean-up, so it goes first
    const auto endAndRefuse = [&](Refusal why, const QString &detail) { started.process.reset(); return refuse(why, detail); };
    if (!process.runsFile(*c.exe)) return endAndRefuse(Refusal::NotStarted, QStringLiteral("Windows started another file"));
    Record record;
    record.kind = Record::Kind::Removal;
    record.version = c.version;
    record.folder = folder->name;
    record.before = c.finishes ? c.beforeTheFirstTry : c.before;   // the old entry may come back: it isn't a new one then
    record.uninstaller = c.uninstaller;
    record.processId = process.id();
    record.processStart = process.startTime();
    if (!system.saveRecord(p.m_app, record.toBytes())) return endAndRefuse(Refusal::NotStarted, QStringLiteral("can't write the record"));
    system.reached(System::Point::Recorded);
    if (system.stopped()) {
        putBack(system, p.m_app, c.earlier);
        return endAndRefuse(Refusal::Closing, {});
    }
    c.exe.reset();                                         // it deletes both itself
    c.dat.reset();
    if (!process.letGo()) {
        putBack(system, p.m_app, c.earlier);
        return endAndRefuse(Refusal::NotStarted, QStringLiteral("it couldn't be started after the checks"));
    }
    system.reached(System::Point::LetGo);

    const End end = waitUntilOver(system, process, watchRemoval(system, &process, p.m_app, record), stillRunning);
    if (!end.over) return Outcome{Result::CantCheck, p.m_app, record.version, std::nullopt, Record::Kind::Removal};   // recover() goes on
    system.reached(System::Point::Ended);
    folder->inUse.reset();
    return settleRemoval(system, p.m_app, record, end.exitCode);
}

std::optional<Refused> forgetRemoval(System &system, const QString &app)
{
    if (auto no = refusedForElevation(system)) return no;
    const auto lock = system.lockApp(app);
    if (!lock) return Refused{Refusal::Busy, {}};
    const StoredRecord stored = system.readRecord(app);
    if (stored.state != StoredRecord::Read) return Refused{Refusal::Unfinished, {}};
    const auto record = Record::fromBytes(stored.bytes);
    if (!record || record->kind != Record::Kind::Removal || !record->folder.isEmpty()) return Refused{Refusal::Unfinished, {}};
    system.removeRecord(app);
    return std::nullopt;
}

Watch watchRemoval(System &system, InstallerProcess *process, const QString &app, const Record &record)
{
    const QString runFolder = record.folder.isEmpty() ? QString() : system.runFolderPath(record.folder), uninstaller = record.uninstaller;
    return Watch(process, [&system, runFolder, uninstaller, since = record.processStart] { return system.openUninstallers(uninstaller, runFolder, since); },
                 [&system, app, uninstaller] {
                     const Remains left = system.remains(uninstaller);
                     const Inventory now = system.installed(app);
                     return now.isKnown() && !listedForUser(now) && left.known && !left.exe && !left.dat;
                 });
}

Refused besideRemoval(const System &system, Refused no, const std::optional<Record> &unfinished)
{
    if (!unfinished) return no;
    const Remains left = system.remains(unfinished->uninstaller);
    no.removalWaits = true;
    if (left.folder || !left.known) no.oldFolder = folderOf(unfinished->uninstaller);
    return no;
}

QString oldFolderOf(const Record &removal, const Inventory &now, const Remains &left)
{
    if (left.known && !left.folder) return {};
    const QString old = folderOf(removal.uninstaller);
    for (const InstalledApp &a : now.entries)              // the same folder: each lies in the other
        if (!inFolder({a.location}, old).isEmpty() && !inFolder({old}, a.location).isEmpty()) return {};
    return old;
}

Outcome settleRemoval(System &system, const QString &app, const Record &record, std::optional<quint32> exitCode)
{
    Remains left = system.remains(record.uninstaller);
    for (int i = 0; i < 10 && !left.known; ++i) {          // a file that is just being deleted can't be looked at
        system.pause(100);
        left = system.remains(record.uninstaller);
    }
    // Inno Setup's second program deletes the .exe half a second after everything else. We may not have seen that program.
    Inventory now = system.installed(app);
    for (int i = 0; i < 50 && now.isKnown() && !listedForUser(now) && left.known && left.exe && !left.dat && !system.stopped(); ++i) {
        system.pause(100);
        left = system.remains(record.uninstaller);
        now = system.installed(app);
    }
    Outcome o{judgeRemoval(record.before, now, left), app, record.version, exitCode, Record::Kind::Removal};
    // Installed again by hand, that is an answer. After our own repair this is the second and last question; the record goes,
    // so no answer means that the app stays. It can still be removed through its entry.
    if (o.result == Result::InstalledAgain) {
        o.oldFolder = oldFolderOf(record, now, left);
        if (record.repaired) o.result = Result::KeepOrRemove;
    } else if ((o.result == Result::RemovalUnfinished || o.result == Result::RemovedFilesLeft || o.result == Result::CantCheck)
               && (left.folder || !left.known)) {
        o.oldFolder = folderOf(record.uninstaller);
    }
    o.forEveryone = std::any_of(now.entries.begin(), now.entries.end(), [](const InstalledApp &a) { return a.scope == Scope::Machine; });
    o.removalWaits = o.result == Result::RemovalUnfinished;
    if (o.result == Result::RemovedFilesLeft) {
        const auto planned = system.plannedChanges();
        o.restart = !planned || !inFolder(*planned, folderOf(record.uninstaller)).isEmpty();
    }
    system.reached(System::Point::Judged);

    if (o.removalWaits || o.result == Result::CantCheck) {
        // The record is all that still knows the path. First rewritten, then the folder: a crash in between leaves only a
        // leftover folder. If it can't be written, the old one stays, and the next start comes here again.
        Record kept = record;
        kept.folder.clear();
        kept.processId = 0;
        kept.processStart = 0;
        if (o.removalWaits) kept.unfinished = true;
        if (kept.toBytes() != record.toBytes() && !system.saveRecord(app, kept.toBytes())) return o;
        system.removeRunFolder(record.folder);
    } else {
        system.removeRunFolder(record.folder);
        system.removeRecord(app);
    }
    return o;
}

} // namespace icesuite
