// The downloader against a local server: allowed hosts and redirects, size limits, resume, and that nothing but a
// complete file ever gets its final name.
#include "downloader.h"
#include "feed.h"
#include "fakereply.h"
#include "httpserver.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

using namespace icesuite;

namespace {
QByteArray payload(int n = 200000)
{
    QByteArray b(n, Qt::Uninitialized);
    for (int i = 0; i < n; ++i) b[i] = char((i * 31 + 7) & 0xff);
    return b;
}
DownloadPolicy loopback()
{
    DownloadPolicy p;
    p.allowLoopbackHttp = true;
    return p;
}
struct Run {
    QString path, error;
};
Run download(QNetworkAccessManager &nam, const DownloadPolicy &policy, const QUrl &url, qint64 size, const QString &dir)
{
    Downloader d(&nam, policy);
    QSignalSpy ok(&d, &Downloader::finished), bad(&d, &Downloader::failed);
    d.start(url, size, dir, QStringLiteral("installer.exe"));
    (void)QTest::qWaitFor([&] { return !ok.isEmpty() || !bad.isEmpty(); }, 15000);
    Run r;
    if (!ok.isEmpty()) r.path = ok.first().first().toString();
    if (!bad.isEmpty()) r.error = bad.first().first().toString();
    return r;
}
} // namespace

class TstDownloader : public QObject
{
    Q_OBJECT
private slots:
    void policyAllowsOnlyGitHubAssetsAndTheChannelOverHttps()
    {
        const DownloadPolicy p = DownloadPolicy::forChannel(testChannel());
        QVERIFY(p.allows(QUrl(QStringLiteral("https://github.com/Stealthx3/icesuite-test/releases/download/x/a.exe"))));
        QVERIFY(p.allows(QUrl(QStringLiteral("https://objects.githubusercontent.com/a"))));
        QVERIFY(p.allows(QUrl(QStringLiteral("https://release-assets.githubusercontent.com/a"))));
        QVERIFY(p.allows(QUrl(QStringLiteral("https://stealthx3.github.io/icesuite-test/x.exe"))));
        QVERIFY(!p.allows(QUrl(QStringLiteral("http://github.com/a"))));
        QVERIFY(!p.allows(QUrl(QStringLiteral("https://github.com:8443/a"))));
        QVERIFY(!p.allows(QUrl(QStringLiteral("https://user@github.com/a"))));   // pii-scan: allow (user-info URL test case)
        QVERIFY(!p.allows(QUrl(QStringLiteral("https://github.com.evil.invalid/a"))));
        QVERIFY(!p.allows(QUrl(QStringLiteral("https://evil.invalid/a"))));
        QVERIFY(!p.allows(QUrl(QStringLiteral("http://127.0.0.1/a"))));   // loopback only in tests
    }

