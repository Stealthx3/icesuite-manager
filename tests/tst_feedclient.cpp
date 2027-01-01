// The feed client end to end against a fixture channel served from the file system.
#include "feedclient.h"
#include "fakereply.h"
#include "httpserver.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QNetworkAccessManager>
#include <QSignalSpy>
#include <QTest>

using namespace icesuite;

class TstFeedClient : public QObject
{
    Q_OBJECT
private slots:
    void loadsTheFixtureChannel()
    {
        QNetworkAccessManager nam;
        FeedClient client(&nam);
        client.setChannelRoot(QUrl::fromLocalFile(QDir(QStringLiteral(FIXTURES_DIR "/channel")).absolutePath()));
        QSignalSpy finished(&client, &FeedClient::finished);
        QSignalSpy failed(&client, &FeedClient::failed);
        client.refresh();
        QVERIFY(finished.wait(10000));
        QCOMPARE(failed.count(), qsizetype(0));
        QCOMPARE(client.index().channel, QStringLiteral("test"));
        QCOMPARE(client.feeds().size(), qsizetype(2));
        QVERIFY2(client.problems().isEmpty(), qPrintable(client.problems().join(u"\n")));
        QVERIFY(client.feeds().value(QStringLiteral("icesuite-hello-qt")).releases[0].installers[0].isInstallable());
    }

    // A copy of the fixture channel with one file edited.
    static QString editedChannel(QTemporaryDir &dir, const QString &file, const char *key, const QJsonValue &value)
    {
        const QString src = QStringLiteral(FIXTURES_DIR "/channel/windows/");
        QDir().mkpath(dir.path() + QStringLiteral("/windows"));
        for (const QString &f : QDir(src).entryList({QStringLiteral("*.json")})) {
            QFile in(src + f);
            in.open(QIODevice::ReadOnly);
            QJsonObject o = QJsonDocument::fromJson(in.readAll()).object();
            if (f == file) o[QLatin1String(key)] = value;
            QFile out(dir.path() + QStringLiteral("/windows/") + f);
            out.open(QIODevice::WriteOnly);
            out.write(QJsonDocument(o).toJson());
        }
        return dir.path();
    }

    void anIndexForAnotherChannelIsRefused()
    {
        QTemporaryDir dir;
        QNetworkAccessManager nam;
        FeedClient client(&nam);
        client.setChannelRoot(QUrl::fromLocalFile(editedChannel(dir, QStringLiteral("index.json"), "channel", QStringLiteral("stable"))));
        QSignalSpy finished(&client, &FeedClient::finished);
        QSignalSpy failed(&client, &FeedClient::failed);
        client.refresh();
        QVERIFY(finished.wait(10000));
        QCOMPARE(failed.count(), qsizetype(1));
        QVERIFY(client.feeds().isEmpty());
    }

    void aFeedForAnotherChannelOrPublisherIsRefused_data()
    {
        QTest::addColumn<QString>("key");
        QTest::addColumn<QJsonValue>("value");
        QTest::newRow("channel") << "channel" << QJsonValue(QStringLiteral("stable"));
        QTest::newRow("publisher") << "publisher" << QJsonValue(QJsonObject{{QStringLiteral("subject"), QStringLiteral("CN=Someone Else")}});
    }
    void aFeedForAnotherChannelOrPublisherIsRefused()
    {
        QFETCH(QString, key); QFETCH(QJsonValue, value);
        QTemporaryDir dir;
        QNetworkAccessManager nam;
        FeedClient client(&nam);
        client.setChannelRoot(QUrl::fromLocalFile(editedChannel(dir, QStringLiteral("icesuite-hello-qt.json"), qPrintable(key), value)));
        QSignalSpy finished(&client, &FeedClient::finished);
        client.refresh();
        QVERIFY(finished.wait(10000));
        QCOMPARE(client.feeds().size(), qsizetype(1));              // only the untouched app
        QVERIFY(!client.feeds().contains(QStringLiteral("icesuite-hello-qt")));
        QVERIFY(client.problems().join(u' ').contains(u"can't be trusted"));
    }

