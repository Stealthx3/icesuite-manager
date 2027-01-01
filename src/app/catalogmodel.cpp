#include "catalogmodel.h"

#include <QDateTime>
#include <QLocale>
#include <QSysInfo>

#include <utility>

using namespace icesuite;

namespace {
QString machineArch()
{
    const QString a = QSysInfo::currentCpuArchitecture();
    return a == u"arm64" ? QStringLiteral("arm64") : QStringLiteral("x64");
}
} // namespace

CatalogModel::CatalogModel(FeedClient *client, QObject *parent) : QAbstractListModel(parent), m_client(client)
{
    connect(&m_minutes, &QTimer::timeout, this, &CatalogModel::tick);
    m_minutes.start(60 * 1000);
    connect(client, &FeedClient::indexLoaded, this, [this] {
        updateRows();
        emit statusChanged();
    });
    connect(client, &FeedClient::feedLoaded, this, [this](const QString &app) {
        if (const int i = int(m_rows.indexOf(app)); i >= 0) emit dataChanged(index(i), index(i));
    });
    connect(client, &FeedClient::finished, this, [this] {
        emit busyChanged();
        allChanged();            // one whose feed didn't come isn't loading any more
        if (m_failed) return;    // keep the reason on screen
        const int n = int(m_client->index().apps.size());
        const QString apps = n == 1 ? tr("1 app on the channel") : tr("%1 apps on the channel").arg(n);
        setStatus((QStringList{apps} + m_client->problems()).join(u'\n'));
    });
    connect(client, &FeedClient::failed, this, [this](const QString &message) {
        m_failed = true;
        emit busyChanged();
        setStatus(message);
    });
}

void CatalogModel::allChanged()
{
    if (!m_rows.isEmpty()) emit dataChanged(index(0), index(int(m_rows.size()) - 1));
}

// Row by row, so that the rows that stay aren't made anew, and the keyboard stays in them.
void CatalogModel::updateRows()
{
    static const QString thisManager = QStringLiteral("icesuite-manager");       // it can't remove itself
    QStringList rows;
    for (const IndexEntry &e : m_client->index().apps)
        if (!rows.contains(e.app)) rows << e.app;
    for (const QString &app : installedForUser())
        if (!rows.contains(app) && app != thisManager) rows << app;
    for (const QString &app : std::as_const(m_rows))
        if (!rows.contains(app) && m_isBusy(app)) rows << app;             // its uninstaller takes the entry away first, and goes on
    m_installed.clear();
    for (const QString &app : std::as_const(rows)) readInstalled(app);
    for (int i = int(m_rows.size()) - 1; i >= 0; --i) {
        if (rows.contains(m_rows[i])) continue;
        beginRemoveRows({}, i, i);
        m_rows.removeAt(i);
        endRemoveRows();
    }
    for (int i = 0; i < rows.size(); ++i) {
        const int from = int(m_rows.indexOf(rows[i]));
        if (from == i) continue;
        if (from < 0) {
            beginInsertRows({}, i, i);
            m_rows.insert(i, rows[i]);
            endInsertRows();
        } else {
            beginMoveRows({}, from, from, {}, i);      // always from below: those above are in place
            m_rows.move(from, i);
            endMoveRows();
        }
    }
    allChanged();
}

const IndexEntry *CatalogModel::entryOf(const QString &app) const
{
    for (const IndexEntry &e : m_client->index().apps)
        if (e.app == app) return &e;
    return nullptr;
}

void CatalogModel::readInstalled(const QString &app)
{
    const Inventory now = findInstalled(app);
    if (const QString name = now.entries.isEmpty() ? QString() : oneLine(now.entries.first().name, 100); !name.isEmpty()) m_names.insert(app, name);
    m_installed.insert(app, now);
}

void CatalogModel::lookAgain(const QString &app)
{
    readInstalled(app);                      // also without a row: a removal goes by it
    const int i = int(m_rows.indexOf(app));
    if (i < 0) return;                       // its row stays until the next refresh, also when the app is gone
    emit dataChanged(index(i), index(i));
}

QString CatalogModel::nameOf(const QString &app) const
{
    if (const auto it = m_client->feeds().constFind(app); it != m_client->feeds().cend() && !it->name.isEmpty()) return it->name;
    if (const IndexEntry *e = entryOf(app); e && !e->name.isEmpty()) return e->name;
    return m_names.value(app, app);
}

