#include "actions.h"

#include <QThread>

#include <algorithm>

using namespace icesuite;

Actions::Actions(Work &work, Offers offers, QObject *parent) : QObject(parent), m_work(work), m_offers(std::move(offers)) {}

Actions::~Actions()
{
    m_closing = true;
    m_work.stopWaiting();
    for (auto it = m_apps.cbegin(); it != m_apps.cend(); ++it)
        if (it->doing == Doing::Downloading) m_work.stopFetching(it.key());
    for (QThread *t : std::as_const(m_threads)) { t->wait(); delete t; }
}

void Actions::onWorker(std::function<void()> job)
{
    QThread *t = QThread::create(std::move(job));
    m_threads << t;
    connect(t, &QThread::finished, this, [this, t] { m_threads.removeOne(t); t->deleteLater(); });
    t->start();
}
// From a worker. The destructor waits for every worker, so this object is there; what comes after it is dropped with it.
void Actions::post(std::function<void()> onWindow) { QMetaObject::invokeMethod(this, std::move(onWindow), Qt::QueuedConnection); }

void Actions::set(const QString &app, Doing doing)
{
    App &a = m_apps[app];
    a.doing = doing;
    a.stillRunning = false;
    a.percent = 0;
    ++m_revision;
    emit progressChanged();
}

void Actions::say(const QString &app, const Message &message)
{
    App &a = m_apps[app];
    if (a.message.isEmpty() && message.isEmpty()) return;
    a.message = message;
    m_order.removeOne(app);
    if (!message.isEmpty()) m_order.prepend(app);
    emit messagesChanged();
}

Situation Actions::situation(const QString &app) const
{
    const App a = m_apps.value(app);
    return {m_offers.name(app), a.removing, m_offers.request(app, a.version).has_value(), a.failedRemovals, a.repairToRemove};
}

QVariantList Actions::messages() const
{
    QVariantList all;
    for (const QString &app : m_order) {
        const Message m = m_apps.value(app).message;
        QVariantList offers;
        for (const Offer &o : m.offers) offers << QVariantMap{{QStringLiteral("choice"), int(o.choice)}, {QStringLiteral("label"), o.label}};
        all << QVariantMap{{QStringLiteral("app"), app}, {QStringLiteral("name"), m_offers.name(app)}, {QStringLiteral("text"), m.text},
                           {QStringLiteral("folder"), m.folder}, {QStringLiteral("offers"), offers}};
    }
    return all;
}

QString Actions::busyText(const QString &app) const
{
    const App a = m_apps.value(app);
    switch (a.doing) {
    case Doing::Nothing: return {};
    case Doing::Downloading: return tr("Downloading, %1%").arg(a.percent);
    case Doing::Installing: return a.stillRunning ? tr("Still installing. It is never stopped; you can wait or close this window.") : tr("Installing…");
    case Doing::Removing: return a.stillRunning ? tr("Still removing. It is never stopped; you can wait or close this window.") : tr("Removing…");
    case Doing::Forgetting: return tr("One moment…");
    }
    return {};
}
bool Actions::isDownloading(const QString &app) const { return m_apps.value(app).doing == Doing::Downloading; }

void Actions::askInstall(const QString &app)
{
    const Inventory now = m_offers.installed(app);
    ask(app, now.isKnown() && now.entries.isEmpty() ? Install::New : Install::Update);
}
void Actions::askRepair(const QString &app) { ask(app, Install::Repair); }

