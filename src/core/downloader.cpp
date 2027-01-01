#include "downloader.h"
#include "feed.h"

#include <QDir>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>

#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace icesuite {

DownloadPolicy DownloadPolicy::forChannel(const Channel &channel)
{
    DownloadPolicy p;
    p.allowedHosts = {QStringLiteral("github.com"), QStringLiteral("objects.githubusercontent.com"),
                      QStringLiteral("release-assets.githubusercontent.com")};
    if (!channel.root.host().isEmpty()) p.allowedHosts << channel.root.host().toLower();
    return p;
}

bool DownloadPolicy::allows(const QUrl &url) const
{
    if (!url.isValid() || !url.userInfo().isEmpty()) return false;
    const QString host = url.host().toLower();
    if (allowLoopbackHttp && url.scheme() == u"http" && host == u"127.0.0.1") return true;
    if (url.scheme() != u"https") return false;
    if (url.port(443) != 443) return false;
    return allowedHosts.contains(host, Qt::CaseInsensitive);
}

namespace {
// Hard links: one file under several names.
bool hasOtherNames(const QString &path)
{
#ifdef Q_OS_WIN
    HANDLE h = CreateFileW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(path).utf16()), FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION info{};
    const bool more = GetFileInformationByHandle(h, &info) && info.nNumberOfLinks > 1;
    CloseHandle(h);
    return more;
#else
    Q_UNUSED(path);
    return false;
#endif
}
} // namespace

bool isLink(const QString &path)
{
    const QFileInfo f(path);
    return f.isSymLink() || f.isJunction();
}

bool leadsThroughLink(const QString &folder)
{
    for (QString at = QDir::cleanPath(QFileInfo(folder).absoluteFilePath()); !QFileInfo(at).isRoot();) {
        if (isLink(at)) return true;
        const QString above = QFileInfo(at).path();
        if (above == at) break;
        at = above;
    }
    return false;
}

Downloader::Downloader(QNetworkAccessManager *nam, const DownloadPolicy &policy, QObject *parent)
    : QObject(parent), m_nam(nam), m_policy(policy)
{
}

Downloader::~Downloader()
{
    if (m_reply) { m_reply->disconnect(this); m_reply->abort(); }
}

