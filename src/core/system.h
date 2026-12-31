#pragma once
// The runner's thin layer over Windows. Each function does one thing and decides nothing; the order of steps and every
// decision are in runner.cpp. Tests replace single functions, or stop at a chosen point to play a crash.

#include "inventory.h"
#include "verifier.h"

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>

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
    virtual QStringList openPrograms(const QString &folder) const;            // running programs whose file is in there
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
    virtual std::unique_ptr<InstallerProcess> findProcess(quint32 id, quint64 startTime) const;
    virtual int patienceMs() const { return 10 * 60 * 1000; }                 // then the person is told it still runs

    virtual bool saveRecord(const QString &app, const QByteArray &json);
    virtual QHash<QString, QByteArray> records() const;                       // by app
    virtual void removeRecord(const QString &app);
    virtual QStringList runFolders() const;                                   // names only
    virtual void removeRunFolder(const QString &name);                        // never through a link, never one in use

    enum class Point { Started, Recorded, LetGo, Ended, Judged };
    virtual void reached(Point) {}

private:
    QString m_data;
};

bool isRunFolderName(const QString &name);

} // namespace icesuite
