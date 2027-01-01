#pragma once
// Installing, updating, repairing and removing, as the window offers them: what goes on for each app, what it says and what the
// person may answer. One thing at a time for an app, any number of apps side by side. Everything that waits runs on a thread of
// its own; this object and its signals belong to the window's.

#include "messages.h"
#include "work.h"

#include <QAbstractListModel>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QVariant>

class QThread;

// What the channel offers, and what is there now. The window's catalog answers.
struct Offers {
    // `version`: that one if the channel still has it, otherwise the newest. Empty: the newest. Nothing: none can be installed here.
    std::function<std::optional<icesuite::InstallRequest>(const QString &app, const QString &version)> request;
    std::function<QString(const QString &app)> name;              // its name; the id when nothing is known about it
    std::function<icesuite::Inventory(const QString &app)> installed;
    std::function<Listing(const QString &app)> listing;           // why there may be nothing to request
    std::function<ListAge()> listAge;
};

// The messages, the newest first. Only the one that changes is rebuilt, so that the keyboard stays where it is in the others.
class MessageList : public QAbstractListModel
{
    Q_OBJECT
public:
    enum Role { AppRole = Qt::UserRole + 1, NumberRole, NameRole, TextRole, FolderRole, OffersRole, ErrorRole, CarefulRole };
    using QAbstractListModel::QAbstractListModel;
    int rowCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : int(m_rows.size()); }
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    void put(const QString &app, int number, const QString &name, const Message &message);       // instead of the app's last one
    void take(const QString &app);

private:
    struct Row { QString app; int number; QString name; Message message; };
    QList<Row> m_rows;
};

class Actions : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QAbstractItemModel *messages READ messages CONSTANT)      // one for each app that has something to say
    Q_PROPERTY(int revision READ revision NOTIFY progressChanged)        // goes up whenever busyText() may have changed
    Q_PROPERTY(QString closeNotice READ closeNotice NOTIFY closeNoticeChanged)
public:
    Actions(Work &work, Offers offers, QObject *parent = nullptr);
    ~Actions() override;              // waits for what runs; installers go on by themselves

    Q_INVOKABLE void askInstall(const QString &app);                     // install or update
    Q_INVOKABLE void askRepair(const QString &app);
    Q_INVOKABLE void askRemove(const QString &app);
    // One of the offers of the message with this number, and nothing else. An answer to an earlier message does nothing.
    Q_INVOKABLE void choose(const QString &app, int number, int choice);
    Q_INVOKABLE void cancelDownload(const QString &app);
    Q_INVOKABLE bool mayClose();                                         // asked once by the closing window; true: it is closing now

    void recover();                                                      // at the start, once the catalog's names are known; only once

    QAbstractItemModel *messages() { return &m_messages; }
    int messageCount() const { return m_messages.rowCount(); }
    int revision() const { return m_revision; }
    Q_INVOKABLE QString busyText(const QString &app) const;              // empty: nothing goes on
    Q_INVOKABLE bool isDownloading(const QString &app) const;
    QString signOutReason() const;                                       // empty: a sign-out stops nothing here
    QString closeNotice() const { return m_closeNotice; }
    Message message(const QString &app) const { return m_apps.value(app).message; }
    int number(const QString &app) const { return m_apps.value(app).number; }

signals:
    void messagesChanged();                                              // after the list itself
    void progressChanged();
    void closeNoticeChanged();
    void installedChanged(const QString &app);                           // look again what is installed

private:
    enum class Doing { Nothing, Downloading, Installing, Removing, Forgetting };
    struct App {
        Doing doing = Doing::Nothing;
        bool stillRunning = false;
        int percent = 0;
        Message message;
        int number = 0;                                                  // of the message: never the same twice
        bool fromRecovery = false;                                       // the message: recovery may replace its own, no other
        std::function<void()> later;                                     // what recovery has to tell once the message is gone
        // The try that the message is about, with the person's answers so far. They end with it.
        bool removing = false;
        icesuite::InstallRequest install;
        bool saysClosed = false;
        icesuite::Inventory asked;                                       // what was installed when a removal was asked about or offered
        bool repairToRemove = false;
        // What stays known about the app while the window is open:
        bool removalWaits = false;
        int failedRemovals = 0;
        QString version;                                                 // the last one known to be there
    };
    void ask(const QString &app, Install what);
    void startInstall(const QString &app);
    void startRemoval(const QString &app);
    void forget(const QString &app);
    void ended(const QString &app, const Work::Done &done);
    void came(const QString &app, const icesuite::Outcome &outcome, bool fromRecovery = false);
    void say(const QString &app, const Message &message, bool fromRecovery = false);
    void dismiss(const QString &app);
    void recovered(const QString &app, std::function<void()> tell);
    QString installedVersion(const QString &app) const;
    void set(const QString &app, Doing doing);
    Situation situation(const QString &app) const;
    void onWorker(std::function<void()> job);
    void post(std::function<void()> onWindow);

    Work &m_work;
    Offers m_offers;
    QHash<QString, App> m_apps;
    MessageList m_messages;
    // What recovery has said about old records. Before m_looked, nothing is known about any.
    QSet<QString> m_waitedFor, m_stillRunning, m_skipped;
    QList<QThread *> m_threads;
    QString m_closeNotice, m_closeNoticeApp, m_cantTell;
    bool m_cantTellRemoving = false, m_closing = false, m_recovering = false, m_looked = false;
    int m_revision = 0, m_number = 0;
};
