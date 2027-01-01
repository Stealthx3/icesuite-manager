#pragma once
// The catalog as QML sees it: one row per app on the channel, from the index and, once loaded, its feed.

#include "feedclient.h"
#include "inventory.h"
#include "messages.h"
#include "runner.h"

#include <QAbstractListModel>
#include <QDateTime>
#include <QTimer>

#include <functional>

class CatalogModel : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(QString oldNotice READ oldNotice NOTIFY statusChanged)     // the list on screen is from an earlier refresh
    Q_PROPERTY(QString channel READ channel NOTIFY statusChanged)
    // Non-empty when the channel's source was overridden: shown in a banner for as long as the window is open.
    Q_PROPERTY(QString sourceNotice READ sourceNotice CONSTANT)
public:
    enum Role { AppRole = Qt::UserRole + 1, NameRole, SummaryRole, VersionRole, InstallableRole, NoteRole, InstalledRole,
                ActionRole,        // what the row's button does: "install", "update", "repair" or nothing
                RemovableRole };

    explicit CatalogModel(icesuite::FeedClient *client, QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    bool busy() const { return m_client->isBusy(); }
    QString status() const { return m_status; }
    QString channel() const { return m_client->channel().name; }
    QString sourceNotice() const;
    QString oldNotice() const;
    ListAge listAge() const;                     // as Offers wants it
    QByteArray asText() const;                   // for --list-and-exit

    Q_INVOKABLE void refresh();
    Q_INVOKABLE void opened();                   // the window came to the front: an old list is refreshed
    void tick();                                 // once a minute: notices an old list, and that the PC was asleep
    icesuite::Inventory installed(const QString &app) const { return m_installed.value(app); }
    // An app that `isBusy` keeps its row, whatever a refresh finds.
    void keepRowsOf(std::function<bool(const QString &app)> isBusy) { m_isBusy = std::move(isBusy); }
    void lookAgain(const QString &app);          // what is installed of this one
    QString nameOf(const QString &app) const;    // the id when the channel doesn't know it
    Listing listing(const QString &app) const;
    // To install for this user: `version` if the channel still has it, otherwise the newest; nothing when none can be.
    std::optional<icesuite::InstallRequest> requestFor(const QString &app, const QString &version) const;

signals:
    void busyChanged();
    void statusChanged();

private:
    void setStatus(const QString &s);
    void allChanged();
    bool needsRefresh() const;
    void updateRows();
    const icesuite::IndexEntry *entryOf(const QString &app) const;         // nothing when the channel's list doesn't have it
    void readInstalled(const QString &app);
    QString actionFor(const QString &app) const;
    QString installedText(const QString &app, const QString &offeredVersion) const;
    icesuite::FeedClient *m_client;
    QTimer m_minutes;
    QString m_status;
    bool m_failed = false;
    bool m_slept = false;                              // the next tick refreshes an old list
    QDateTime m_lastTry, m_lastTick;
    // The apps' ids, as the window has them: the channel's, then those that Windows lists for this user and the channel doesn't.
    QStringList m_rows;
    std::function<bool(const QString &)> m_isBusy = [](const QString &) { return false; };
    QHash<QString, QString> m_names;                   // as Windows lists them
    QHash<QString, icesuite::Inventory> m_installed;   // read again with every refresh
};
