// The feed client end to end against a fixture channel served from the file system.
#include "feedclient.h"

#include <QDir>
#include <QFile>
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
