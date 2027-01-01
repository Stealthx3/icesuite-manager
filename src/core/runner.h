#pragma once
// Installs one app for one user (docs/design/RUNNER.md). prepare() checks everything and starts nothing. run() takes only
// what prepare() made, so nothing can be started that wasn't checked, or for another scope than it was checked for.
// recover() looks at the next start for installs and removals that a crash or a power cut interrupted. Removing: removal.h.
//
// All three wait for Windows, the disk or an installer: call them on a worker thread, never on the window's.

#include "record.h"
#include "system.h"

#include <functional>
#include <optional>
#include <variant>
#include <vector>

namespace icesuite {

enum class Refusal {
    AllUsers,            // installs for all users aren't built yet (docs/design/ELEVATED-INSTALL.md)
    StartedElevated,     // close the manager and start it normally
    AlwaysElevated,      // everything runs as administrator here: install by hand
    NotInstallable,      // the feed doesn't say how, or says something it may not
    Busy,                // another install of this app is going on
    Unfinished,          // an earlier install or removal was interrupted: recover() first
    RemovalUnfinished,   // a removal stopped halfway: finish it (removal.h), or repair the app (personWantsRepair)
    AppIsBack,           // we repaired the app of a removal that stopped halfway: remove it or keep it? (KeepOrRemove)
    RestartFirst,        // the next restart deletes or replaces files in the app's folder: ask (personGoesOn)
    CantReadInstalled,   // Windows' list of installed apps couldn't be read
    InstalledForAll,     // it is there for all users already
    AppIsOpen,           // detail: which programs
    CantTellIfOpen,      // Windows couldn't say whether it is open: ask the person (personSaysClosed)
    Older,               // older than what is installed, or that can't be told
    FolderFailed,        // the private folder, or the copy into it
    CheckFailed,         // detail: why the file was refused
    SignatureWithdrawn,  // the signer's certificate, or one that vouches for it, was withdrawn
    CheckNotCompleted,   // nobody could say whether it was: try again, or on another network
    WrongApp,            // the file is another app's installer; detail: which
    WrongVersion,        // the file isn't the version the feed says
    Changed,             // something changed between prepare() and run(): start again
    NeedsElevation,      // Windows wants administrator rights before it even starts
    NotStarted,
    Closing,             // the window is closing (System::stopWaiting): nothing was started
    // Removing only. The way out is a repair or Windows' own list (docs/design/UNINSTALL.md, section 2):
    ThisManager,         // the manager can't remove itself: Windows' list
    NotInstalled,
    StrangeUninstaller,  // the entry's command isn't exactly one Inno Setup uninstaller: repair, or Windows' list
    UninstallerMissing,  // or something it can't run without: repair
    UninstallerBusy,     // another program holds it open: try again
    FolderNotAllowed,    // detail: why: Windows' list
};
struct Refused {
    Refusal why;
    QString detail;
    bool removalWaits = false;         // a removal that stopped halfway is on record: when nothing else helps, it can be forgotten
    QString oldFolder;                 // where its files are, if any may still be there. For the window only, as in Outcome
};

Refusal whyRefused(const Verdict &verdict);        // for a verdict that isn't ok

struct InstallRequest {
    QString app;
    QString name;                      // the feed's name for it: the file must carry the same one
    QString downloadedFile;
    Installer installer;
    Release release;
    Channel channel;
    Scope scope = Scope::User;
    bool personAskedForOlder = false;
    bool personSaysClosed = false;     // asked after Refusal::CantTellIfOpen; doesn't help against an app that is seen open
    bool personWantsRepair = false;    // asked after Refusal::RemovalUnfinished
    bool personGoesOn = false;         // asked after Refusal::RestartFirst
};

class PreparedInstall
{
public:
    PreparedInstall(PreparedInstall &&) noexcept;
    PreparedInstall &operator=(PreparedInstall &&) = delete;
    PreparedInstall(const PreparedInstall &) = delete;
    ~PreparedInstall();                       // deletes the private folder, then lets go of the app

    const QString &app() const { return m_app; }
    const QString &version() const { return m_version; }
    const QString &program() const { return m_program; }
    const QStringList &arguments() const { return m_arguments; }

private:
    explicit PreparedInstall(System &system) : m_system(&system) {}
    void removeFolder();
    friend std::variant<PreparedInstall, Refused> prepare(System &, const InstallRequest &);
    friend struct Runner;

