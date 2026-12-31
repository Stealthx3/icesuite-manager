// The downloader against a local server: allowed hosts and redirects, size limits, resume, and that nothing but a
// complete file ever gets its final name.
#include "downloader.h"
#include "feed.h"
#include "httpserver.h"

#include <QDir>
#include <QFile>
#include <QNetworkAccessManager>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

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
