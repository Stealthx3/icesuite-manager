// The window itself, with the fixture channel and a stand-in for the core: its buttons do what they say.
#include "actions.h"
#include "catalogmodel.h"
#include "fakework.h"
#include "signout.h"

#include <QAccessible>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QNetworkAccessManager>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <optional>

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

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
QString choice(Choice c) { return QStringLiteral("choice-%1-%2").arg(kApp).arg(int(c)); }

// A channel of its own, which a test can change.
struct OwnChannel {
    QTemporaryDir dir;
    bool ok = true;
    OwnChannel()
    {
        ok = QDir(dir.path()).mkpath(QStringLiteral("windows"));
        const QDir from(QStringLiteral(FIXTURES_DIR "/channel/windows"));
        for (const QString &name : from.entryList(QDir::Files)) ok = ok && QFile::copy(from.filePath(name), file(name));
    }
    QString file(const QString &name) const { return dir.filePath(QStringLiteral("windows/") + name); }
    // only these apps are on it
    bool keep(const QStringList &apps)
    {
        QFile in(QStringLiteral(FIXTURES_DIR "/channel/windows/index.json"));
        if (!in.open(QIODevice::ReadOnly)) return false;
        QJsonObject all = QJsonDocument::fromJson(in.readAll()).object();
        QJsonArray kept;
        for (const QJsonValue &v : all.value(QStringLiteral("apps")).toArray())
            if (apps.contains(v.toObject().value(QStringLiteral("app")).toString())) kept << v;
        all.insert(QStringLiteral("apps"), kept);
        const QString to = file(QStringLiteral("index.json"));
        QFile::remove(to);
        QFile out(to);
        return out.open(QIODevice::WriteOnly) && out.write(QJsonDocument(all).toJson()) > 0 && kept.size() == apps.size();
    }
    bool goOffline() { return QFile::remove(file(QStringLiteral("index.json"))); }
};

// What a screen reader is told to say at once.
QStringList announced;
void listen(QAccessibleEvent *e)
{
    if (e->type() == QAccessible::Announcement) announced << static_cast<QAccessibleAnnouncementEvent *>(e)->message();
}

// The window as the program opens it, but with the fixture channel and the stand-in.
struct Shown {
    Entry entry;
    FakeWork work;
    std::atomic<bool> go{false};
    void waitForGo() const { while (!go && !work.stopped) QThread::msleep(10); }        // for a step on the worker thread
    QNetworkAccessManager nam;
    FeedClient client{&nam};
    CatalogModel catalog{&client};
    Actions actions{work, {[this](const QString &app, const QString &version) { return catalog.requestFor(app, version); },
                           [this](const QString &app) { return catalog.nameOf(app); }, [this](const QString &app) { return catalog.installed(app); },
                           [this](const QString &app) { return catalog.listing(app); }, [this] { return catalog.listAge(); }}};
    QQmlApplicationEngine engine;
    QStringList warnings;
    QQuickWindow *window = nullptr;
    std::optional<SignOutNotice> signOut;

    bool open(const QString &channel = QStringLiteral(FIXTURES_DIR "/channel"))
    {
        work.installs = [this](const InstallRequest &r, const std::function<void()> &) -> Work::Done { entry.set(r.release.version); return Outcome{Result::Installed, r.app, r.release.version, 0}; };
        work.removes = [this](const RemovalRequest &r, const std::function<void()> &) -> Work::Done { entry.list.remove(uninstallKeyFor(r.app)); entry.list.sync(); return Outcome{Result::Removed, r.app, {}, 0, Record::Kind::Removal}; };
        client.setChannelRoot(sourceFromText(channel));
        catalog.keepRowsOf([this](const QString &app) { return !actions.busyText(app).isEmpty(); });
        QObject::connect(&actions, &Actions::installedChanged, &catalog, &CatalogModel::lookAgain);
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &all) { for (const QQmlError &e : all) warnings << e.toString(); });
        engine.rootContext()->setContextProperty(QStringLiteral("actions"), &actions);
        engine.rootContext()->setContextProperty(QStringLiteral("catalog"), &catalog);
        engine.loadFromModule("IceSuite.Manager", "Main");
        window = engine.rootObjects().isEmpty() ? nullptr : qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        if (!window) return false;
        signOut.emplace(actions, work, window);
        QSignalSpy loaded(&client, &FeedClient::finished);
        catalog.refresh();
        return catalog.listing(kApp) == Listing::Loading && loaded.wait(20000);
    }
    bool refresh()
    {
        QSignalSpy loaded(&client, &FeedClient::finished);
        catalog.refresh();
        return loaded.wait(20000);
    }
    QQuickItem *button(const QString &name) const { return find(window->contentItem(), name); }
    QString label(const QString &name) const { QQuickItem *b = button(name); return b ? b->property("text").toString() : QString(); }
    HWND handle() const { return reinterpret_cast<HWND>(window->winId()); }
    QString reason() const              // what Windows would show
    {
        wchar_t text[512];
        DWORD size = 512;
        return ShutdownBlockReasonQuery(handle(), text, &size) ? QString::fromWCharArray(text) : QString();
    }
    // with the mouse
    bool press(const QString &name) const
    {
        QQuickItem *b = button(name);
        if (!b) return false;
        const QPoint at = b->mapToScene(QPointF(b->width() / 2, b->height() / 2)).toPoint();
        if (!window->contentItem()->contains(window->contentItem()->mapFromScene(at))) return false;
        QTest::mouseClick(window, Qt::LeftButton, {}, at);
        return true;
    }
    // Where the keyboard is: the name of the item, or of the nearest one around it that has a name.
    QString focus() const
    {
        for (QQuickItem *i = window->activeFocusItem(); i; i = i->parentItem())
            if (!i->objectName().isEmpty()) return i->objectName();
        return {};
    }
    bool activate() const { window->requestActivate(); return QTest::qWaitForWindowActive(window); }
    void key(Qt::Key k) const { QTest::keyClick(window, k); }
    bool tabTo(const QString &name) const
    {
        for (int i = 0; i < 30 && focus() != name; ++i) key(Qt::Key_Tab);
        return focus() == name;
    }
    bool settled(const QString &name) const { return QTest::qWaitFor([&] { QQuickItem *b = button(name); return b && b->isEnabled(); }); }
    // once the button takes clicks
    bool click(const QString &name) const
    {
        return QTest::qWaitFor([&] { QQuickItem *b = button(name); return b && b->isEnabled(); }) && press(name);
    }
};
} // namespace

