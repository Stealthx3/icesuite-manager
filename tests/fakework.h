#pragma once
// A stand-in for the core and the download: each step answers what the test says, on the worker thread as the real one.

#include "work.h"

#include <QMutex>
#include <QStringList>
#include <QTimer>

#include <atomic>

class FakeWork : public QObject, public Work
{
public:
    std::function<Done(const icesuite::InstallRequest &, const std::function<void()> &)> installs;
    std::function<Done(const icesuite::RemovalRequest &, const std::function<void()> &)> removes;
    std::function<void(const icesuite::RecoveryNews &)> recovers;
    std::optional<icesuite::Refused> wontForget, atOnce;
    std::atomic<bool> closable{true}, stopped{false}, signOut{false};
    QString fetchError;
    bool neverArrives = false;

    QStringList calls() { const QMutexLocker l(&m_mutex); return m_calls; }
    void clear() { const QMutexLocker l(&m_mutex); m_calls.clear(); }

    Done install(const icesuite::InstallRequest &r, const std::function<void()> &stillRunning) override { note(QStringLiteral("install ") + r.app + u' ' + r.release.version); return installs(r, stillRunning); }
    Done remove(const icesuite::RemovalRequest &r, const std::function<void()> &stillRunning) override { note(QStringLiteral("remove ") + r.app); return removes(r, stillRunning); }
    std::optional<icesuite::Refused> forget(const QString &app) override { note(QStringLiteral("forget ") + app); return wontForget; }
    void recover(const icesuite::RecoveryNews &news) override { if (recovers) recovers(news); }
    std::optional<icesuite::Refused> refusedAtOnce() const override { return atOnce; }
    bool mayClose() const override { return closable; }
    void stopWaiting() override { stopped = true; }
    void signOutAsked(bool asked) override { signOut = asked; }
    void fetch(const icesuite::InstallRequest &r, std::function<void(qint64)> progress, std::function<void(const QString &, const QString &)> done) override
    {
        note(QStringLiteral("fetch ") + r.app);
        progress(r.installer.size / 2);
        if (!neverArrives) QTimer::singleShot(0, this, [this, done] { done(fetchError.isEmpty() ? QStringLiteral("file.exe") : QString(), fetchError); });
    }
    void stopFetching(const QString &app) override { note(QStringLiteral("stop fetching ") + app); }
    void discard(const QString &path) override { note(QStringLiteral("discard ") + path); }
    void openWindowsList() override { note(QStringLiteral("windows list")); }
    void openFolder(const QString &folder) override { note(QStringLiteral("folder ") + folder); }

private:
    void note(const QString &what) { const QMutexLocker l(&m_mutex); m_calls << what; }
    QMutex m_mutex;
    QStringList m_calls;
};
