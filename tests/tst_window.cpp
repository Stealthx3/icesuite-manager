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
                               [&](const QString &app) { return catalog.nameOf(app); }, [&](const QString &app) { return catalog.installed(app); },
                               [&](const QString &app) { return catalog.listing(app); }});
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
        window->resize(900, 700);                        // so that messages and rows are all in sight
        QSignalSpy loaded(&client, &FeedClient::finished);
        catalog.refresh();
        QCOMPARE(int(catalog.listing(kApp)), int(Listing::Loading));
        QVERIFY(loaded.wait(20000));

        const auto button = [&](const QString &name) { return find(window->contentItem(), name); };
        // with the mouse, once the button takes clicks
        const auto press = [&](const QString &name) {
            QQuickItem *b = button(name);
            if (!b) return false;
            const QPoint at = b->mapToScene(QPointF(b->width() / 2, b->height() / 2)).toPoint();
            if (!window->contentItem()->contains(window->contentItem()->mapFromScene(at))) return false;
            QTest::mouseClick(window, Qt::LeftButton, {}, at);
            return true;
        };
        const auto click = [&](const QString &name) {
            return QTest::qWaitFor([&] { QQuickItem *b = button(name); return b && b->isEnabled(); }) && press(name);
        };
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

        // a question for another app waits below this one's
        const QString other = QStringLiteral("icesuite-hello-compose");
        QTRY_VERIFY(button(choice(Choice::Dismiss)));
        QVERIFY(click(choice(Choice::Dismiss)));         // that it was removed
        QTRY_VERIFY(!button(choice(Choice::Dismiss)));
        work.neverArrives = true;                        // no result that would move the messages once more
        actions.askRemove(other);
        QVERIFY(click(QStringLiteral("action-") + kApp));
        QTRY_VERIFY(button(choice(Choice::Start)));
        const QString second = QStringLiteral("choice-%1-%2").arg(other).arg(int(Choice::Start));
        QVERIFY(click(choice(Choice::Start)));           // the first click answers the first question
        work.clear();
        QTest::qWait(100);                               // it has moved up
        QVERIFY(press(second));                          // the second one comes at once, on the next question's button
        QTest::qWait(50);
        QVERIFY(!work.calls().contains(QStringLiteral("remove ") + other));
        QVERIFY(!actions.message(other).isEmpty());      // not answered
        actions.cancelDownload(kApp);
        QVERIFY(click(second));                          // but it can be, a moment later
        QTRY_VERIFY(work.calls().contains(QStringLiteral("remove ") + other));
        QTRY_VERIFY(actions.busyText(other).isEmpty() && actions.busyText(kApp).isEmpty());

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