// Every install begins here, so every one begins without an answer from before.
void Actions::ask(const QString &app, Install what)
{
    App &a = m_apps[app];
    if (a.doing != Doing::Nothing || m_closing) return;
    const bool repair = what == Install::Repair || what == Install::RepairToRemove;
    QString wanted;
    if (repair) {
        const Inventory now = m_offers.installed(app);
        wanted = now.entries.isEmpty() || now.entries.first().version.isEmpty() ? a.version : now.entries.first().version;
    }
    const auto request = m_offers.request(app, wanted);
    a.removing = false;
    a.repairToRemove = what == Install::RepairToRemove;
    if (!request) { say(app, nothingOffered(m_offers.name(app))); return; }
    a.install = *request;
    a.install.personWantsRepair = repair;
    const QString gone = repair && !wanted.isEmpty() && request->release.version != wanted ? wanted : QString();
    say(app, askToInstall(what, m_offers.name(app), request->release.version, gone));
}

void Actions::askRemove(const QString &app)
{
    App &a = m_apps[app];
    if (a.doing != Doing::Nothing || m_closing) return;
    a.removing = true;
    a.saysClosed = false;
    say(app, askToRemove(m_offers.name(app)));
}

void Actions::choose(const QString &app, int choice)
{
    App &a = m_apps[app];
    const auto chosen = Choice(choice);
    const auto &offers = a.message.offers;
    if (a.doing != Doing::Nothing || m_closing) return;
    if (std::none_of(offers.begin(), offers.end(), [&](const Offer &o) { return o.choice == chosen; })) return;
    const QString folder = a.message.folder;

    switch (chosen) {
    case Choice::OpenWindowsList: m_work.openWindowsList(); return;      // the message stays
    case Choice::OpenFolder: m_work.openFolder(folder); return;
    case Choice::Dismiss: say(app, {}); return;
    case Choice::Keep:
        if (a.removalWaits) forget(app);
        else say(app, {});                                               // the record is gone already
        return;
    case Choice::Forget: forget(app); return;
    // A repair is offered when a removal didn't work, and otherwise when an install was interrupted.
    case Choice::Repair: ask(app, a.removing || a.removalWaits ? Install::RepairToRemove : Install::Repair); return;
    case Choice::Remove: askRemove(app); return;
    case Choice::FinishRemoval:
        a.removing = true;
        a.saysClosed = false;
        break;
    case Choice::TryAgain:
        if (!a.removing && a.install.app.isEmpty()) { askInstall(app); return; }      // an earlier run's install: ask anew
        // a new try: the person says again that it is closed, and that it may go on
        a.saysClosed = a.install.personSaysClosed = a.install.personGoesOn = false;
        break;
    case Choice::SaysClosed: (a.removing ? a.saysClosed : a.install.personSaysClosed) = true; break;
    case Choice::GoOn: a.install.personGoesOn = true; break;
    case Choice::InstallAnyway: a.install.personAskedForOlder = true; break;
    case Choice::Start: break;
    }
    say(app, {});
    if (a.removing) startRemoval(app);
    else startInstall(app);
}

void Actions::startInstall(const QString &app)
{
    set(app, Doing::Downloading);
    m_work.fetch(m_apps[app].install,
        [this, app](qint64 received) {
            App &a = m_apps[app];
            const int percent = a.install.installer.size > 0 ? int(received * 100 / a.install.installer.size) : 0;
            if (percent == a.percent) return;
            a.percent = percent;
            ++m_revision;
            emit progressChanged();
        },
        [this, app](const QString &path, const QString &error) {
            App &a = m_apps[app];
            if (a.doing != Doing::Downloading || m_closing) return;
            if (path.isEmpty()) {
                set(app, Doing::Nothing);
                say(app, cantDownload(m_offers.name(app), error));
                return;
            }
            a.install.downloadedFile = path;
            set(app, Doing::Installing);
            onWorker([this, app, request = a.install] {
                const Work::Done done = m_work.install(request, [this, app] { post([this, app] { m_apps[app].stillRunning = true; ++m_revision; emit progressChanged(); }); });
                post([this, app, done] { ended(app, done); });
            });
        });
}

void Actions::cancelDownload(const QString &app)
{
    if (!isDownloading(app)) return;
    m_work.stopFetching(app);
    set(app, Doing::Nothing);
}