std::optional<InstallRequest> CatalogModel::requestFor(const QString &app, const QString &version) const
{
    const auto it = m_client->feeds().constFind(app);
    if (it == m_client->feeds().cend()) return std::nullopt;
    const QString arch = machineArch(), manager = QStringLiteral(ICESUITE_MANAGER_VERSION);
    AppFeed same = *it;                          // the same choice, among the releases with that version
    same.releases.removeIf([&](const Release &r) { return r.version != version; });
    for (const AppFeed &feed : {same, *it}) {
        const qsizetype at = selectRelease(feed, manager, arch);
        const Installer *installer = at >= 0 ? selectInstaller(feed.releases[at], arch) : nullptr;
        if (!installer || !installArguments(*installer, Scope::User)) continue;
        InstallRequest r;
        r.app = app;
        r.name = it->name;
        r.installer = *installer;
        r.release = feed.releases[at];
        r.channel = m_client->channel();
        return r;
    }
    return std::nullopt;
}

Listing CatalogModel::listing(const QString &app) const
{
    if (m_client->feeds().contains(app)) return Listing::Known;
    if (m_client->isBusy()) return Listing::Loading;
    return m_failed || entryOf(app) ? Listing::Unreachable : Listing::Known;       // listed, but its own part couldn't be read
}

QString CatalogModel::actionFor(const QString &app) const
{
    const auto offered = requestFor(app, {});
    const Inventory now = installed(app);
    if (!offered || !now.isKnown()) return {};
    if (now.entries.isEmpty()) return QStringLiteral("install");
    for (const InstalledApp &a : now.entries)
        if (a.scope == Scope::Machine) return {};            // not ours to change
    switch (compareInstalled(now.entries.first().version, offered->release.version)) {
    case InstalledState::UpdateAvailable: return QStringLiteral("update");
    case InstalledState::Current:
    case InstalledState::UnknownVersion: return QStringLiteral("repair");
    case InstalledState::NewerThanOffered: break;
    }
    return {};
}

QString CatalogModel::installedText(const QString &app, const QString &offeredVersion) const
{
    const Inventory inv = installed(app);
    QStringList lines;
    for (const InstalledApp &a : inv.entries) {
        const QString shown = oneLine(a.version, 40), version = shown.isEmpty() ? tr("unknown version") : shown;
        QString line = a.scope == Scope::User ? tr("Installed for you: %1").arg(version) : tr("Installed for all users: %1").arg(version);
        if (!offeredVersion.isEmpty() && compareInstalled(a.version, offeredVersion) == InstalledState::UpdateAvailable)
            line += tr(" (%1 is available)").arg(offeredVersion);
        lines << line;
    }
    if (!inv.isKnown()) lines << inv.error;
    return lines.join(u'\n');
}

QString CatalogModel::sourceNotice() const
{
    const Channel &c = m_client->channel();
    if (!c.overridden) return {};
    if (c.root.isEmpty())
        return tr("The source given for the %1 channel can't be used: it must be an https address.").arg(c.name);
    return tr("Using a different source for the %1 channel: %2\nAnything you install from it runs as you, and can do "
              "whatever you can. Only continue if you trust whoever runs it. Nothing from it can be installed for all users.")
        // a local folder's path holds the user's name, and what the window shows can end up in a screenshot or a report
        .arg(c.name, c.root.isLocalFile() ? tr("a folder on this PC") : c.root.toDisplayString());
}

QString CatalogModel::oldNotice() const
{
    if (const ListAge age = listAge(); !age.since.isEmpty())
        return (age.couldNotRefresh ? tr("This list is from %1 and couldn't be refreshed. It may be out of date. Removing apps works without it.")
                                    : tr("This list is from %1. It may be out of date. Choose Refresh to load it again.")).arg(age.since);
    return m_failed && !m_rows.isEmpty() ? tr("The channel's list couldn't be loaded. Apps that are installed for you can still be removed.") : QString();
}

bool CatalogModel::needsRefresh() const { return !busy() && (m_failed || m_client->isOld()); }

void CatalogModel::opened()
{
    const qint64 since = m_lastTry.isValid() ? m_lastTry.secsTo(m_client->now()) : 0;       // before the first refresh: nothing to do yet
    if (needsRefresh() && (since < 0 || since >= 5 * 60)) refresh();                         // not at every change of windows
}