    System *m_system;                         // nothing once moved from
    QString m_app, m_version, m_program;
    QStringList m_arguments;
    Inventory m_before;
    bool m_personSaysClosed = false;
    QByteArray m_unfinishedRemoval;           // the record of the removal this repairs
    QByteArray m_answeredRemoval;             // the record of one that installing it again by hand has answered
    QString m_oldFolder;                      // of a removal that installing it again by hand has answered: for the outcome
    std::unique_ptr<Hold> m_lock;
    RunFolder m_folder;
    std::unique_ptr<VerifiedFile> m_file;
};

enum class Result {
    Installed,
    InstalledRestartNeeded,
    RestartFirst,            // nothing installed: Windows needs a restart before it can be
    SeemsInstalled,          // it is there, but how the installer ended isn't known: offer to repair
    NotInstalled,            // the installer finished, but the app isn't there as expected
    InstalledForAllUsers,    // not what was asked for: say so, and how to undo it
    Failed,                  // the installer says so, with its exit code
    CantCheck,               // the result can't be told: an unreadable list or record, or it can't be seen to have ended
    Interrupted,             // after a crash: not there as expected; offer to install again
    // Removing:
    Removed,
    RemovedFilesLeft,        // removed; the app's folder is still there, whoever the files in it belong to
    NotRemoved,              // not completely: its entry and uninstaller are still there: offer to try again
    EntryLeft,               // Windows still lists it, but its uninstaller is gone: offer a repair, then removing it
    RemovalUnfinished,       // stopped halfway: offer to finish it, or a repair
    InstalledAgain,          // someone installed it for this user meanwhile: nothing to say about the removal
    KeepOrRemove,            // it stopped halfway, and we repaired the app: ask which, for the last time; no answer means keep
};
struct Outcome {
    Result result;
    QString app;
    QString version;
    std::optional<quint32> exitCode;      // of a removal only a detail: it decides nothing
    Record::Kind kind = Record::Kind::Install;
    bool removalWaits = false;            // a removal that stopped halfway is still on record. When an install has this and the app
                                          // is there: ask now whether to remove or keep it (prepareRemoval, forgetRemoval)
    QString oldFolder;                    // where old files are, if any may still be there and that isn't the app's folder now: with
                                          // that question, after a removal that isn't complete, and for information when someone
                                          // installed the app again by hand. For the window only: a path never goes into a report
    bool restart = false;                 // the next restart changes files in its folder: restart, then repair if it's installed
    bool forEveryone = false;             // after a removal: the app is still installed for everyone on this PC
};

inline constexpr quint32 kRestartNeeded = 3010;   // what we ask Inno Setup to answer (installArguments)
inline constexpr quint32 kRestartFirst = 8;       // Inno Setup's own number

// What an install came to, from the entries before and after it. Pure: looks at nothing else.
Result judge(const Inventory &before, const Inventory &after, const QString &version, std::optional<quint32> exitCode);

std::variant<PreparedInstall, Refused> prepare(System &system, const InstallRequest &request);
// `stillRunning` is called once, on this thread, if the installer takes longer than System::patienceMs(). It is never ended.
std::variant<Outcome, Refused> run(System &system, PreparedInstall &&install, const std::function<void()> &stillRunning = {});

// An app whose record can't be sorted out now, and so can't be installed. Say so, by name, with what helps.
struct Unresolved {
    enum Why {
        RecordClosed,        // the record can't be opened: restart the PC
        MayStillRun,         // Windows can't say whether its installer or uninstaller still runs: restart the PC
        NewerManager,        // a newer manager wrote the record: update IceSuite Manager; a restart doesn't help
    };
    QString app;
    Why why;
};
struct Recovery {
    std::vector<Outcome> outcomes;
    std::vector<Unresolved> unresolved;
};
// Told about each app as soon as it is known, because recover() itself may not return for hours. Called on the thread that
// runs recover(), never on the window's. By then the app is unlocked and cleaned up, so a repair can start at once.
// Each call must return quickly: a repair run inside one would hold up every other app.
struct RecoveryNews {
    std::function<void(const Outcome &)> settled;
    std::function<void(const Unresolved &)> unresolved;
    std::function<void(const QString &app)> stillRunning;
    // Once, when every app with a record was looked at. `skipped`: another install or removal held it, so nobody looked; only a
    // later recover() does. `waitedFor`: its program may still run, and more is told about it later.
    std::function<void(const QStringList &skipped, const QStringList &waitedFor)> looked;
};
// Ends only when every installer it waits for has ended, which may be never: on a worker thread. Finished ones come first; one
// that hangs holds up no other.
Recovery recover(System &system, const RecoveryNews &news = {});

// Shared with removal.cpp:
std::optional<Refused> refusedForElevation(const System &system);
std::optional<Refused> refusedIfOpen(const System &system, const QString &folder, bool personSaysClosed);

} // namespace icesuite
