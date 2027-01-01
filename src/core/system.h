#pragma once
// The runner's thin layer over Windows. Each function does one thing and decides nothing; the order of steps and every
// decision are in runner.cpp. Tests replace single functions, or stop at a chosen point to play a crash.

#include "inventory.h"
#include "verifier.h"

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>

namespace icesuite {

enum class Elevation {
    Normal,             // an ordinary program: the only case in which anything is installed
    StartedElevated,    // this program was started as administrator; started normally, it wouldn't be
    AlwaysElevated,     // every program of this user runs as administrator (UAC off, built-in Administrator)
    Unknown,            // Windows didn't say
};

// What Windows says about a program's rights. Any one of them is enough to count as elevated: a token can hold power that
// only the flag shows. Nothing means Windows didn't answer.
struct RightsSigns {
    bool flag = false;               // Windows' own "elevated"
    bool administrator = false;      // the administrators group is there and enabled
    bool highIntegrity = false;      // high or system integrity
    bool byPrompt = false;           // the full half of a split token: this start was elevated, a normal one wouldn't be
};
Elevation judgeElevation(const std::optional<RightsSigns> &signs);

// Programs running from a folder. One that Windows won't let us look at counts as "can't say" when its name fits: for a
// private folder, its installer's own name; for an app's folder, that of any program in there.
struct OpenPrograms {
    QStringList names;
    bool known = true;               // false: Windows couldn't say, which never counts as "none"
    bool none() const { return known && names.isEmpty(); }
};

// What is there of an app at its uninstaller's path. An empty .dat counts as gone: Inno Setup empties it before deleting it.
struct Remains {
    bool known = true;               // false: Windows couldn't say, or the drive isn't there
    bool folder = false, exe = false, dat = false;
};

struct StoredRecord {
    enum State { Missing, Unreadable, Read } state = Missing;
    QByteArray bytes;
};

// Something held until this goes away, also when the program crashes.
class Hold
{
public:
    virtual ~Hold() = default;
};

// The private folder of one install.
struct RunFolder {
    QString name;                    // "run-" and 32 hex digits
    QString setup;                   // holds the installer and nothing else
    QString installer;               // where the installer goes: its name is this folder's own (installerName)
    QString temp;                    // the installer's TEMP
    std::unique_ptr<Hold> inUse;     // keeps another manager from cleaning it up
};

class InstallerProcess
{
public:
    virtual ~InstallerProcess() = default;   // ends the process if it was never let go; never afterwards
    virtual quint32 id() const = 0;
    virtual quint64 startTime() const = 0;   // with the id, names this process for good (ids are used again)
    virtual bool runsFile(const VerifiedFile &file) const = 0;
    virtual bool letGo() = 0;
    virtual bool endsWithUs() const { return false; }   // let go, but Windows still ends it when this program ends
    enum class Wait { Ended, StillRunning, Failed };
    virtual Wait wait(int ms) = 0;
    virtual std::optional<quint32> exitCode() const = 0;
};

class System
{
public:
    explicit System(const QString &dataFolder);
    virtual ~System();

    virtual Elevation elevation() const;
    virtual Inventory installed(const QString &app) const;
    virtual OpenPrograms openPrograms(const QString &folder) const;           // "none" for a folder that doesn't exist
    virtual std::unique_ptr<Hold> lockApp(const QString &app);                // nothing when another install has it

    virtual std::optional<RunFolder> makeRunFolder(QString *error);
    virtual bool copyIn(const QString &from, const QString &to, qint64 size, QString *error);   // refuses links
    virtual bool isDirectlyIn(const VerifiedFile &file, const QString &folder, QString *realPath) const;
    struct Product { QString name, version; };                                // as text, trimmed; empty when there is none
    virtual Product product(const QString &program) const;