    void downloadsAndNamesOnlyACompleteFile()
    {
        HttpServer srv;
        const QByteArray body = payload();
        srv.route("/a.exe", [&](const HttpRequest &r, QTcpSocket *s) { HttpServer::sendBody(r, s, body); });
        QTemporaryDir dir;
        QNetworkAccessManager nam;
        const Run r = download(nam, loopback(), QUrl(QString::fromLatin1(srv.base() + "/a.exe")), body.size(), dir.path());
        QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
        QFile f(r.path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), body);
        QVERIFY(!QFile::exists(r.path + Downloader::partialSuffix()));
    }

    void refusesAnAddressOffTheAllowList()
    {
        QTemporaryDir dir;
        QNetworkAccessManager nam;
        const Run r = download(nam, DownloadPolicy::forChannel(testChannel()), QUrl(QStringLiteral("https://evil.invalid/a.exe")), 10, dir.path());
        QVERIFY(r.error.contains(u"not an allowed download address"));
        QVERIFY(QDir(dir.path()).entryList(QDir::Files).isEmpty());
    }

    void followsAnAllowedRedirectAndRefusesAnotherOne()
    {
        HttpServer srv;
        const QByteArray body = payload(1000);
        srv.route("/a.exe", [&](const HttpRequest &r, QTcpSocket *s) { HttpServer::sendBody(r, s, body); });
        srv.route("/to-ok", [&](const HttpRequest &, QTcpSocket *s) { HttpServer::redirect(s, srv.base() + "/a.exe"); });
        srv.route("/to-evil", [&](const HttpRequest &, QTcpSocket *s) { HttpServer::redirect(s, "http://evil.invalid/a.exe"); });
        QTemporaryDir dir;
        QNetworkAccessManager nam;
        Run r = download(nam, loopback(), QUrl(QString::fromLatin1(srv.base() + "/to-ok")), body.size(), dir.path());
        QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
        QTemporaryDir dir2;
        r = download(nam, loopback(), QUrl(QString::fromLatin1(srv.base() + "/to-evil")), body.size(), dir2.path());
        QVERIFY(r.error.contains(u"redirected"));
        QVERIFY(!QFile::exists(dir2.filePath(QStringLiteral("installer.exe"))));
    }

    void stopsWhenTheServerSendsMoreThanTheFeedSays()
    {
        HttpServer srv;
        const QByteArray body = payload(5000);
        srv.route("/a.exe", [&](const HttpRequest &r, QTcpSocket *s) { HttpServer::sendBody(r, s, body); });
        QTemporaryDir dir;
        QNetworkAccessManager nam;
        const Run r = download(nam, loopback(), QUrl(QString::fromLatin1(srv.base() + "/a.exe")), 4000, dir.path());
        QVERIFY(r.error.contains(u"larger than the feed says"));
        QVERIFY(QDir(dir.path()).entryList(QDir::Files).isEmpty());   // nothing kept, nothing named
    }

    void aShortDownloadIsNeverFinalAndResumes()
    {
        HttpServer srv;
        const QByteArray body = payload();
        int calls = 0;
        srv.route("/a.exe", [&](const HttpRequest &r, QTcpSocket *s) {
            ++calls;
            HttpServer::sendBody(r, s, body, true, calls == 1 ? body.size() / 3 : -1);   // first answer cut short
        });
        QTemporaryDir dir;
        QNetworkAccessManager nam;
        const QUrl url(QString::fromLatin1(srv.base() + "/a.exe"));
        Run r = download(nam, loopback(), url, body.size(), dir.path());
        QVERIFY(!r.error.isEmpty());
        QVERIFY(!QFile::exists(dir.filePath(QStringLiteral("installer.exe"))));            // never the final name
        QVERIFY(QFile::exists(dir.filePath(QStringLiteral("installer.exe.partial"))));
        r = download(nam, loopback(), url, body.size(), dir.path());
        QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
        QCOMPARE(srv.requests.last().headers.value("range"), QByteArray("bytes=" + QByteArray::number(body.size() / 3) + '-'));
        QFile f(r.path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), body);
    }

    void startsOverWhenTheServerIgnoresRange()
    {
        HttpServer srv;
        const QByteArray body = payload(3000);
        srv.route("/a.exe", [&](const HttpRequest &r, QTcpSocket *s) { HttpServer::sendBody(r, s, body, false); });
        QTemporaryDir dir;
        QFile stale(dir.filePath(QStringLiteral("installer.exe.partial")));
        QVERIFY(stale.open(QIODevice::WriteOnly));
        stale.write(QByteArray(1000, 'x'));   // a partial file that isn't even the right bytes
        stale.close();
        QNetworkAccessManager nam;
        const Run r = download(nam, loopback(), QUrl(QString::fromLatin1(srv.base() + "/a.exe")), body.size(), dir.path());
        QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
        QFile f(r.path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), body);
    }

    void onlyA200Or206IsTheFile_data()
    {
        QTest::addColumn<QByteArray>("status");
        for (const char *s : {"300 Multiple Choices", "203 Non-Authoritative Information", "206 Partial Content", "404 Not Found"})
            QTest::newRow(s) << QByteArray(s);
    }
    void onlyA200Or206IsTheFile()
    {
        QFETCH(QByteArray, status);
        HttpServer srv;
        const QByteArray body = payload(1000);
        srv.route("/a.exe", [&](const HttpRequest &, QTcpSocket *s) {   // the right bytes, under the wrong answer
            s->write("HTTP/1.1 " + status + "\r\nContent-Length: 1000\r\nConnection: close\r\n\r\n" + body);
            s->disconnectFromHost();
        });
        QTemporaryDir dir;
        QNetworkAccessManager nam;
        const Run r = download(nam, loopback(), QUrl(QString::fromLatin1(srv.base() + "/a.exe")), body.size(), dir.path());
        QVERIFY(!r.error.isEmpty());
        QVERIFY(!QFile::exists(dir.filePath(QStringLiteral("installer.exe"))));
    }

    void asksForTheFileItselfAndRefusesAnAbsurdSize()
    {
        HttpServer srv;
        const QByteArray body = payload(1000);
        srv.route("/a.exe", [&](const HttpRequest &r, QTcpSocket *s) { HttpServer::sendBody(r, s, body); });
        QTemporaryDir dir;
        QNetworkAccessManager nam;
        const QUrl url(QString::fromLatin1(srv.base() + "/a.exe"));
        QVERIFY(download(nam, loopback(), url, body.size(), dir.path()).error.isEmpty());
        QCOMPARE(srv.requests.last().headers.value("accept-encoding"), QByteArray("identity"));
        QVERIFY(download(nam, loopback(), url, kMaxInstallerBytes + 1, dir.path()).error.contains(u"over the limit"));
        QCOMPARE(srv.requests.size(), qsizetype(1));
    }

    void theFinalAddressIsCheckedOnItsOwn()
    {
        const QByteArray body = payload(1000);
        const QUrl url(QStringLiteral("https://github.com/a.exe"));
        const DownloadPolicy policy = DownloadPolicy::forChannel(testChannel());
        QTemporaryDir dir;
        FakeNetwork good(url, body);
        QVERIFY2(download(good, policy, url, body.size(), dir.path()).error.isEmpty(), "the made-up reply works at all");
        QTemporaryDir dir2;
        FakeNetwork evil(QUrl(QStringLiteral("https://evil.invalid/a.exe")), body);
        const Run r = download(evil, policy, url, body.size(), dir2.path());
        QVERIFY2(r.error.contains(u"not an allowed address"), qPrintable(r.error));
        QVERIFY(!QFile::exists(dir2.filePath(QStringLiteral("installer.exe"))));
    }

    void aResumeAtTheWrongPlaceIsRefused()
    {
        HttpServer srv;
        const QByteArray body = payload(3000);
        srv.route("/a.exe", [&](const HttpRequest &, QTcpSocket *s) {     // asked for 1000 on, answers 500 on
            s->write("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 500-2499/3000\r\nContent-Length: 2000\r\nConnection: close\r\n\r\n"
                     + body.mid(500, 2000));
            s->disconnectFromHost();
        });
        QTemporaryDir dir;
        QFile partial(dir.filePath(QStringLiteral("installer.exe.partial")));
        QVERIFY(partial.open(QIODevice::WriteOnly) && partial.write(body.left(1000)) == 1000);
        partial.close();
        QNetworkAccessManager nam;
        const Run r = download(nam, loopback(), QUrl(QString::fromLatin1(srv.base() + "/a.exe")), body.size(), dir.path());
        QVERIFY2(r.error.contains(u"wrong place"), qPrintable(r.error));
        QVERIFY(QDir(dir.path()).entryList(QDir::Files).isEmpty());       // and the next try starts over
    }

    void whatIsOnTheDiskDecides()
    {
        HttpServer srv;
        const QByteArray body = payload(1000);
        QTemporaryDir dir;
        srv.route("/a.exe", [&](const HttpRequest &r, QTcpSocket *s) {    // someone else makes the file longer meanwhile
            QFile f(dir.filePath(QStringLiteral("installer.exe.partial")));
            if (!f.open(QIODevice::ReadWrite) || !f.seek(5000) || f.write("x") != 1) qFatal("can't touch the partial file");
            f.close();
            // no 200, which would empty the file: resume from the byte that is there
            s->write("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 1-999/1000\r\nContent-Length: 999\r\nConnection: close\r\n\r\n" + body.mid(1));
            s->disconnectFromHost();
            Q_UNUSED(r);
        });
        QFile partial(dir.filePath(QStringLiteral("installer.exe.partial")));
        QVERIFY(partial.open(QIODevice::WriteOnly) && partial.write(body.left(1)) == 1);
        partial.close();
        QNetworkAccessManager nam;
        const Run r = download(nam, loopback(), QUrl(QString::fromLatin1(srv.base() + "/a.exe")), body.size(), dir.path());
        QVERIFY2(r.error.contains(u"5001 of 1000"), qPrintable(r.error));
        QVERIFY(!QFile::exists(dir.filePath(QStringLiteral("installer.exe"))));
    }

    void aFailedFlushIsNotADownload()
    {
#ifndef Q_OS_WIN
        QSKIP("uses a Windows file lock to make the write fail");
#else
        HttpServer srv;
        const QByteArray body = payload(1000);                             // small enough to wait in the buffer until the flush
        QTemporaryDir dir;
        HANDLE h = INVALID_HANDLE_VALUE;
        srv.route("/a.exe", [&](const HttpRequest &r, QTcpSocket *s) {
            const QString path = dir.filePath(QStringLiteral("installer.exe.partial"));
            h = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_READ | GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
            OVERLAPPED at{};
            if (h == INVALID_HANDLE_VALUE || !LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK, 0, 1000, 0, &at)) qFatal("can't lock the partial file");
            HttpServer::sendBody(r, s, body);
        });
        QNetworkAccessManager nam;
        const Run r = download(nam, loopback(), QUrl(QString::fromLatin1(srv.base() + "/a.exe")), body.size(), dir.path());
        CloseHandle(h);
        QVERIFY2(r.error.contains(u"can't write the download"), qPrintable(r.error));
        QVERIFY(!QFile::exists(dir.filePath(QStringLiteral("installer.exe"))));
