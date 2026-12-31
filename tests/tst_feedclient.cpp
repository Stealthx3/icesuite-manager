// The feed client end to end against a fixture channel served from the file system.
#include "feedclient.h"

#include <QDir>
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
        client.setChannelUrl(QUrl::fromLocalFile(QDir(QStringLiteral(FIXTURES_DIR "/channel")).absolutePath()));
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

    void aMissingIndexFailsCleanly()
    {
        QNetworkAccessManager nam;
        FeedClient client(&nam);
        client.setChannelUrl(QUrl::fromLocalFile(QDir(QStringLiteral(FIXTURES_DIR "/feeds")).absolutePath()));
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
