#pragma once
// Installs one app for one user (docs/design/RUNNER.md). prepare() checks everything and starts nothing. run() takes only
// what prepare() made, so nothing can be started that wasn't checked, or for another scope than it was checked for.
// recover() looks at the next start for installs that a crash or a power cut interrupted.
//
// All three wait for Windows, the disk or an installer: call them on a worker thread, never on the window's.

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
    Unfinished,          // an earlier one was interrupted: recover() first
    CantReadInstalled,   // Windows' list of installed apps couldn't be read
    InstalledForAll,     // it is there for all users already
    AppIsOpen,           // detail: which programs
    CantTellIfOpen,      // Windows couldn't say whether it is open: ask the person (personSaysClosed)
    Older,               // older than what is installed, or that can't be told
    FolderFailed,        // the private folder, or the copy into it
    CheckFailed,         // detail: why the file was refused
    WrongApp,            // the file is another app's installer; detail: which
    WrongVersion,        // the file isn't the version the feed says
    Changed,             // something changed between prepare() and run(): start again
    NeedsElevation,      // Windows wants administrator rights before it even starts
    NotStarted,
};
struct Refused {
    Refusal why;
    QString detail;
};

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
};
struct Outcome {
    Result result;
    QString app;
    QString version;
    std::optional<quint32> exitCode;
};

inline constexpr quint32 kRestartNeeded = 3010;   // what we ask Inno Setup to answer (installArguments)
inline constexpr quint32 kRestartFirst = 8;       // Inno Setup's own number

// What an install came to, from the entries before and after it. Pure: looks at nothing else.
Result judge(const Inventory &before, const Inventory &after, const QString &version, std::optional<quint32> exitCode);

std::variant<PreparedInstall, Refused> prepare(System &system, const InstallRequest &request);
// `stillRunning` is called once if the installer takes longer than System::patienceMs(). It is never ended.
std::variant<Outcome, Refused> run(System &system, PreparedInstall &&install, const std::function<void()> &stillRunning = {});

struct Recovery {
    std::vector<Outcome> outcomes;
    // Apps whose record can't be sorted out now: it can't be opened, a newer manager wrote it, or Windows can't say whether the installer still
    // runs. Until that changes they can't be installed; restarting the PC settles most of it. Say so, by name.
    QStringList unresolved;
};
// Ends only when every installer it waits for has ended, which may be never: on a worker thread, with `settled` telling the
// window about each app as soon as it is known. Finished ones come first; one that hangs holds up no other.
Recovery recover(System &system, const std::function<void(const Outcome &)> &settled = {},
                 const std::function<void(const QString &app)> &stillRunning = {});

} // namespace icesuite