#endif
    }

#ifdef Q_OS_WIN
    // Writing through a link would change a file that isn't ours.
    void aLinkInPlaceOfThePartIsNotFollowed()
    {
        HttpServer srv;
        const QByteArray body = payload(5000);
        srv.route("/a.exe", [&](const HttpRequest &r, QTcpSocket *s) { HttpServer::sendBody(r, s, body); });
        QTemporaryDir dir, elsewhere;
        const QString other = elsewhere.filePath(QStringLiteral("other.txt")), link = dir.filePath(QStringLiteral("installer.exe.partial"));
        QFile f(other);
        QVERIFY(f.open(QIODevice::WriteOnly) && f.write("keep me") == 7);
        f.close();
        QVERIFY(CreateSymbolicLinkW(reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(link).utf16()), reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(other).utf16()), 0));
        QNetworkAccessManager nam;
        const Run r = download(nam, loopback(), QUrl(QString::fromLatin1(srv.base() + "/a.exe")), body.size(), dir.path());
        QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), QByteArray("keep me"));
        QFile got(r.path);
        QVERIFY(!QFileInfo(r.path).isSymLink() && got.open(QIODevice::ReadOnly));
        QCOMPARE(got.readAll(), body);
    }
#endif

#ifdef Q_OS_WIN
    void anotherNameOfAFileInPlaceOfThePartIsNotWrittenTo()
    {
        HttpServer srv;
        const QByteArray body = payload(5000);
        srv.route("/a.exe", [&](const HttpRequest &r, QTcpSocket *s) { HttpServer::sendBody(r, s, body); });
        QTemporaryDir dir;
        const QString other = dir.filePath(QStringLiteral("other.txt")), part = dir.filePath(QStringLiteral("installer.exe.partial"));
        QFile f(other);
        QVERIFY(f.open(QIODevice::WriteOnly) && f.write(body.left(7)) == 7);
        f.close();
        QVERIFY(CreateHardLinkW(reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(part).utf16()), reinterpret_cast<const wchar_t *>(QDir::toNativeSeparators(other).utf16()), nullptr));
        QNetworkAccessManager nam;
        const Run r = download(nam, loopback(), QUrl(QString::fromLatin1(srv.base() + "/a.exe")), body.size(), dir.path());
        QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), body.left(7));
        QFile got(r.path);
        QVERIFY(got.open(QIODevice::ReadOnly));
        QCOMPARE(got.readAll(), body);
    }
#endif

    void refusesUnsafeNames()
    {
        QTemporaryDir dir;
        QNetworkAccessManager nam;
        for (const QString &name : {QStringLiteral("..\\x.exe"), QStringLiteral("../x.exe"), QStringLiteral("a.exe.partial"), QString()}) {
            Downloader d(&nam, loopback());
            QSignalSpy bad(&d, &Downloader::failed);
            d.start(QUrl(QStringLiteral("http://127.0.0.1:1/a")), 10, dir.path(), name);
            QCOMPARE(bad.count(), qsizetype(1));
        }
    }
};

QTEST_GUILESS_MAIN(TstDownloader)
#include "tst_downloader.moc"