void CatalogModel::tick()
{
    const QDateTime now = m_client->now();
    const bool slept = m_lastTick.isValid() && m_lastTick.secsTo(now) > 3 * 60;
    m_lastTick = now;
    if (std::exchange(m_slept, slept) && !slept && needsRefresh()) refresh();                // the network needs a moment after waking up
    else emit statusChanged();                                                              // the list may have become old
}

ListAge CatalogModel::listAge() const
{
    if (!m_client->isOld()) return {};
    const QDateTime at = m_client->loadedAt();
    return {QLocale().toString(at, QLocale::ShortFormat), m_client->couldNotRefresh()};
}

QByteArray CatalogModel::asText() const
{
    QByteArray text;
    if (!sourceNotice().isEmpty()) text += "notice: " + sourceNotice().toUtf8() + "\n";
    text += "channel: " + m_client->index().channel.toUtf8() + "\n";
    for (int i = 0; i < rowCount(); ++i) {
        const QModelIndex ix = index(i);
        text += data(ix, AppRole).toString().toUtf8() + ' ' + data(ix, VersionRole).toString().toUtf8() + ' '
              + (data(ix, InstallableRole).toBool() ? "installable" : entryOf(m_rows[i]) ? "listed" : "not on the channel") + '\n';
    }
    for (const QString &app : m_rows) {
        const Inventory inv = installed(app);
        for (const InstalledApp &a : inv.entries)
            text += "installed: " + app.toUtf8() + ' ' + oneLine(a.version, 100).toUtf8() + ' ' + scopeName(a.scope).toUtf8() + '\n';
        if (!inv.isKnown()) text += "installed: " + app.toUtf8() + " unknown, " + inv.error.toUtf8() + '\n';
    }
    for (const QString &p : m_client->problems()) text += "problem: " + p.toUtf8() + '\n';
    return text;
}

void CatalogModel::refresh()
{
    m_failed = false;
    m_lastTry = m_client->now();
    m_client->refresh();                     // the rows stay until a new list is there
    updateRows();
    emit busyChanged();
    setStatus(tr("Loading the channel's apps…"));
}

void CatalogModel::setStatus(const QString &s)
{
    if (s == m_status) return;
    m_status = s;
    emit statusChanged();
}

int CatalogModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : int(m_rows.size());
}

QVariant CatalogModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= m_rows.size()) return {};
    const QString app = m_rows[index.row()];
    const IndexEntry *e = entryOf(app);
    const auto it = m_client->feeds().constFind(app);
    const AppFeed *feed = it == m_client->feeds().cend() ? nullptr : &*it;
    const qsizetype rel = feed ? selectRelease(*feed, QStringLiteral(ICESUITE_MANAGER_VERSION), machineArch()) : -1;
    switch (role) {
    case AppRole: return app;
    case NameRole: return nameOf(app);
    case SummaryRole: return e ? e->summary : QString();
    case VersionRole: return rel >= 0 ? feed->releases[rel].version : e ? e->version : QString();
    case InstallableRole: {
        if (rel < 0) return false;
        const Installer *in = selectInstaller(feed->releases[rel], machineArch());
        return in && in->isInstallable();
    }
    case ActionRole: return actionFor(app);
    case RemovableRole: {
        const Inventory now = installed(app);
        return now.isKnown() && now.entries.size() == 1 && now.entries.first().scope == Scope::User;
    }
    case InstalledRole: return installedText(app, rel >= 0 ? feed->releases[rel].version : QString());
    case NoteRole:
        if (!feed && m_client->isBusy()) return tr("Loading…");
        if (!e) return m_failed && !m_client->isOld() ? tr("Updates and repairs need the channel's list") : tr("It isn't on the channel, so it can't be updated or repaired here");
        if (!feed) return tr("Its details couldn't be loaded");
        if (rel < 0) return tr("No release this manager can install on this machine");
        return QString();      // not {}: the window would keep the text from before
    }
    return {};
}

QHash<int, QByteArray> CatalogModel::roleNames() const
{
    return {{AppRole, "app"}, {NameRole, "name"}, {SummaryRole, "summary"}, {VersionRole, "version"},
            {InstallableRole, "installable"}, {NoteRole, "note"}, {InstalledRole, "installed"},
            {ActionRole, "action"}, {RemovableRole, "removable"}};
}