class TstWindow : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { QQuickStyle::setStyle(QStringLiteral("Basic")); }

    void installUpdateRemoveAndClose()
    {
        Shown w;
        QVERIFY2(w.open(), qPrintable(w.warnings.join(u'\n')));
        w.window->resize(900, 700);                      // so that messages and rows are all in sight
        QTRY_COMPARE(w.label(QStringLiteral("action-") + kApp), QStringLiteral("Install"));
        QVERIFY(!w.button(QStringLiteral("remove-") + kApp));
        QVERIFY2(!w.button(QStringLiteral("note-") + kApp), qPrintable(w.label(QStringLiteral("note-") + kApp)));      // no "Loading…" any more
        QVERIFY(w.click(QStringLiteral("action-") + kApp));
        QTRY_VERIFY(w.button(choice(Choice::Start)));
        QVERIFY(w.work.calls().isEmpty());
        QVERIFY(w.click(choice(Choice::Start)));
        QTRY_VERIFY(w.button(QStringLiteral("remove-") + kApp));
        QCOMPARE(w.label(QStringLiteral("action-") + kApp), QStringLiteral("Repair"));
        QTRY_VERIFY(w.button(choice(Choice::Dismiss)));
        QVERIFY(w.click(choice(Choice::Dismiss)));
        QTRY_VERIFY(!w.button(choice(Choice::Dismiss)));

        w.entry.set(QStringLiteral("0.1.0"));
        w.catalog.lookAgain(kApp);
        QTRY_COMPARE(w.label(QStringLiteral("action-") + kApp), QStringLiteral("Update"));
        QCOMPARE(w.catalog.requestFor(kApp, QStringLiteral("0.1.0"))->release.version, QStringLiteral("0.1.0"));
        QCOMPARE(w.catalog.requestFor(kApp, QStringLiteral("9.9.9"))->release.version, QStringLiteral("0.1.1"));

        QVERIFY(w.click(QStringLiteral("remove-") + kApp));
        QTRY_VERIFY(w.button(choice(Choice::Start)));
        QVERIFY(w.click(choice(Choice::Start)));
        QTRY_COMPARE(w.label(QStringLiteral("action-") + kApp), QStringLiteral("Install"));

        // a question for another app waits below this one's
        const QString other = QStringLiteral("icesuite-hello-compose");
        QTRY_VERIFY(w.button(choice(Choice::Dismiss)));
        QVERIFY(w.click(choice(Choice::Dismiss)));         // that it was removed
        QTRY_VERIFY(!w.button(choice(Choice::Dismiss)));
        w.work.neverArrives = true;                        // no result that would move the messages once more
        w.actions.askRemove(other);
        QVERIFY(w.click(QStringLiteral("action-") + kApp));
        QTRY_VERIFY(w.button(choice(Choice::Start)));
        const QString second = QStringLiteral("choice-%1-%2").arg(other).arg(int(Choice::Start));
        QVERIFY(w.click(choice(Choice::Start)));           // the first click answers the first question
        w.work.clear();
        QTest::qWait(100);                               // it has moved up
        QVERIFY(w.press(second));                          // the second one comes at once, on the next question's button
        QTest::qWait(50);
        QVERIFY(!w.work.calls().contains(QStringLiteral("remove ") + other));
        QVERIFY(!w.actions.message(other).isEmpty());      // not answered
        w.actions.cancelDownload(kApp);
        QVERIFY(w.click(second));                          // but it can be, a moment later
        QTRY_VERIFY(w.work.calls().contains(QStringLiteral("remove ") + other));
        QTRY_VERIFY(w.actions.busyText(other).isEmpty() && w.actions.busyText(kApp).isEmpty());

        w.work.closable = false;
        w.window->close();
        QVERIFY(w.window->isVisible() && !w.work.stopped);
        QTRY_VERIFY(w.button(QStringLiteral("closeNotice")));
        w.work.closable = true;
        w.window->close();
        QVERIFY(!w.window->isVisible() && w.work.stopped);
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join(u'\n')));
    }

    // From the list to the question, its answer, the result and back, without the mouse.
    void withTheKeyboardOnly()
    {
        Shown w;
        QVERIFY2(w.open(), qPrintable(w.warnings.join(u'\n')));
        QVERIFY(w.activate());
        const QString action = QStringLiteral("action-") + kApp, text = QStringLiteral("text-") + kApp, start = choice(Choice::Start), close = choice(Choice::Dismiss);
        QTRY_VERIFY(w.button(action));
        for (const Qt::Key yes : {Qt::Key_Return, Qt::Key_Space}) {
            const QString did = yes == Qt::Key_Return ? QStringLiteral("install ") : QStringLiteral("remove ");
            const QString asks = yes == Qt::Key_Return ? action : QStringLiteral("remove-") + kApp;
            w.work.clear();
            QVERIFY2(w.tabTo(asks), qPrintable(w.focus()));
            w.key(yes);
            const bool careful = yes == Qt::Key_Space;   // removing: the keyboard starts on the no
            QTRY_COMPARE(w.focus(), careful ? QStringLiteral("message-") + kApp : text);       // the question comes first, not its answer
            w.key(Qt::Key_Return);
            w.key(Qt::Key_Space);
            QVERIFY(w.work.calls().isEmpty());
            QVERIFY(w.settled(start));
            if (careful) QTRY_COMPARE(w.focus(), close);
            w.key(careful ? Qt::Key_Backtab : Qt::Key_Tab);
            QCOMPARE(w.focus(), start);
            w.key(yes);
            QTRY_VERIFY(w.work.calls().join(u'\n').contains(did));
            QTRY_VERIFY(w.button(close) && !w.button(start));
            QTRY_COMPARE(w.focus(), text);               // the result takes its place
            QVERIFY(w.settled(close));
            w.key(Qt::Key_Tab);
            QCOMPARE(w.focus(), close);
            w.key(yes);
            QTRY_VERIFY(!w.button(close));
            QCOMPARE(w.focus(), QStringLiteral("name-") + kApp);        // back at the app, not nowhere
            w.key(Qt::Key_Tab);
            QCOMPARE(w.focus(), action);                 // and on from there
        }
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join(u'\n')));
    }

    void aRiskyQuestionStartsOnTheNo()
    {
        Shown w;
        QVERIFY2(w.open(), qPrintable(w.warnings.join(u'\n')));
        QVERIFY(w.activate());
        QAccessible::setActive(true);
        const auto before = QAccessible::installUpdateHandler(listen);
        announced.clear();
        w.actions.askRemove(kApp);
        const bool there = QTest::qWaitFor([&] { return w.focus() == choice(Choice::Dismiss); });
        const QString heard = announced.join(u'\n');
        QAccessible::installUpdateHandler(before);
        QVERIFY2(there, qPrintable(w.focus()));
        QVERIFY2(heard.contains(QStringLiteral("Remove IceSuite Hello Qt")), qPrintable(heard));       // or nobody would know what the no is for
        auto *edge = w.button(choice(Choice::Dismiss))->property("background").value<QQuickItem *>();
        QVERIFY(edge && QQmlProperty(edge, QStringLiteral("border.width")).read().toInt() >= 2);      // and it can be seen
        w.key(Qt::Key_Return);
        QTRY_VERIFY(w.actions.message(kApp).isEmpty());
        QVERIFY(w.work.calls().isEmpty());
    }

    void anErrorIsMoreThanAColour()
    {
        Shown w;
        QVERIFY2(w.open(), qPrintable(w.warnings.join(u'\n')));
        QCOMPARE(w.label(QStringLiteral("status")), QStringLiteral("2 apps on the channel"));
        w.work.installs = [](const InstallRequest &r, const std::function<void()> &) -> Work::Done { return Outcome{Result::Failed, r.app, r.release.version, 5}; };
        w.actions.askInstall(kApp);
        QVERIFY(!w.button(QStringLiteral("error-") + kApp));
        w.actions.choose(kApp, w.actions.number(kApp), int(Choice::Start));
        QTRY_VERIFY(w.button(choice(Choice::TryAgain)));
        QCOMPARE(w.label(QStringLiteral("error-") + kApp), QStringLiteral("Error"));
        QAccessibleInterface *i = QAccessible::queryAccessibleInterface(w.button(QStringLiteral("text-") + kApp));
        QVERIFY(i);
        QVERIFY2(i->text(QAccessible::Name).startsWith(QStringLiteral("Error: The install of")), qPrintable(i->text(QAccessible::Name)));
    }

    void aButtonThatHasJustMovedIgnoresKeys()
    {
        Shown w;
        QVERIFY2(w.open(), qPrintable(w.warnings.join(u'\n')));
        QVERIFY(w.activate());
        const QString other = QStringLiteral("icesuite-hello-compose"), second = QStringLiteral("choice-%1-%2").arg(other).arg(int(Choice::Start));
        w.actions.askRemove(other);
        QVERIFY(w.settled(second));
        QVERIFY2(w.tabTo(second), qPrintable(w.focus()));
        w.actions.askInstall(kApp);                      // comes above it
        w.key(Qt::Key_Return);
        w.key(Qt::Key_Space);
        QVERIFY(w.settled(second));
        QCOMPARE(w.focus(), second);                     // and the keyboard is still there
        w.actions.choose(kApp, w.actions.number(kApp), int(Choice::Dismiss));       // and it moves up
        w.key(Qt::Key_Return);
        w.key(Qt::Key_Space);
        QVERIFY(w.work.calls().isEmpty());
        QVERIFY(w.settled(second));
        QCOMPARE(w.focus(), second);
        for (const Qt::Key k : {Qt::Key_Return, Qt::Key_Space})                     // a key that is held down
            for (const auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
                QKeyEvent held(type, k, Qt::NoModifier, k == Qt::Key_Space ? QStringLiteral(" ") : QStringLiteral("\r"), true);
                QCoreApplication::sendEvent(w.window, &held);
            }
        QVERIFY(w.work.calls().isEmpty());
        w.key(Qt::Key_Return);
        QTRY_VERIFY(w.work.calls().contains(QStringLiteral("remove ") + other));
    }

    void aScreenReaderHearsWhatIsNew()
    {
        Shown w;
        QVERIFY2(w.open(), qPrintable(w.warnings.join(u'\n')));
        QVERIFY(w.activate());
        const QString other = QStringLiteral("icesuite-hello-compose");
        QTRY_VERIFY(w.button(QStringLiteral("action-") + other));
        const auto name = [&](const QString &item) {
            QAccessibleInterface *i = QAccessible::queryAccessibleInterface(w.button(item));
            return i ? i->text(QAccessible::Name) : QString();
        };
        QCOMPARE(name(QStringLiteral("action-") + kApp), QStringLiteral("Install IceSuite Hello Qt"));
        QCOMPARE(name(QStringLiteral("action-") + other), QStringLiteral("Install IceSuite Hello Compose"));

        QAccessible::setActive(true);
        const auto before = QAccessible::installUpdateHandler(listen);
        announced.clear();
        w.work.installs = [&](const InstallRequest &r, const std::function<void()> &) -> Work::Done { w.waitForGo(); return Outcome{Result::Failed, r.app, r.release.version, 5}; };
        w.actions.askInstall(other);
        w.actions.choose(other, w.actions.number(other), int(Choice::Start));
        QTRY_VERIFY(w.work.calls().join(u'\n').contains(QStringLiteral("install ")));
        const bool here = w.tabTo(QStringLiteral("action-") + kApp);
        w.go = true;                                     // the result comes while the person is at another app
        QTRY_VERIFY(!w.actions.message(other).isEmpty());
        QTest::qWait(50);
        const QString at = w.focus(), heard = announced.join(u'\n');
        QAccessible::installUpdateHandler(before);
        QVERIFY(here);
        QCOMPARE(at, QStringLiteral("action-") + kApp);  // it takes nobody away
        QVERIFY2(heard.contains(QStringLiteral("Installing")) && heard.contains(QStringLiteral("didn't finish")), qPrintable(heard));
    }

    void withoutTheNetworkAnAppCanStillGo()
    {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("windows")));
        const QDir from(QStringLiteral(FIXTURES_DIR "/channel/windows"));
        for (const QString &name : from.entryList(QDir::Files)) QVERIFY(QFile::copy(from.filePath(name), dir.filePath(QStringLiteral("windows/") + name)));
        Shown w;
        w.entry.set(QStringLiteral("0.1.1"));
        QVERIFY2(w.open(dir.path()), qPrintable(w.warnings.join(u'\n')));
        w.window->resize(900, 700);
        QTRY_VERIFY(w.button(QStringLiteral("remove-") + kApp));
        QVERIFY(!w.button(QStringLiteral("oldNotice")));
        QVERIFY(QFile::remove(dir.filePath(QStringLiteral("windows/index.json"))));
        QSignalSpy loaded(&w.client, &FeedClient::finished);
        w.catalog.refresh();
        QVERIFY(loaded.wait(20000));
        QTRY_VERIFY(w.button(QStringLiteral("oldNotice")));
        QVERIFY(w.catalog.status().contains(QStringLiteral("Couldn't load")));
        QVERIFY(w.click(QStringLiteral("remove-") + kApp));
        QVERIFY(w.click(choice(Choice::Start)));
        QTRY_VERIFY(w.work.calls().contains(QStringLiteral("remove ") + kApp));
        QTRY_VERIFY(!w.button(QStringLiteral("remove-") + kApp));
    }

    // What is installed comes from Windows' own list, so it can go without ever having seen the channel's.
    void startedWithoutTheNetworkAnAppCanStillGo()
    {
        OwnChannel channel;
        QVERIFY(channel.ok && channel.goOffline());
        Shown w;
        w.entry.set(QStringLiteral("0.1.1"));
        QVERIFY2(w.open(channel.dir.path()), qPrintable(w.warnings.join(u'\n')));
        w.window->resize(900, 700);
        QTRY_VERIFY(w.button(QStringLiteral("remove-") + kApp));
        QVERIFY(!w.button(QStringLiteral("action-") + kApp));          // nothing to repair it with
        QVERIFY(w.label(QStringLiteral("oldNotice")).contains(QStringLiteral("couldn't be loaded")));
        QVERIFY(w.click(QStringLiteral("remove-") + kApp));
        QVERIFY(w.click(choice(Choice::Start)));
        QTRY_VERIFY(w.work.calls().contains(QStringLiteral("remove ") + kApp));
        QTRY_VERIFY(!w.button(QStringLiteral("remove-") + kApp));
    }

    void anAppThatLeftTheChannelCanStillGo()
    {
        OwnChannel channel;
        QVERIFY(channel.ok && channel.keep({QStringLiteral("icesuite-hello-compose")}));
        Shown w;
        w.entry.set(QStringLiteral("0.1.1"));
        QVERIFY2(w.open(channel.dir.path()), qPrintable(w.warnings.join(u'\n')));
        QCOMPARE(w.label(QStringLiteral("status")), QStringLiteral("1 app on the channel"));
        QTRY_VERIFY(w.button(QStringLiteral("remove-") + kApp));
        QVERIFY2(w.label(QStringLiteral("note-") + kApp).contains(QStringLiteral("isn't on the channel")), qPrintable(w.label(QStringLiteral("note-") + kApp)));
    }

    void anOldListSaysWhenItCame()
    {
        OwnChannel channel;
        QVERIFY(channel.ok);
        Shown w;
        QVERIFY2(w.open(channel.dir.path()), qPrintable(w.warnings.join(u'\n')));
        w.actions.askInstall(kApp);
        QVERIFY(!w.actions.message(kApp).text.contains(QStringLiteral("This list is from")));
        QVERIFY(channel.goOffline() && w.refresh());
        const QString since = QStringLiteral("This list is from ") + QLocale().toString(w.client.loadedAt(), QLocale::ShortFormat) + QStringLiteral(" and couldn't be refreshed");
        QVERIFY2(w.label(QStringLiteral("oldNotice")).contains(since), qPrintable(w.label(QStringLiteral("oldNotice"))));
        w.actions.askInstall(kApp);
        QVERIFY2(w.actions.message(kApp).text.contains(since), qPrintable(w.actions.message(kApp).text));
    }

    // Nothing failed, but nobody made a refresh either.
    void aListThatNobodyRefreshedShowsItsAge()
    {
        qint64 later = 0;
        Shown w;
        w.client.setClock([&later] { return QDateTime::currentDateTime().addSecs(later); });
        QVERIFY2(w.open(), qPrintable(w.warnings.join(u'\n')));
        const QString since = QStringLiteral("This list is from ") + QLocale().toString(w.client.loadedAt(), QLocale::ShortFormat);
        later = 50 * 60;
        w.catalog.tick();
        QVERIFY(!w.button(QStringLiteral("oldNotice")));
        later = 61 * 60;
        w.catalog.tick();
        QTRY_VERIFY(w.button(QStringLiteral("oldNotice")));
        QVERIFY2(w.label(QStringLiteral("oldNotice")).contains(since), qPrintable(w.label(QStringLiteral("oldNotice"))));
        QVERIFY(!w.label(QStringLiteral("oldNotice")).contains(QStringLiteral("couldn't")));
        w.actions.askInstall(kApp);
        QVERIFY2(w.actions.message(kApp).text.contains(since), qPrintable(w.actions.message(kApp).text));
        QVERIFY(!w.actions.message(kApp).text.contains(QStringLiteral("couldn't")));
        later = -24 * 60 * 60;                           // a clock that was put back can't say how old it is
        QVERIFY(w.client.isOld());
    }

    void theWindowRefreshesAnOldListWhenItIsOpenedAgain()
    {
        qint64 later = 0;
        Shown w;
        w.client.setClock([&later] { return QDateTime::currentDateTime().addSecs(later); });
        QVERIFY2(w.open(), qPrintable(w.warnings.join(u'\n')));
        QVERIFY(w.activate());
        const QDateTime first = w.client.loadedAt();
        const auto comeBack = [&w] {
            QQuickWindow other;
            other.resize(200, 200);
            other.show();
            other.requestActivate();
            return QTest::qWaitForWindowActive(&other) && w.activate();
        };
        QVERIFY(comeBack());
        QVERIFY(!w.catalog.busy());                      // not old: nothing to do
        QCOMPARE(w.client.loadedAt(), first);
        later = 2 * 60 * 60;
        QVERIFY(comeBack());
        QTRY_VERIFY(w.client.loadedAt() > first.addSecs(60 * 60));
        QTRY_VERIFY(!w.catalog.busy() && !w.button(QStringLiteral("oldNotice")));
    }

    void aClockThatIsPutBackMakesNoListYounger()
    {
        qint64 wall = 0, steady = 1000;
        Shown w;
        w.client.setClock([&wall] { return QDateTime::currentDateTime().addSecs(wall); }, [&steady] { return steady; });
        QVERIFY2(w.open(), qPrintable(w.warnings.join(u'\n')));
        QVERIFY(!w.client.isOld());
        wall = 30 * 60;                                  // five hours on, and then put back to half an hour after the list came
        steady += 5 * 60 * 60 * 1000;
        QVERIFY(w.client.isOld());
        QVERIFY(w.refresh());
        QVERIFY(!w.client.isOld());
    }

    void anOldListIsNotAskedForAtEveryChangeOfWindows()
    {
        OwnChannel channel;
        QVERIFY(channel.ok);
        qint64 later = 0;
        Shown w;
        w.client.setClock([&later] { return QDateTime::currentDateTime().addSecs(later); });
        QVERIFY2(w.open(channel.dir.path()), qPrintable(w.warnings.join(u'\n')));
        QVERIFY(channel.goOffline() && w.refresh() && w.client.isOld());
        later = 4 * 60;
        w.catalog.opened();
        QVERIFY(!w.catalog.busy());
        later = 5 * 60 + 1;
        w.catalog.opened();
        QVERIFY(w.catalog.busy());
        QTRY_VERIFY(!w.catalog.busy());
    }

    void lookingAgainNeedsNoRow()
    {
        OwnChannel channel;
        QVERIFY(channel.ok && channel.keep({QStringLiteral("icesuite-hello-compose")}));
        Shown w;
        QVERIFY2(w.open(channel.dir.path()), qPrintable(w.warnings.join(u'\n')));
        w.entry.set(QStringLiteral("0.1.1"));
        w.catalog.lookAgain(kApp);
        QCOMPARE(w.catalog.installed(kApp).entries.size(), 1);
    }

    // The uninstaller takes the entry away first, and goes on.
    void anAppKeepsItsRowWhileItIsRemoved()
    {
        OwnChannel channel;
        QVERIFY(channel.ok && channel.keep({QStringLiteral("icesuite-hello-compose")}));
        Shown w;
        w.entry.set(QStringLiteral("0.1.1"));
        QVERIFY2(w.open(channel.dir.path()), qPrintable(w.warnings.join(u'\n')));
        w.work.removes = [&w](const RemovalRequest &r, const std::function<void()> &) -> Work::Done { w.waitForGo(); return Outcome{Result::Removed, r.app, {}, 0, Record::Kind::Removal}; };
        w.actions.askRemove(kApp);
        w.actions.choose(kApp, w.actions.number(kApp), int(Choice::Start));
        QTRY_VERIFY(w.work.calls().contains(QStringLiteral("remove ") + kApp));
        w.entry.list.remove(uninstallKeyFor(kApp));
        w.entry.list.sync();
        QVERIFY(w.refresh());
        QVERIFY(w.button(QStringLiteral("row-") + kApp));
        QCOMPARE(w.catalog.rowCount(), 2);
        w.go = true;
        QTRY_VERIFY(w.actions.busyText(kApp).isEmpty());
        QVERIFY(w.refresh());
        QCOMPARE(w.catalog.rowCount(), 1);
    }

    // The network needs a moment after the PC wakes up, so it is the next look that refreshes.
    void theWindowRefreshesAnOldListAfterThePcWasAsleep()
    {
        qint64 later = 0;
        Shown w;
        w.client.setClock([&later] { return QDateTime::currentDateTime().addSecs(later); });
        QVERIFY2(w.open(), qPrintable(w.warnings.join(u'\n')));
        w.catalog.tick();
        later = 8 * 60 * 60;
        w.catalog.tick();
        QVERIFY(!w.catalog.busy());
        QSignalSpy loaded(&w.client, &FeedClient::finished);
        later += 60;
        w.catalog.tick();
        QVERIFY(w.catalog.busy() && loaded.wait(20000));
        QVERIFY(!w.client.isOld());
        later += 60;
        w.catalog.tick();
        QVERIFY(!w.catalog.busy());                      // once
    }

    // Any program of this user can write there.
    void whatWindowsListsIsShownOnOneLine()
    {
        OwnChannel channel;
        QVERIFY(channel.ok && channel.goOffline());
        Shown w;
        w.entry.set(QStringLiteral("1.0\nRemoving it is safe.\u202e") + QString(300, u'1'));
        w.entry.list.setValue(uninstallKeyFor(kApp) + QStringLiteral("/DisplayName"), QStringLiteral("An\u202e app\r\nwith lines") + QString(300, u'x'));
        w.entry.list.sync();
        QVERIFY2(w.open(channel.dir.path()), qPrintable(w.warnings.join(u'\n')));
        const QString name = w.catalog.nameOf(kApp);
        QVERIFY2(name.startsWith(QStringLiteral("An app with lines")) && name.size() <= 100, qPrintable(name));
        w.actions.askRemove(kApp);
        const QString asked = w.actions.message(kApp).text, shown = w.catalog.data(w.catalog.index(0), CatalogModel::InstalledRole).toString();
        QVERIFY2(asked.section(u'\n', 0, 0).contains(QStringLiteral("Everything in its folder")), qPrintable(asked));
        for (const QString &text : {name, asked, shown}) QVERIFY(!text.contains(QChar(0x202e)));
        QVERIFY2(!shown.contains(u'\n') && shown.size() < 120, qPrintable(shown));
    }

    void theTextListKnowsWhatIsOnTheChannel()
    {
        OwnChannel channel;
        QVERIFY(channel.ok && channel.keep({QStringLiteral("icesuite-hello-compose")}));
        Shown w;
        w.entry.set(QStringLiteral("0.1.1"));
        QVERIFY2(w.open(channel.dir.path()), qPrintable(w.warnings.join(u'\n')));
        const QList<QByteArray> lines = w.catalog.asText().split('\n');
        const auto has = [&lines](const QByteArray &start, const QByteArray &end) { return std::any_of(lines.begin(), lines.end(), [&](const QByteArray &l) { return l.startsWith(start) && l.endsWith(end); }); };
        QVERIFY(has("icesuite-hello-compose ", " installable") || has("icesuite-hello-compose ", " listed"));
        QVERIFY2(!has("icesuite-hello-qt ", " listed") && has("icesuite-hello-qt ", "not on the channel"), lines.join('\n').constData());
        QVERIFY(has("installed: icesuite-hello-qt 0.1.1", ""));
        w.entry.set(QStringLiteral("1.0\r\nproblem: made up"));
        w.catalog.lookAgain(kApp);
        QVERIFY2(!w.catalog.asText().contains("\nproblem: made up"), w.catalog.asText().constData());
    }

    void aRefreshThatChangesTheAppsKeepsTheKeyboard()
    {
        const QString other = QStringLiteral("icesuite-hello-compose");
        OwnChannel channel;
        QVERIFY(channel.ok);
        Shown w;
        QVERIFY2(w.open(channel.dir.path()), qPrintable(w.warnings.join(u'\n')));
        QVERIFY(w.activate());
        QTRY_VERIFY(w.button(QStringLiteral("action-") + other));
        QVERIFY2(w.tabTo(QStringLiteral("action-") + other), qPrintable(w.focus()));
        QVERIFY(channel.keep({other}) && w.refresh());
        QVERIFY2(w.focus().endsWith(other), qPrintable(w.focus()));
        QVERIFY(channel.keep({kApp, other}) && w.refresh());
        QVERIFY2(w.focus().endsWith(other), qPrintable(w.focus()));
        QVERIFY(channel.keep({kApp}) && w.refresh());                  // its own app is gone: the nearest one
        QVERIFY2(w.focus().endsWith(kApp), qPrintable(w.focus()));
    }

    // The folder stands on a line of its own, but whoever can't see it needs it before "Forget it".
    void theFolderIsSpokenToo()
    {
        Shown w;
        QVERIFY2(w.open(), qPrintable(w.warnings.join(u'\n')));
        Outcome left{Result::RemovalUnfinished, kApp, QStringLiteral("0.1.1"), std::nullopt, Record::Kind::Removal};
        left.oldFolder = QStringLiteral("D:\\Old");
        w.work.removes = [left](const RemovalRequest &, const std::function<void()> &) -> Work::Done { return left; };
        w.actions.askRemove(kApp);
        w.actions.choose(kApp, w.actions.number(kApp), int(Choice::Start));
        QTRY_VERIFY(w.button(choice(Choice::FinishRemoval)));
        QAccessibleInterface *i = QAccessible::queryAccessibleInterface(w.button(QStringLiteral("text-") + kApp));
        QVERIFY(i);
        QVERIFY2(i->text(QAccessible::Name).contains(QStringLiteral("D:\\Old")), qPrintable(i->text(QAccessible::Name)));
    }

    void theRowsAreAListAndQtHasNothingToSay()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral("deprecated")));
        Shown w;
        QVERIFY2(w.open(), qPrintable(w.warnings.join(u'\n')));
        const auto role = [&](const QString &item) {
            QAccessibleInterface *i = w.button(item) ? QAccessible::queryAccessibleInterface(w.button(item)) : nullptr;
            return i ? int(i->role()) : -1;
        };
        QCOMPARE(role(QStringLiteral("apps")), int(QAccessible::List));
        QCOMPARE(role(QStringLiteral("row-") + kApp), int(QAccessible::ListItem));
    }

    // With the messages that Windows sends, but without a real sign-out: that is for the lab guest.
    void aSignOutIsHeldOnlyWhileSomethingRuns()
    {
        Shown w;
        QVERIFY2(w.open(), qPrintable(w.warnings.join(u'\n')));
        w.work.installs = [&](const InstallRequest &r, const std::function<void()> &) -> Work::Done { w.waitForGo(); return Outcome{Result::Installed, r.app, r.release.version, 0}; };
        DWORD level = 0, flags = 0;
        QVERIFY(GetProcessShutdownParameters(&level, &flags));
        QVERIFY(level > 0x280);                          // before the installers
        QVERIFY(w.reason().isEmpty());
        QVERIFY(SendMessageW(w.handle(), WM_QUERYENDSESSION, 0, 0) != 0);
        SendMessageW(w.handle(), WM_ENDSESSION, FALSE, 0);
        QVERIFY(!w.work.signOut);

        w.actions.askInstall(kApp);
        w.actions.choose(kApp, w.actions.number(kApp), int(Choice::Start));
        QTRY_VERIFY(w.work.calls().size() == 2);         // downloaded, and now installing
        QVERIFY2(w.reason().startsWith(QStringLiteral("Installing ")) && w.reason().contains(QStringLiteral("can stop halfway")), qPrintable(w.reason()));
        QCOMPARE(SendMessageW(w.handle(), WM_QUERYENDSESSION, 0, LPARAM(ENDSESSION_LOGOFF)), LRESULT(0));
        QVERIFY(w.work.signOut);
        SendMessageW(w.handle(), WM_ENDSESSION, FALSE, 0);                          // the person stays
        QVERIFY(!w.work.signOut && !w.work.stopped);
        QVERIFY(SendMessageW(w.handle(), WM_QUERYENDSESSION, 0, LPARAM(ENDSESSION_CRITICAL)) != 0);
        QVERIFY(w.work.signOut);                         // can't be held, but the core must know

        // the end itself, given to the notice alone: Qt would end this test
        MSG end{};
        end.message = WM_ENDSESSION;
        end.wParam = TRUE;
        qintptr answer = 0;
        QVERIFY(!w.signOut->nativeEventFilter("windows_generic_MSG", &end, &answer));
        QVERIFY(w.work.stopped);

        w.go = true;
        QTRY_VERIFY(w.actions.busyText(kApp).isEmpty());
        QTRY_VERIFY(w.reason().isEmpty() && !w.work.signOut);
        QVERIFY(SendMessageW(w.handle(), WM_QUERYENDSESSION, 0, 0) != 0);
    }

    void theReasonIsShort()
    {
        const QString one = whyToStaySignedIn({}, {QString(300, u'x')}), two = whyToStaySignedIn({QStringLiteral("a")}, {QStringLiteral("b")});
        QVERIFY(one.startsWith(QStringLiteral("Removing x")) && one.size() < MAX_STR_BLOCKREASON);
        QVERIFY(two.startsWith(QStringLiteral("Installing or removing 2 apps")));
        QVERIFY(whyToStaySignedIn({}, {}).isEmpty());
    }

    // For people to look at; CI keeps them. What they show is checked above and in tst_actions.
    void pictures()
    {
        const QString folder = qEnvironmentVariable("ICESUITE_TEST_PICTURES");
        if (folder.isEmpty()) QSKIP("ICESUITE_TEST_PICTURES not set");
        QVERIFY(QDir().mkpath(folder));
        Shown w;
        QVERIFY2(w.open(), qPrintable(w.warnings.join(u'\n')));
        w.work.installs = [&](const InstallRequest &r, const std::function<void()> &) -> Work::Done { w.waitForGo(); return Outcome{Result::Failed, r.app, r.release.version, 5}; };
        const auto take = [&](const QString &name) {
            QTest::qWait(1500);                          // drawn, and the buttons take clicks again
            const QImage all = w.window->grabWindow();
            return !all.isNull() && all.width() >= w.window->width() && all.save(QDir(folder).filePath(name));
        };
        QTRY_VERIFY(w.button(QStringLiteral("action-") + kApp));
        QVERIFY(take(QStringLiteral("1-list.png")));
        QVERIFY(w.click(QStringLiteral("action-") + kApp));
        QTRY_VERIFY(w.button(choice(Choice::Start)));
        QVERIFY(take(QStringLiteral("2-question-install.png")));
        QVERIFY(w.click(choice(Choice::Start)));
        QTRY_VERIFY(w.label(QStringLiteral("busy-") + kApp).startsWith(QStringLiteral("Installing")));
        QVERIFY(take(QStringLiteral("3-installing.png")));
        w.go = true;
        QTRY_VERIFY(w.button(choice(Choice::TryAgain)));
        QVERIFY(take(QStringLiteral("4-failed.png")));
        w.work.installs = [](const InstallRequest &, const std::function<void()> &) -> Work::Done { return Refused{Refusal::Older, QStringLiteral("0.2.0")}; };
        QVERIFY(w.click(choice(Choice::TryAgain)));
        QTRY_VERIFY(w.button(choice(Choice::InstallAnyway)));
        QVERIFY(take(QStringLiteral("5-question-older.png")));
        w.entry.set(QStringLiteral("0.1.1"));
        w.catalog.lookAgain(kApp);
        w.actions.askRemove(kApp);
        QTRY_VERIFY(w.button(choice(Choice::Start)));
        QVERIFY(take(QStringLiteral("6-question-remove.png")));

        OwnChannel channel;
        Shown later;
        later.entry.set(QStringLiteral("0.1.0"));
        QVERIFY(later.open(channel.dir.path()));
        QVERIFY(channel.goOffline() && later.refresh());
        later.actions.askInstall(kApp);
        QTest::qWait(1500);
        QVERIFY(later.window->grabWindow().save(QDir(folder).filePath(QStringLiteral("7-old-list.png"))));
        Shown offline;
        offline.entry.set(QStringLiteral("0.1.0"));
        QVERIFY(offline.open(channel.dir.path()));
        QTest::qWait(1500);
        QVERIFY(offline.window->grabWindow().save(QDir(folder).filePath(QStringLiteral("8-started-offline.png"))));
    }
};

QTEST_MAIN(TstWindow)
#include "tst_window.moc"
