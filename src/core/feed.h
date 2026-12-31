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
#include <QMap>
#include <QString>
#include <QStringList>
#include <QUrl>

namespace icesuite {

inline constexpr int kFeedVersion = 1;   // the newest app feed version this manager understands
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
    QMap<Scope, QStringList> scopes;   // field 2: supported scopes, each with the extra arguments it needs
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
    QString publisher;          // field 4: the expected Authenticode subject of signed installers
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
};

struct ChannelIndex {
    int indexVersion = 0;
    QString channel;
    QDateTime updated;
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
Parsed<ChannelIndex> parseChannelIndex(const QByteArray &json, const QUrl &indexUrl);

// The release the manager should offer: the newest whose minManagerVersion this manager meets and which has an
// installer for `arch` (or a neutral one). Returns -1 when none fits.
qsizetype selectRelease(const AppFeed &feed, const QString &managerVersion, const QString &arch);
// The installer of `release` for `arch`, preferring an exact match over neutral; nullptr when none.
const Installer *selectInstaller(const Release &release, const QString &arch);

// The rule from the binding plan: a signed installer must carry the feed's publisher; an unsigned one is allowed
// only on the test channel, for a release the feed marks as unsigned.
bool unsignedAllowed(const AppFeed &feed, const Release &release);

} // namespace icesuite