    void aRefusedSourceLoadsNothing()
    {
        QNetworkAccessManager nam;
        FeedClient client(&nam);
        client.setChannelRoot(QUrl(QStringLiteral("http://example.invalid/")));
        QSignalSpy finished(&client, &FeedClient::finished);
        QSignalSpy failed(&client, &FeedClient::failed);
        client.refresh();
        QVERIFY(finished.wait(5000));
        QCOMPARE(failed.count(), qsizetype(1));
        QVERIFY(client.index().apps.isEmpty());
    }

    // A valid index, padded far past the limit: only the size can refuse it.
    static QByteArray oversizedIndex()
    {
        QFile f(QStringLiteral(FIXTURES_DIR "/channel/windows/index.json"));
        if (!f.open(QIODevice::ReadOnly)) qFatal("missing fixture");
        QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
        o[QLatin1String("apps")] = QJsonArray();
        return QJsonDocument(o).toJson().trimmed() + QByteArray(8 * 1024 * 1024, ' ');
    }
    void anOversizedIndexIsRefused_data()
    {
        QTest::addColumn<bool>("compressed");
        QTest::newRow("plain") << false;
        QTest::newRow("compressed to a few KB") << true;
    }
    void anOversizedIndexIsRefused()
    {
        QFETCH(bool, compressed);
        HttpServer srv;
        srv.route("/chan/windows/index.json", [&](const HttpRequest &, QTcpSocket *s) {
            QByteArray body = oversizedIndex(), extra;
            if (compressed) { body = qCompress(body).mid(4); extra = "Content-Encoding: deflate\r\n"; }   // zlib, without Qt's length
            s->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n" + extra + "Connection: close\r\n\r\n");
            s->write(body);
            s->disconnectFromHost();
        });
        QNetworkAccessManager nam;
        FeedClient client(&nam);
        client.setChannelRoot(QUrl(QString::fromLatin1(srv.base() + "/chan/")));
        QSignalSpy finished(&client, &FeedClient::finished), loaded(&client, &FeedClient::indexLoaded), failed(&client, &FeedClient::failed);
        client.refresh();
        QVERIFY(finished.wait(10000));
        QCOMPARE(loaded.count(), qsizetype(0));
        QCOMPARE(failed.count(), qsizetype(1));
        QCOMPARE(srv.requests.first().headers.value("accept-encoding"), QByteArray("identity"));
    }