void Actions::startRemoval(const QString &app)
{
    set(app, Doing::Removing);
    onWorker([this, app, request = RemovalRequest{app, m_apps[app].saysClosed}] {
        const Work::Done done = m_work.remove(request, [this, app] { post([this, app] { m_apps[app].stillRunning = true; ++m_revision; emit progressChanged(); }); });
        post([this, app, done] { ended(app, done); });
    });
}

void Actions::forget(const QString &app)
{
    say(app, {});
    set(app, Doing::Forgetting);
    onWorker([this, app] {
        const bool forgotten = m_work.forget(app);
        post([this, app, forgotten] {
            set(app, Doing::Nothing);
            App &a = m_apps[app];
            if (forgotten) { a.removalWaits = false; a.failedRemovals = 0; }
            else say(app, cantForget(m_offers.name(app)));
        });
    });
}

void Actions::ended(const QString &app, const Work::Done &done)
{
    set(app, Doing::Nothing);
    App &a = m_apps[app];
    emit installedChanged(app);                                          // first: what is said depends on it
    if (const auto *no = std::get_if<Refused>(&done)) {
        a.removalWaits = no->removalWaits;
        // a file that isn't right is fetched anew the next time
        if (no->why == Refusal::CheckFailed || no->why == Refusal::WrongApp || no->why == Refusal::WrongVersion) m_work.discard(a.install.downloadedFile);
        say(app, about(*no, situation(app)));
        return;
    }
    const Outcome &o = std::get<Outcome>(done);
    if (o.kind == Record::Kind::Install) m_work.discard(a.install.downloadedFile);
    else if (o.result == Result::NotRemoved || o.result == Result::RemovalUnfinished || o.result == Result::EntryLeft) ++a.failedRemovals;
    came(app, o);
    a.repairToRemove = false;
}

void Actions::came(const QString &app, const Outcome &o)
{
    App &a = m_apps[app];
    a.removing = o.kind == Record::Kind::Removal;
    a.removalWaits = o.removalWaits || (a.removing && o.result == Result::CantCheck);
    if (!o.version.isEmpty()) a.version = o.version;
    if (o.result == Result::Installed || o.result == Result::InstalledRestartNeeded || o.result == Result::Removed || o.result == Result::RemovedFilesLeft)
        a.failedRemovals = 0;
    if (o.result == Result::CantCheck) { m_cantTell = app; m_cantTellRemoving = a.removing; }
    say(app, about(o, situation(app)));
}

void Actions::recover()
{
    onWorker([this] {
        // The person may have begun something with an app meanwhile. Then that comes first, and its checks find the record.
        const auto tell = [this](const QString &app, std::function<void()> f) {
            post([this, app, f] { if (m_apps[app].doing == Doing::Nothing) f(); });
        };
        RecoveryNews news;
        news.settled = [this, tell](const Outcome &o) { tell(o.app, [this, o] { m_apps[o.app].install = {}; emit installedChanged(o.app); came(o.app, o); }); };
        news.unresolved = [this, tell](const Unresolved &u) { tell(u.app, [this, u] { say(u.app, about(u, m_offers.name(u.app))); }); };
        news.stillRunning = [this, tell](const QString &app) { tell(app, [this, app] { say(app, stillThere(m_offers.name(app))); }); };
        m_work.recover(news);
    });
}

bool Actions::mayClose()
{
    if (!m_work.mayClose()) {
        QString app = m_cantTell;
        bool cantTell = true, removing = m_cantTellRemoving;
        for (auto it = m_apps.cbegin(); it != m_apps.cend(); ++it)
            if (it->doing == Doing::Installing || it->doing == Doing::Removing) { app = it.key(); cantTell = false; removing = it->doing == Doing::Removing; }
        m_closeNotice = whyTheWindowStays(m_offers.name(app), cantTell, removing);
        emit closeNoticeChanged();
        return false;
    }
    m_closing = true;
    m_work.stopWaiting();
    return true;
}
