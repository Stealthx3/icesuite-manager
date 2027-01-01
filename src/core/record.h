#pragma once
// What is written to disk before an installer or uninstaller may run, so that a crash at any later moment can be sorted out.
// One file per app. Only the runner (runner.cpp, removal.cpp) uses this.

#include "inventory.h"

#include <QByteArray>
#include <QString>

#include <optional>

namespace icesuite {

struct Record {
    enum class Kind { Install, Removal };
    Kind kind = Kind::Install;
    QString version;                 // being installed, or removed
    QString folder;                  // the private run folder; empty once the uninstaller is known to be over
    Inventory before;
    quint32 processId = 0;
    quint64 processStart = 0;

    // A removal only:
    QString uninstaller;             // its real path. The .dat and the app's folder follow from it
    bool repaired = false;           // unfinished, and an install of ours ran since, whatever its result: if the app is there, one more question is due
    bool unfinished = false;         // it stopped after Windows' entry was gone: finish it, or repair the app

    // A repair's install only: the unfinished removal it repairs, as it was. It is put back whatever becomes of the repair,
    // because it is all that still knows where the app's files are.
    QByteArray unfinishedRemoval;

    static constexpr int kFormat = 2;                                  // format 1 knew only installs
    // Written by a newer manager: not ours to judge, and not damaged either. Its folder isn't ours to delete, if it names one.
    static bool isNewer(const QByteArray &bytes, QString *folder);
    QByteArray toBytes() const;
    static std::optional<Record> fromBytes(const QByteArray &bytes);   // nothing when anything in it is off
};

// Exactly "C:\…\unins<digits>.exe".
bool isUninstallerPath(const QString &path);

} // namespace icesuite
