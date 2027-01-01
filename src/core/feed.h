#pragma once
// The channel's Windows feeds, as icesuite-release publishes them:
//   windows/index.json  every app on the channel (one fetch for the catalog; proposed in docs/FEED-PROPOSAL.md)
//   windows/<app>.json  one app's feed, version 1 (icesuite-release: schemas/windows-feed-v1.schema.json)
//
// Parsing never throws and never trusts the input: a feed that is missing a field, has a wrong type, or is newer
// than this manager understands is reported in `errors`/`warnings`, and only what is fully valid is kept.

#include <QByteArray>
#include <QDateTime>
#include <QList>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <optional>

#include "channel.h"

namespace icesuite {

inline constexpr int kFeedVersion = 1;   // the newest app feed version this manager understands
inline constexpr qint64 kMaxInstallerBytes = qint64(2) * 1024 * 1024 * 1024;  // GitHub's own limit for a release file
inline constexpr int kMaxApps = 200;      // each app an index lists is a download of its own
inline constexpr int kIndexVersion = 1;  // the newest index version this manager understands

enum class Scope { User, Machine };
QString scopeName(Scope s);

// How Windows lists an installed app, so the inventory can find it (proposed field 3).
struct Identity {
    QString uninstallKey;       // Inno Setup and other .exe installers: the Uninstall subkey name, e.g. "IceSuite.app_is1"
    QString productCode;        // .msi: the ProductCode GUID
    QString packageFamilyName;  // .msix
    bool isEmpty() const { return uninstallKey.isEmpty() && productCode.isEmpty() && packageFamilyName.isEmpty(); }
};

struct Installer {
    QString arch;               // x64, arm64 or neutral
    QString type;               // exe, msi, msix or zip
    QString name;
    QUrl url;                   // always https
    QByteArray sha256;          // 32 raw bytes
    qint64 size = 0;
    // Proposed fields (docs/FEED-PROPOSAL.md); absent in feeds written before they were agreed.
    QStringList silentArgs;            // field 1: silent arguments (.exe only; the manager knows the others)
    QList<Scope> scopes;               // field 2: the scopes it supports; the manager adds the switch itself
    Identity identity;                 // field 3
    // An installer can be run by the manager only when it says how (field 1 for .exe), where (field 2) and how
    // Windows will list it (field 3). Others are listed but not installable.
    bool isInstallable() const;
};

struct Release {
    QString version;
    QString commit;
    QDateTime published;
    QUrl notesUrl;
    QUrl releaseUrl;
    QString minManagerVersion;
    bool isSigned = false;
    QList<Installer> installers;
};

struct AppFeed {
    int feedVersion = 0;
    QString app;
    QString name;
    QString channel;            // test or stable
    QUrl homepage;
    QDateTime updated;
    QString publisher;          // field 4: must equal the channel's pinned publisher (checkAgainstChannel)
    QList<Release> releases;    // newest first, as published
};

struct IndexEntry {
    QString app;
    QString name;
    QString summary;
    QUrl icon;
    QUrl feed;                  // resolved against the index's own address
    QString version;            // the newest release's version
    QString minManagerVersion;
    QByteArray feedSha256;      // 32 raw bytes; only in a signed list
};

struct ChannelIndex {
    int indexVersion = 0;
    QString channel;
    QDateTime updated;
    // Only in a signed list (signedlist.h). Here they are only read, whoever wrote them; empty when they are missing or off.
    qint64 sequence = 0;        // one more with each list
    QDateTime signedAt;
    QDateTime expires;
    QList<IndexEntry> apps;
};

template <typename T>
struct Parsed {
    T value;
    QStringList errors;         // the document is unusable when this is non-empty
    QStringList warnings;       // parts were skipped; what's left is valid
    bool ok() const { return errors.isEmpty(); }
};

Parsed<AppFeed> parseAppFeed(const QByteArray &json);
// `indexUrl` is where the index was read (relative addresses resolve against it); every feed and icon must lie under
// `root`, the configured channel's site root.
Parsed<ChannelIndex> parseChannelIndex(const QByteArray &json, const QUrl &indexUrl, const QUrl &root);

// The only arguments a feed may pass to an installer: exact switches, none that takes a value, so a feed can't name a
// folder, a log file or a settings file (/DIR=, /LOG=, /LOADINF= …). Only .exe installers take any.
bool isAllowedSilentArg(const QString &arg);
QString scopeSwitch(Scope scope);                          // "/CURRENTUSER" or "/ALLUSERS"

// The key an IceSuite app is listed under in Windows. Always built from the app's own id, so a feed can't point the
// manager at another program: an installer that names another key isn't installable. Empty when `app` isn't a valid id.
QString uninstallKeyFor(const QString &app);

// The arguments to start `installer` with for `scope`; nothing when it can't be installed there (never an empty list,
// which would start it without any switch). Every switch that matters for safety is the manager's own, whatever the feed
// lists: quiet, no restart but tell us (3010), don't close programs, and the scope. An installer that isn't told the scope
// may choose all users and ask for administrator rights itself.
std::optional<QStringList> installArguments(const Installer &installer, Scope scope);

// The release the manager should offer: the newest whose minManagerVersion this manager meets and which has an
// installer for `arch` (or a neutral one). Returns -1 when none fits.
qsizetype selectRelease(const AppFeed &feed, const QString &managerVersion, const QString &arch);
// The installer of `release` for `arch`, preferring an exact match over neutral; nullptr when none.
const Installer *selectInstaller(const Release &release, const QString &arch);

// The rule from the binding plan, decided by the manager's configured channel (never the feed's own claim): an
// unsigned installer is allowed only on the test channel, for a release the feed marks as unsigned.
bool unsignedAllowed(const Channel &channel, const Release &release);

// Checks a parsed feed against the configured channel: its channel must be the configured one, and a publisher it
// names must equal the channel's pin. Returns the reasons it can't be used (empty when it can).
QStringList checkAgainstChannel(const AppFeed &feed, const Channel &channel);

} // namespace icesuite