    struct Started {
        std::unique_ptr<InstallerProcess> process;
        bool needsElevation = false;
        QString error;
    };
    virtual Started startPaused(const QString &program, const QStringList &arguments, const QString &temp);
    // The program with this id and start time, if its file is in `folder`.
    virtual std::unique_ptr<InstallerProcess> findProcess(quint32 id, quint64 startTime, const QString &folder) const;
    virtual void pause(int ms) const;

    // Removing an app:
    virtual Remains remains(const QString &uninstaller) const;
    // What runs from exactly this file or from the run folder (may be empty). Can't say when there is a program Windows won't
    // let us look at with the uninstaller's name, or any with the name Inno Setup gives every uninstaller's second program: with
    // administrator rights, ours runs from another TEMP. Not ours: one in another of our run folders, and one that we can see
    // started before `since`, when our uninstaller did. Without a run folder ours is known to be over, and only the exact file counts.
    virtual OpenPrograms openUninstallers(const QString &uninstaller, const QString &runFolder, quint64 since) const;
    // Why an app in this folder (a real path) may not be removed by us, or nothing: a place that holds more than this app.
    virtual QString folderNotAllowed(const QString &folder, const QString &app) const;

    // Files that Windows deletes, moves or replaces at the next restart; nothing when it won't say.
    virtual std::optional<QStringList> plannedChanges() const;
    virtual QString standardFolder(const QString &name) const;                // where our installers go by themselves
    virtual qint64 startedAt() const;                                         // when Windows started, in ms; exact to some seconds
    // Whether Windows was restarted since the same changes were last asked about, so that another restart won't help either.
    bool outlivedARestart(const QString &app, const QStringList &changes);

    // For closing the window: whoever waits for an installer gives up soon, and the installer goes on by itself. The record
    // stays, so the next start sorts it out. From any thread.
    void stopWaiting() { m_stop = true; }
    bool stopped() const { return m_stop; }
    // For a sign-out, restart or shutdown: whether Windows has asked and it isn't settled yet. From any thread.
    void signOutAsked(bool asked) { m_signOutAsked = asked; }
    // True also once Windows is at it. An installer that ends now may have been ended by Windows, a moment before us.
    virtual bool sessionMayEnd() const;
    // While false, closing this program would end an installer or uninstaller midway: the window has to stay. From any thread.
    // Ask this before stopWaiting(). After "can't tell" it may stay false until the program is ended: the window must say so.
    bool mayClose() const { return m_tied == 0; }
    std::unique_ptr<Hold> stayOpen();
    virtual int patienceMs() const { return 10 * 60 * 1000; }                 // then the person is told it still runs

    virtual bool saveRecord(const QString &app, const QByteArray &json);      // all or nothing; tries for a moment, as removeRecord()
    virtual QStringList recordedApps() const;
    virtual StoredRecord readRecord(const QString &app) const;
    virtual void removeRecord(const QString &app);                            // tries for a moment: another manager may be reading it
    virtual QStringList runFolders() const;                                   // names only
    QString runFolderPath(const QString &name) const;
    // Never through a link, never one a manager holds, never one a program runs from (or where that can't be told).
    virtual void removeRunFolder(const QString &name);

    enum class Point { Started, Recorded, LetGo, Ended, Judged };
    virtual void reached(Point) {}

private:
    QString m_data;
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_signOutAsked{false};
    std::atomic<int> m_tied{0};
};

bool isRunFolderName(const QString &name);
// "installer-" and the first 8 hex digits of the run folder's name. Inno Setup calls its second program the same, with .tmp.
// So an installer can be told by its name even when nothing else about it can be seen, and never mistaken for another's.
QString installerName(const QString &runFolder);

QString folderOf(const QString &program);                                     // without a backslash at the end
// Reads the raw value: pairs of texts, where an empty second one means "delete". Both halves count, because a file moved into a
// folder replaces one there.
QStringList parsePlannedChanges(const QByteArray &utf16);
QStringList inFolder(const QStringList &paths, const QString &folder);        // those that are the folder, or in it

} // namespace icesuite
