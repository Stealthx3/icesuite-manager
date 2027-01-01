#pragma once
// What is installed, read from Windows' own list (the Uninstall keys in the registry). Read-only: nothing here changes
// anything. Everything read is text some installer wrote, so it is only ever compared or shown, never trusted.

#include "feed.h"

#include <QList>
#include <QString>

namespace icesuite {

struct InstalledApp {
    Scope scope = Scope::User;     // listed for this user, or for all users
    bool in32BitList = false;      // all users only: Windows keeps two lists there
    QString name;
    QString version;               // as the installer wrote it; may be empty or not a version at all
    QString location;
    QString uninstallCommand;
    // When the entry last changed; only good for telling "changed" from "not changed". Writing the same values again
    // doesn't count, but Inno Setup makes the entry anew on every run, so a repair with the same version does (tested).
    quint64 changed = 0;

    friend bool operator==(const InstalledApp &a, const InstalledApp &b)
    {
        return a.scope == b.scope && a.in32BitList == b.in32BitList && a.name == b.name && a.version == b.version
            && a.location == b.location && a.uninstallCommand == b.uninstallCommand && a.changed == b.changed;
    }
};

struct Inventory {
    QList<InstalledApp> entries;   // usually none or one; an app can be there for this user and for all users
    QString error;                 // set when a list couldn't be read: then `entries` may be incomplete, and "nothing
                                   // found" does not mean "not installed"
    bool isKnown() const { return error.isEmpty(); }
};

// Text that another program may have written, such as a name or version in Windows' list, as the window may show it: one line, at
// most `most` characters, without control characters or marks that change the direction.
QString oneLine(const QString &text, int most);

Inventory findInstalled(const QString &app);
// Every app of ours that Windows lists for this user, by the key our installers use. No internet and no channel needed.
QStringList installedForUser();

enum class InstalledState { Current, UpdateAvailable, NewerThanOffered, UnknownVersion };
InstalledState compareInstalled(const QString &installedVersion, const QString &offeredVersion);

} // namespace icesuite
