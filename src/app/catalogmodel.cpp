#include "catalogmodel.h"

#include <QSysInfo>

#include <algorithm>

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
    connect(client, &FeedClient::indexLoaded, this, [this] {
        QStringList rows;
        for (const IndexEntry &e : m_client->index().apps) rows << e.app;
        const bool same = rows == m_rows;              // then the rows stay, and the keyboard in them
        if (!same) beginResetModel();
        m_rows = rows;
        m_installed.clear();
        for (const QString &app : rows) readInstalled(app);
        if (same) allChanged();
        else endResetModel();
        emit statusChanged();
    });
    connect(client, &FeedClient::feedLoaded, this, [this](const QString &app) {
        const auto &apps = m_client->index().apps;
        for (int i = 0; i < apps.size(); ++i)
            if (apps[i].app == app) emit dataChanged(index(i), index(i));
    });
    connect(client, &FeedClient::finished, this, [this] {
        emit busyChanged();
        allChanged();            // one whose feed didn't come isn't loading any more
        if (m_failed) return;    // keep the reason on screen
        const int n = int(m_client->index().apps.size());
        setStatus(m_client->problems().isEmpty() ? tr("%n app(s) on the channel", nullptr, n)
                                                 : tr("%n app(s); %1", nullptr, n).arg(m_client->problems().join(u"\n")));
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

void CatalogModel::readInstalled(const QString &app)
{
    m_installed.insert(app, findInstalled(app));
}

void CatalogModel::lookAgain(const QString &app)
{
    const auto &apps = m_client->index().apps;
    for (int i = 0; i < apps.size(); ++i) {
        if (apps[i].app != app) continue;
        readInstalled(app);
        emit dataChanged(index(i), index(i));
    }
}

QString CatalogModel::nameOf(const QString &app) const
{
    if (const auto it = m_client->feeds().constFind(app); it != m_client->feeds().cend() && !it->name.isEmpty()) return it->name;
    for (const IndexEntry &e : m_client->index().apps)
        if (e.app == app && !e.name.isEmpty()) return e.name;
    return app;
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
    const auto &apps = m_client->index().apps;
    const bool listed = std::any_of(apps.begin(), apps.end(), [&](const IndexEntry &e) { return e.app == app; });
    return m_failed || listed ? Listing::Unreachable : Listing::Known;       // listed, but its own part couldn't be read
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
        const QString version = a.version.isEmpty() ? tr("unknown version") : a.version;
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
    return m_client->isOld() ? tr("The channel's list couldn't be loaded. This is the one from before, and may be out of date. Removing apps works without it.") : QString();
}

void CatalogModel::refresh()
{
    m_failed = false;
    m_client->refresh();                     // the rows stay until a new list is there
    for (const QString &app : std::as_const(m_rows)) readInstalled(app);
    allChanged();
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
    return parent.isValid() ? 0 : int(m_client->index().apps.size());
}

QVariant CatalogModel::data(const QModelIndex &index, int role) const
{
    const auto &apps = m_client->index().apps;
    if (!index.isValid() || index.row() >= apps.size()) return {};
    const IndexEntry &e = apps[index.row()];
    const auto it = m_client->feeds().constFind(e.app);
    const AppFeed *feed = it == m_client->feeds().cend() ? nullptr : &*it;
    const qsizetype rel = feed ? selectRelease(*feed, QStringLiteral(ICESUITE_MANAGER_VERSION), machineArch()) : -1;
    switch (role) {
    case AppRole: return e.app;
    case NameRole: return feed ? feed->name : e.name;
    case SummaryRole: return e.summary;
    case VersionRole: return rel >= 0 ? feed->releases[rel].version : e.version;
    case InstallableRole: {
        if (rel < 0) return false;
        const Installer *in = selectInstaller(feed->releases[rel], machineArch());
        return in && in->isInstallable();
    }
    case ActionRole: return actionFor(e.app);
    case RemovableRole: {
        const Inventory now = installed(e.app);
        return now.isKnown() && now.entries.size() == 1 && now.entries.first().scope == Scope::User;
    }
    case InstalledRole: return installedText(e.app, rel >= 0 ? feed->releases[rel].version : QString());
    case NoteRole:
        if (!feed) return m_client->isBusy() ? tr("Loading…") : tr("Its details couldn't be loaded");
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