    void theFinalAddressIsCheckedOnItsOwn()
    {
        QFile f(QStringLiteral(FIXTURES_DIR "/channel/windows/index.json"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        FakeNetwork nam(QUrl(QStringLiteral("https://example.invalid/other/windows/index.json")), f.readAll());
        FeedClient client(&nam);
        client.setChannelRoot(QUrl(QStringLiteral("https://example.invalid/channel/")));
        QSignalSpy finished(&client, &FeedClient::finished), loaded(&client, &FeedClient::indexLoaded), failed(&client, &FeedClient::failed);
        client.refresh();
        QVERIFY(finished.wait(5000));
        QCOMPARE(loaded.count(), qsizetype(0));
        QCOMPARE(failed.count(), qsizetype(1));
    }

    void anIndexRedirectedOffTheChannelIsRefused()
    {
        HttpServer srv;
        QFile idx(QStringLiteral(FIXTURES_DIR "/channel/windows/index.json"));
        QVERIFY(idx.open(QIODevice::ReadOnly));
        const QByteArray body = idx.readAll();
        srv.route("/chan/windows/index.json", [&](const HttpRequest &, QTcpSocket *s) {
            HttpServer::redirect(s, srv.base() + "/other/windows/index.json");   // same host and port, other project
        });
        srv.route("/other/windows/index.json", [&](const HttpRequest &r, QTcpSocket *s) { HttpServer::sendBody(r, s, body); });
        QNetworkAccessManager nam;
        FeedClient client(&nam);
        client.setChannelRoot(QUrl(QString::fromLatin1(srv.base() + "/chan/")));
        QSignalSpy finished(&client, &FeedClient::finished);
        QSignalSpy failed(&client, &FeedClient::failed);
        client.refresh();
        QVERIFY(finished.wait(10000));
        QCOMPARE(failed.count(), qsizetype(1));
        QVERIFY(client.index().apps.isEmpty());
        QVERIFY(client.channel().overridden);
    }

    void aRedirectWithinTheChannelIsFollowed()
    {
        HttpServer srv;
        auto file = [](const QString &name) {
            QFile f(QStringLiteral(FIXTURES_DIR "/channel/windows/") + name);
            f.open(QIODevice::ReadOnly);
            return f.readAll();
        };
        const QByteArray index = file(QStringLiteral("index.json")), qt = file(QStringLiteral("icesuite-hello-qt.json")),
                         compose = file(QStringLiteral("icesuite-hello-compose.json"));
        srv.route("/chan/windows/index.json", [&](const HttpRequest &, QTcpSocket *s) {
            HttpServer::redirect(s, srv.base() + "/chan/windows/index2.json");
        });
        srv.route("/chan/windows/index2.json", [&](const HttpRequest &r, QTcpSocket *s) { HttpServer::sendBody(r, s, index); });
        srv.route("/chan/windows/icesuite-hello-qt.json", [&](const HttpRequest &r, QTcpSocket *s) { HttpServer::sendBody(r, s, qt); });
        srv.route("/chan/windows/icesuite-hello-compose.json", [&](const HttpRequest &r, QTcpSocket *s) { HttpServer::sendBody(r, s, compose); });
        QNetworkAccessManager nam;
        FeedClient client(&nam);
        client.setChannelRoot(QUrl(QString::fromLatin1(srv.base() + "/chan/")));
        QSignalSpy finished(&client, &FeedClient::finished);
        client.refresh();
        QVERIFY(finished.wait(10000));
        QVERIFY2(client.problems().isEmpty(), qPrintable(client.problems().join(u"\n")));
        QCOMPARE(client.feeds().size(), qsizetype(2));
    }

    // Without the network the last list stays, and says that it is an old one.
    void aFailedRefreshKeepsTheLastList()
    {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("windows")));
        const QDir from(QStringLiteral(FIXTURES_DIR "/channel/windows"));
        for (const QString &name : from.entryList(QDir::Files)) QVERIFY(QFile::copy(from.filePath(name), dir.filePath(QStringLiteral("windows/") + name)));
        const QString index = dir.filePath(QStringLiteral("windows/index.json")), away = dir.filePath(QStringLiteral("away.json"));
        QNetworkAccessManager nam;
        FeedClient client(&nam);
        client.setChannelRoot(QUrl::fromLocalFile(dir.path()));
        QSignalSpy finished(&client, &FeedClient::finished), failed(&client, &FeedClient::failed);
        client.refresh();
        QVERIFY(finished.wait(10000));
        QVERIFY(!client.isOld());
        QCOMPARE(client.feeds().size(), qsizetype(2));

        QVERIFY(QFile::rename(index, away));
        client.refresh();
        QVERIFY(finished.wait(10000));
        QCOMPARE(failed.count(), qsizetype(1));
        QCOMPARE(client.index().apps.size(), qsizetype(2));
        QCOMPARE(client.feeds().size(), qsizetype(2));
        QVERIFY(client.isOld());

        QVERIFY(QFile::rename(away, index));
        client.refresh();
        QVERIFY(finished.wait(10000));
        QVERIFY(!client.isOld());
        QCOMPARE(client.feeds().size(), qsizetype(2));

        client.setChannelRoot(QUrl::fromLocalFile(QDir(QStringLiteral(FIXTURES_DIR "/feeds")).absolutePath()));
        QVERIFY(client.index().apps.isEmpty() && client.feeds().isEmpty());        // never one source's list under another's name
    }

    void aMissingIndexFailsCleanly()
    {
        QNetworkAccessManager nam;
        FeedClient client(&nam);
        client.setChannelRoot(QUrl::fromLocalFile(QDir(QStringLiteral(FIXTURES_DIR "/feeds")).absolutePath()));
        QSignalSpy finished(&client, &FeedClient::finished);
        QSignalSpy failed(&client, &FeedClient::failed);
        client.refresh();
        QVERIFY(finished.wait(10000));
        QCOMPARE(failed.count(), qsizetype(1));
        QVERIFY(client.feeds().isEmpty());
    }
};

QTEST_GUILESS_MAIN(TstFeedClient)
#include "tst_feedclient.moc"
