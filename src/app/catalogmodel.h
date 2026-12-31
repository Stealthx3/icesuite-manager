#pragma once
// The catalog as QML sees it: one row per app on the channel, from the index and, once loaded, its feed.

#include "feedclient.h"

#include <QAbstractListModel>

class CatalogModel : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(QString channel READ channel NOTIFY statusChanged)
public:
    enum Role { AppRole = Qt::UserRole + 1, NameRole, SummaryRole, VersionRole, InstallableRole, NoteRole };

    explicit CatalogModel(icesuite::FeedClient *client, QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    bool busy() const { return m_client->isBusy(); }
    QString status() const { return m_status; }
    QString channel() const { return m_client->index().channel; }

    Q_INVOKABLE void refresh();

signals:
    void busyChanged();
    void statusChanged();

private:
    void setStatus(const QString &s);
    icesuite::FeedClient *m_client;
    QString m_status;
};
