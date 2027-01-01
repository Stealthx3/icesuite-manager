#include "downloader.h"
#include "work.h"

#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTimer>
#include <QUrl>

#include <utility>

using namespace icesuite;

namespace {
constexpr int kKeepDownloadsDays = 7;
// As fetch() names them. Anything else in the folder isn't ours.
bool isOurs(const QString &name)
{
    static const QRegularExpression ours(QStringLiteral("\\A[a-z0-9][a-z0-9-]{0,59}-[0-9a-f]{32}\\.exe(\\.partial)?\\z"));
    return ours.match(name).hasMatch();
}
}

RealWork::RealWork(System &system, QNetworkAccessManager *nam, const QString &dataFolder)
    : m_system(system), m_nam(nam), m_downloads(QDir(dataFolder).filePath(QStringLiteral("downloads")))
{
}

// What was never finished or never installed. Newer ones may be resumed, or another manager's. This looks for files to delete, so
// it never goes through a link, anywhere on the way. Deleting the one file that this work just used may (discard(), Downloader):
// otherwise a bad one would stay and be found again.
void RealWork::tidyOnce()
{
    if (std::exchange(m_tidied, true) || m_system.elevation() != Elevation::Normal || leadsThroughLink(m_downloads)) return;
    const QDateTime old = QDateTime::currentDateTime().addDays(-kKeepDownloadsDays);
    for (const QFileInfo &f : QDir(m_downloads).entryInfoList(QDir::Files))
        if (isOurs(f.fileName()) && !f.isSymLink() && f.lastModified() < old) QFile::remove(f.filePath());
}

Work::Done RealWork::install(const InstallRequest &request, const std::function<void()> &stillRunning)
{
    auto prepared = prepare(m_system, request);
    if (auto *no = std::get_if<Refused>(&prepared)) return *no;
    return run(m_system, std::move(std::get<PreparedInstall>(prepared)), stillRunning);
}

Work::Done RealWork::remove(const RemovalRequest &request, const std::function<void()> &stillRunning)
{
    auto prepared = prepareRemoval(m_system, request);
    if (auto *no = std::get_if<Refused>(&prepared)) return *no;
    return runRemoval(m_system, std::move(std::get<PreparedRemoval>(prepared)), stillRunning);
}

std::optional<Refused> RealWork::forget(const QString &app) { return forgetRemoval(m_system, app); }
void RealWork::recover(const RecoveryNews &news) { icesuite::recover(m_system, news); }

void RealWork::fetch(const InstallRequest &request, std::function<void(qint64)> progress, std::function<void(const QString &, const QString &)> done)
{
    if (uninstallKeyFor(request.app).isEmpty()) {          // the id becomes part of a file's name. The feed's reader refuses such a one too
        QTimer::singleShot(0, this, [done] { done({}, QStringLiteral("the channel gives it a name that can't be used")); });
        return;
    }
    if (m_system.elevation() != Elevation::Normal) {       // the window refused already; this is the last place before the disk
        QTimer::singleShot(0, this, [done] { done({}, QStringLiteral("IceSuite Manager runs as administrator")); });
        return;
    }
    tidyOnce();
    // Named after the app and the checksum, so that a part of another version is never resumed. prepare() checks the file,
    // whatever is found here.
    const QString name = request.app.left(60) + u'-' + QString::fromLatin1(request.installer.sha256.toHex().left(32)) + QStringLiteral(".exe");
    const QString path = QDir(m_downloads).filePath(name);
    if (const QFileInfo have(path); have.isFile() && have.size() == request.installer.size) {
        QTimer::singleShot(0, this, [done, path] { done(path, {}); });
        return;
    }
    stopFetching(request.app);
    auto *d = new Downloader(m_nam, DownloadPolicy::forChannel(request.channel), this);
    m_fetching.insert(request.app, d);
    connect(d, &Downloader::progress, this, [progress](qint64 received, qint64) { progress(received); });
    // queued: a refused address fails inside start()
    // and may still arrive after stopFetching() deleted it
    connect(d, &Downloader::finished, this, [d = QPointer(d), done](const QString &file) { if (d) { d->deleteLater(); done(file, {}); } }, Qt::QueuedConnection);
    connect(d, &Downloader::failed, this, [d = QPointer(d), done](const QString &why) { if (d) { d->deleteLater(); done({}, why); } }, Qt::QueuedConnection);
    d->start(request.installer.url, request.installer.size, m_downloads, name);
}

void RealWork::stopFetching(const QString &app)
{
    delete m_fetching.take(app).data();       // keeps the part that has arrived
}

void RealWork::discard(const QString &path)
{
    if (QFileInfo(path).absolutePath() == QFileInfo(m_downloads).absoluteFilePath() && isOurs(QFileInfo(path).fileName()) && m_system.elevation() == Elevation::Normal) QFile::remove(path);
}

void RealWork::openWindowsList() { QDesktopServices::openUrl(QUrl(QStringLiteral("ms-settings:appsfeatures"))); }
void RealWork::openFolder(const QString &folder)
{
    if (QFileInfo(folder).isDir()) QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
}
