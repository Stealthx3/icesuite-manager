// The window itself, with the fixture channel and a stand-in for the core: its buttons do what they say.
#include "actions.h"
#include "catalogmodel.h"
#include "fakework.h"

#include <QNetworkAccessManager>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSettings>
#include <QSignalSpy>
#include <QTest>

using namespace icesuite;

namespace {
const QString kApp = QStringLiteral("icesuite-hello-qt");

// List rows are only found through the items they are shown in.
QQuickItem *find(QQuickItem *in, const QString &name)
{
    if (!in || !in->isVisible()) return nullptr;
    if (in->objectName() == name) return in;
    for (QQuickItem *c : in->childItems())
        if (QQuickItem *found = find(c, name)) return found;
    return nullptr;
}
// An entry in this user's list of installed apps, gone again with this.
struct Entry {
    QSettings list{QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall"), QSettings::NativeFormat};
    void set(const QString &version) { list.setValue(uninstallKeyFor(kApp) + QStringLiteral("/DisplayVersion"), version); list.sync(); }
    ~Entry() { list.remove(uninstallKeyFor(kApp)); list.sync(); }
};
} // namespace

class TstWindow : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { QQuickStyle::setStyle(QStringLiteral("Basic")); }

    void installUpdateRemoveAndClose()
    {
        Entry entry;
        FakeWork work;
        work.installs = [&](const InstallRequest &r, const std::function<void()> &) -> Work::Done { entry.set(r.release.version); return Outcome{Result::Installed, r.app, r.release.version, 0}; };
        work.removes = [&](const RemovalRequest &r, const std::function<void()> &) -> Work::Done { entry.list.remove(uninstallKeyFor(r.app)); entry.list.sync(); return Outcome{Result::Removed, r.app, {}, 0, Record::Kind::Removal}; };
        QNetworkAccessManager nam;
        FeedClient client(&nam);
        client.setChannelRoot(sourceFromText(QStringLiteral(FIXTURES_DIR "/channel")));
        CatalogModel catalog(&client);
        Actions actions(work, {[&](const QString &app, const QString &version) { return catalog.requestFor(app, version); },
                               [&](const QString &app) { return catalog.nameOf(app); }, [&](const QString &app) { return catalog.installed(app); }});
        connect(&actions, &Actions::installedChanged, &catalog, &CatalogModel::lookAgain);
        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &all) { for (const QQmlError &e : all) warnings << e.toString(); });
        engine.rootContext()->setContextProperty(QStringLiteral("actions"), &actions);
        engine.rootContext()->setContextProperty(QStringLiteral("catalog"), &catalog);
        engine.loadFromModule("IceSuite.Manager", "Main");
        QVERIFY2(!engine.rootObjects().isEmpty(), qPrintable(warnings.join(u'\n')));
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QSignalSpy loaded(&client, &FeedClient::finished);
        catalog.refresh();
        QVERIFY(loaded.wait(20000));

        const auto button = [&](const QString &name) { return find(window->contentItem(), name); };
        const auto click = [&](const QString &name) { QQuickItem *b = button(name); return b && QMetaObject::invokeMethod(b, "click"); };
        const auto choice = [](Choice c) { return QStringLiteral("choice-%1-%2").arg(kApp).arg(int(c)); };
        const auto label = [&](const QString &name) { QQuickItem *b = button(name); return b ? b->property("text").toString() : QString(); };

        QTRY_COMPARE(label(QStringLiteral("action-") + kApp), QStringLiteral("Install"));
        QVERIFY(!button(QStringLiteral("remove-") + kApp));
        QVERIFY(click(QStringLiteral("action-") + kApp));
        QTRY_VERIFY(button(choice(Choice::Start)));
        QVERIFY(work.calls().isEmpty());
        QVERIFY(click(choice(Choice::Start)));
        QTRY_VERIFY(button(QStringLiteral("remove-") + kApp));
        QCOMPARE(label(QStringLiteral("action-") + kApp), QStringLiteral("Repair"));
        QTRY_VERIFY(button(choice(Choice::Dismiss)));
        QVERIFY(click(choice(Choice::Dismiss)));
        QTRY_VERIFY(!button(choice(Choice::Dismiss)));

        entry.set(QStringLiteral("0.1.0"));
        catalog.lookAgain(kApp);
        QTRY_COMPARE(label(QStringLiteral("action-") + kApp), QStringLiteral("Update"));
        QCOMPARE(catalog.requestFor(kApp, QStringLiteral("0.1.0"))->release.version, QStringLiteral("0.1.0"));
        QCOMPARE(catalog.requestFor(kApp, QStringLiteral("9.9.9"))->release.version, QStringLiteral("0.1.1"));

        QVERIFY(click(QStringLiteral("remove-") + kApp));
        QTRY_VERIFY(button(choice(Choice::Start)));
        QVERIFY(click(choice(Choice::Start)));
        QTRY_COMPARE(label(QStringLiteral("action-") + kApp), QStringLiteral("Install"));

        work.closable = false;
        window->close();
        QVERIFY(window->isVisible() && !work.stopped);
        QTRY_VERIFY(button(QStringLiteral("closeNotice")));
        work.closable = true;
        window->close();
        QVERIFY(!window->isVisible() && work.stopped);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join(u'\n')));
    }
};

QTEST_MAIN(TstWindow)
#include "tst_window.moc"