void Downloader::start(const QUrl &url, qint64 expectedSize, const QString &dir, const QString &name)
{
    m_done = false;
    m_headersChecked = false;
    m_expected = expectedSize;
    static const QRegularExpression safeName(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$"));
    if (!safeName.match(name).hasMatch() || name.endsWith(partialSuffix())) {
        fail(tr("unsafe file name"), false); return;
    }
    if (expectedSize <= 0) { fail(tr("the feed gives no size"), false); return; }
    if (expectedSize > kMaxInstallerBytes) { fail(tr("the feed's size is over the limit for an installer"), false); return; }
    if (!m_policy.allows(url)) { fail(tr("%1 is not an allowed download address").arg(url.toDisplayString()), false); return; }

    QDir().mkpath(dir);
    m_final = QDir(dir).filePath(name);
    m_file.setFileName(m_final + partialSuffix());
    if (isLink(m_file.fileName()) || hasOtherNames(m_file.fileName())) m_file.remove();        // only this name: what it leads to isn't ours to write to
    m_resumeFrom = m_file.exists() ? m_file.size() : 0;
    if (m_resumeFrom >= expectedSize) { m_file.remove(); m_resumeFrom = 0; }   // stale or oversized: start over
    if (!m_file.open(QIODevice::ReadWrite)) { fail(tr("can't write the download"), false); return; }

    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    req.setTransferTimeout(60000);
    req.setHeader(QNetworkRequest::UserAgentHeader,
                  QStringLiteral("IceSuiteManager/%1").arg(QLatin1String(ICESUITE_MANAGER_VERSION)));
    req.setRawHeader("Accept-Encoding", "identity");   // the file itself, never a compressed form of it
    if (m_resumeFrom > 0) req.setRawHeader("Range", "bytes=" + QByteArray::number(m_resumeFrom) + '-');
    m_reply = m_nam->get(req);
    connect(m_reply, &QNetworkReply::redirected, this, [this](const QUrl &to) {
        if (m_policy.allows(to)) emit m_reply->redirectAllowed();
        else fail(tr("redirected to %1, which is not an allowed download address").arg(to.toDisplayString()), false);
    });
    connect(m_reply, &QNetworkReply::metaDataChanged, this, &Downloader::onMetaData);
    connect(m_reply, &QNetworkReply::readyRead, this, &Downloader::onReadyRead);
    connect(m_reply, &QNetworkReply::finished, this, &Downloader::onFinished);
}

void Downloader::cancel()
{
    fail(tr("cancelled"), false);
}

void Downloader::fail(const QString &reason, bool discardPartial)
{
    if (m_done) return;
    m_done = true;
    if (m_reply) { m_reply->disconnect(this); m_reply->abort(); m_reply->deleteLater(); }
    if (m_file.isOpen()) m_file.close();
    if (discardPartial) m_file.remove();
    emit failed(reason);
}

void Downloader::onMetaData()
{
    if (m_done || m_headersChecked || !m_reply) return;
    const int status = m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    // a redirect: wait for the next response (any other 3xx never gets one, and onFinished refuses it)
    if (status >= 300 && status < 400) return;
    m_headersChecked = true;
    if (!m_policy.allows(m_reply->url())) {
        fail(tr("the download came from %1, which is not an allowed address").arg(m_reply->url().toDisplayString()), false);
        return;
    }
    if (m_resumeFrom > 0 && status == 206) {
        const QByteArray range = m_reply->rawHeader("Content-Range");
        if (!range.startsWith("bytes " + QByteArray::number(m_resumeFrom) + '-')) {
            fail(tr("the server resumed at the wrong place"), true);
            return;
        }
        if (!m_file.seek(m_resumeFrom)) fail(tr("can't write the download"), false);
    } else if (status == 200) {
        m_resumeFrom = 0;                // the server ignored Range (or there was none): start over
        if (!m_file.resize(0) || !m_file.seek(0)) fail(tr("can't write the download"), false);
    } else {
        fail(tr("the server answered %1").arg(status), false);
    }
}

void Downloader::onReadyRead()
{
    if (m_done || !m_reply) return;
    if (!m_headersChecked) onMetaData();
    if (m_done) return;
    const QByteArray chunk = m_reply->readAll();
    if (!m_headersChecked) return;       // the body of a 3xx answer is never the file
    if (m_file.pos() + chunk.size() > m_expected) {
        fail(tr("the download is larger than the feed says (%1 bytes)").arg(m_expected), true);
        return;
    }
    if (m_file.write(chunk) != chunk.size()) { fail(tr("can't write the download"), false); return; }
    emit progress(m_file.pos(), m_expected);
}

void Downloader::onFinished()
{
    if (m_done || !m_reply) return;
    onReadyRead();
    if (m_done) return;
    QNetworkReply *reply = m_reply;
    if (reply->error() != QNetworkReply::NoError) {
        fail(tr("the download stopped: %1").arg(reply->errorString()), false);   // keep the partial file to resume
        return;
    }
    if (!m_headersChecked) {
        fail(tr("the server answered %1").arg(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt()), false);
        return;
    }
    if (!m_file.flush()) { fail(tr("can't write the download"), false); return; }
    m_file.close();
    if (m_file.error() != QFileDevice::NoError) { fail(tr("can't write the download"), false); return; }
    const qint64 got = QFileInfo(m_file.fileName()).size();   // what is on the disk, not what was handed to it
    if (got != m_expected) {
        // keep a short file to resume next time; it is still only ever a .partial
        fail(tr("the download ended at %1 of %2 bytes").arg(got).arg(m_expected), got > m_expected);
        return;
    }
    QFile::remove(m_final);
    if (!QFile::rename(m_file.fileName(), m_final)) { fail(tr("can't finish the download"), false); return; }
    m_done = true;
    reply->deleteLater();
    emit finished(m_final);
}

} // namespace icesuite
