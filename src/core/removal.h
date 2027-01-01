#pragma once
// Removes one app for one user with the app's own uninstaller (docs/design/UNINSTALL.md), then looks at what is left. The
// manager itself never deletes an app's files and never edits Windows' list. recover() (runner.h) sorts out removals that a
// crash interrupted, and names the ones that stopped halfway.
//
// All of it waits for Windows, the disk or an uninstaller: on a worker thread, never on the window's.

#include "record.h"
#include "runner.h"
#include "watch.h"

namespace icesuite {

struct RemovalRequest {
    QString app;
    bool personSaysClosed = false;     // as in InstallRequest: the answer to that one question, for this one removal
    std::optional<Inventory> askedAbout;       // what was installed when the person was asked. Anything else is refused as Changed
};

class PreparedRemoval
{
public:
    const QString &app() const { return m_app; }
    bool finishes() const { return m_finishes; }              // completes one that stopped halfway

private:
    PreparedRemoval() = default;
    friend std::variant<PreparedRemoval, Refused> prepareRemoval(System &, const RemovalRequest &);
    friend std::variant<Outcome, Refused> runRemoval(System &, PreparedRemoval &&, const std::function<void()> &);

    QString m_app, m_uninstaller;
    bool m_personSaysClosed = false, m_finishes = false;
    Inventory m_before;
    std::unique_ptr<Hold> m_lock;
};

std::variant<PreparedRemoval, Refused> prepareRemoval(System &system, const RemovalRequest &request);
// Checks everything once more, because the person may have taken a while to say yes.
std::variant<Outcome, Refused> runRemoval(System &system, PreparedRemoval &&removal, const std::function<void()> &stillRunning = {});

// The person keeps the app after a repair, or gives up on a removal that can't be checked, finished or repaired:
// forget it. Nothing means that it is forgotten; otherwise why it can't be: the uninstaller may still run, or there is nothing to
// forget. After Result::KeepOrRemove the record is gone already, so "keep" needs no call.
std::optional<Refused> forgetRemoval(System &system, const QString &app);

// What a removal came to, once it is over. Pure: looks at nothing else.
Result judgeRemoval(const Inventory &before, const Inventory &after, const Remains &left);

// Shared with recover():
Watch watchRemoval(System &system, InstallerProcess *process, const QString &app, const Record &record);
// Where the old files are, when that isn't the folder the app is listed in now, and unless that folder is known to be gone.
QString oldFolderOf(const Record &removal, const Inventory &now, const Remains &left);
// A refusal while a removal that stopped halfway is on record: says so, and where its files are.
Refused besideRemoval(const System &system, Refused no, const std::optional<Record> &unfinished);
// Judges, removes the run folder, and removes or rewrites the record. While the app is locked.
Outcome settleRemoval(System &system, const QString &app, const Record &record, std::optional<quint32> exitCode);

} // namespace icesuite
