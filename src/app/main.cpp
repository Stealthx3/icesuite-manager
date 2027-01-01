// The IceSuite manager. Lists the channel's Windows apps, installs, updates and removes them, in a plain QML style. The IceSuite look comes from
// IceTheme's QML receiver once it is released (plan, Risks).

#include "actions.h"
#include "catalogmodel.h"
#include "signout.h"
#include "feedclient.h"

#include <QCommandLineParser>
#include <QFile>
#include <QTimer>

#include <memory>
#include <optional>
#include <QGuiApplication>
#include <QNetworkAccessManager>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QStandardPaths>

int main(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName(QStringLiteral("IceSuite Manager"));
    QGuiApplication::setOrganizationName(QStringLiteral("IceSuite"));
    QGuiApplication::setApplicationVersion(QStringLiteral(ICESUITE_MANAGER_VERSION));
    QQuickStyle::setStyle(QStringLiteral("Basic"));  // plain until IceTheme's receiver lands

    QCommandLineParser cli;
    cli.addHelpOption();
    cli.addVersionOption();
    QCommandLineOption channel(QStringLiteral("channel-url"),
                               QStringLiteral("The channel's site root (default: the test channel)."), QStringLiteral("url"));
    cli.addOption(channel);
    QCommandLineOption listAndExit(QStringLiteral("list-and-exit"),
                                   QStringLiteral("Open, load the catalog, write the listed apps to <file> and quit "
                                                  "(exit 0 with at least one app; used by CI and the lab)."),
                                   QStringLiteral("file"));
    cli.addOption(listAndExit);
    cli.process(app);

    QNetworkAccessManager nam;
    icesuite::FeedClient client(&nam);
    if (cli.isSet(channel)) client.setChannelRoot(icesuite::sourceFromText(cli.value(channel)));
    CatalogModel catalog(&client);

    // Nothing here or below may outlive the next three: Actions waits for its workers at the end.
    const QString dataFolder = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    icesuite::System system(dataFolder);
    RealWork work(system, &nam, dataFolder);
    Actions actions(work, {[&catalog](const QString &app, const QString &version) { return catalog.requestFor(app, version); },
                           [&catalog](const QString &app) { return catalog.nameOf(app); },
                           [&catalog](const QString &app) { return catalog.installed(app); },
                           [&catalog](const QString &app) { return catalog.listing(app); },
                           [&] { return catalog.oldSince(); }});
    QObject::connect(&actions, &Actions::installedChanged, &catalog, &CatalogModel::lookAgain);

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("actions"), &actions);
    engine.rootContext()->setContextProperty(QStringLiteral("catalog"), &catalog);
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app, [] { QCoreApplication::exit(1); },
                     Qt::QueuedConnection);
    engine.loadFromModule("IceSuite.Manager", "Main");
    std::optional<SignOutNotice> signOut;
    if (!engine.rootObjects().isEmpty()) signOut.emplace(actions, work, qobject_cast<QWindow *>(engine.rootObjects().first()));
    if (cli.isSet(listAndExit)) {
        const QString out = cli.value(listAndExit);
        auto written = std::make_shared<bool>(false);
        auto write = [out, written](const QByteArray &text, int code) {
            if (*written) return;   // the first result wins (a failed index also ends with finished)
            *written = true;
            QFile f(out);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(text);
            QCoreApplication::exit(code);
        };
        QObject::connect(&client, &icesuite::FeedClient::finished, &app, [&, write] {
            QByteArray text = "window: " + QByteArray(engine.rootObjects().isEmpty() ? "none" : "open") + "\n";
            if (!catalog.sourceNotice().isEmpty()) text += "notice: " + catalog.sourceNotice().toUtf8() + "\n";
            text += "channel: " + client.index().channel.toUtf8() + "\n";
            for (int i = 0; i < catalog.rowCount(); ++i) {
                const QModelIndex ix = catalog.index(i);
                text += catalog.data(ix, CatalogModel::AppRole).toString().toUtf8() + ' '
                      + catalog.data(ix, CatalogModel::VersionRole).toString().toUtf8() + ' '
                      + (catalog.data(ix, CatalogModel::InstallableRole).toBool() ? "installable" : "listed") + '\n';
            }
            for (int i = 0; i < catalog.rowCount(); ++i) {
                const QString app = catalog.data(catalog.index(i), CatalogModel::AppRole).toString();
                const icesuite::Inventory inv = catalog.installed(app);
                for (const auto &a : inv.entries)
                    text += "installed: " + app.toUtf8() + ' ' + a.version.toUtf8() + ' ' + icesuite::scopeName(a.scope).toUtf8() + '\n';
                if (!inv.isKnown()) text += "installed: " + app.toUtf8() + " unknown, " + inv.error.toUtf8() + '\n';
            }
            for (const QString &p : client.problems()) text += "problem: " + p.toUtf8() + '\n';
            write(text, !client.index().apps.isEmpty() && !engine.rootObjects().isEmpty() ? 0 : 2);
        });
        QObject::connect(&client, &icesuite::FeedClient::failed, &app,
                         [write](const QString &m) { write("failed: " + m.toUtf8() + '\n', 2); });
        QTimer::singleShot(60000, &app, [write] { write("timeout\n", 3); });
    }
    else {
        // what an earlier run left unfinished, once the apps' names are known, or can't be
        QObject::connect(&client, &icesuite::FeedClient::finished, &actions, &Actions::recover);
        QObject::connect(&client, &icesuite::FeedClient::failed, &actions, &Actions::recover);
    }
    catalog.refresh();
    return app.exec();
}
