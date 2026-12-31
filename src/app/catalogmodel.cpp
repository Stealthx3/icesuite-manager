#include "catalogmodel.h"

#include <QSysInfo>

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
        beginResetModel();
        for (const IndexEntry &e : m_client->index().apps) readInstalled(e.app);
        endResetModel();
        emit statusChanged();
    });
    connect(client, &FeedClient::feedLoaded, this, [this](const QString &app) {
        const auto &apps = m_client->index().apps;
        for (int i = 0; i < apps.size(); ++i)
            if (apps[i].app == app) emit dataChanged(index(i), index(i));
    });
    connect(client, &FeedClient::finished, this, [this] {
        emit busyChanged();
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

void CatalogModel::readInstalled(const QString &app)
{
    m_installed.insert(app, findInstalled(app));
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

void CatalogModel::refresh()
{
    m_failed = false;
    beginResetModel();
    m_installed.clear();
    m_client->refresh();
    endResetModel();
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
    case InstalledRole: return installedText(e.app, rel >= 0 ? feed->releases[rel].version : QString());
    case NoteRole:
        if (!feed) return tr("Loading…");
        if (rel < 0) return tr("No release this manager can install on this machine");
        return {};
    }
    return {};
}

QHash<int, QByteArray> CatalogModel::roleNames() const
{
    return {{AppRole, "app"}, {NameRole, "name"}, {SummaryRole, "summary"}, {VersionRole, "version"},
            {InstallableRole, "installable"}, {NoteRole, "note"}, {InstalledRole, "installed"}};
}
