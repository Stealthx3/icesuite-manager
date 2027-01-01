#pragma once
// What the window has done for it: the core's steps and the download. Tests put a stand-in here.

#include "removal.h"
#include "runner.h"

#include <QHash>
#include <QObject>
#include <QPointer>

#include <functional>

class QNetworkAccessManager;

class Work
{
public:
    virtual ~Work() = default;

    // On a worker thread: each waits for Windows, the disk or an installer, for hours if need be.
    using Done = std::variant<icesuite::Outcome, icesuite::Refused>;
    virtual Done install(const icesuite::InstallRequest &request, const std::function<void()> &stillRunning) = 0;
    virtual Done remove(const icesuite::RemovalRequest &request, const std::function<void()> &stillRunning) = 0;
    virtual std::optional<icesuite::Refused> forget(const QString &app) = 0;          // nothing: it is forgotten
    virtual void recover(const icesuite::RecoveryNews &news) = 0;

    // At once, before anything is asked or fetched: why this program can't install or remove anything.
    virtual std::optional<icesuite::Refused> refusedAtOnce() const = 0;

    // From any thread.
    virtual bool mayClose() const = 0;
    virtual void stopWaiting() = 0;
    virtual void signOutAsked(bool asked) = 0;

    // On the window's thread. `done` gets the file, or an empty path and why; never called from inside fetch().
    virtual void fetch(const icesuite::InstallRequest &request, std::function<void(qint64)> progress, std::function<void(const QString &path, const QString &error)> done) = 0;
    virtual void stopFetching(const QString &app) = 0;           // `done` isn't called any more
    virtual void discard(const QString &path) = 0;               // a download that isn't needed any more, or isn't right
    virtual void openWindowsList() = 0;
    virtual void openFolder(const QString &folder) = 0;
};

class RealWork : public QObject, public Work
{
public:
    // Keeps its downloads, records and private folders in `dataFolder`. Touches nothing there before the first fetch().
    RealWork(icesuite::System &system, QNetworkAccessManager *nam, const QString &dataFolder);

    Done install(const icesuite::InstallRequest &request, const std::function<void()> &stillRunning) override;
    Done remove(const icesuite::RemovalRequest &request, const std::function<void()> &stillRunning) override;
    std::optional<icesuite::Refused> forget(const QString &app) override;
    void recover(const icesuite::RecoveryNews &news) override;
    std::optional<icesuite::Refused> refusedAtOnce() const override { return refusedForElevation(m_system); }
    bool mayClose() const override { return m_system.mayClose(); }
    void stopWaiting() override { m_system.stopWaiting(); }
    void signOutAsked(bool asked) override { m_system.signOutAsked(asked); }
    void fetch(const icesuite::InstallRequest &request, std::function<void(qint64)> progress, std::function<void(const QString &, const QString &)> done) override;
    void stopFetching(const QString &app) override;
    void discard(const QString &path) override;
    void openWindowsList() override;
    void openFolder(const QString &folder) override;

private:
    bool mayDelete() const;
    void tidyOnce();

    icesuite::System &m_system;
    QNetworkAccessManager *m_nam;
    QString m_downloads;
    bool m_tidied = false;
    QHash<QString, QPointer<QObject>> m_fetching;                // by app
};
