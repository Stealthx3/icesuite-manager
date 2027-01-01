#include "actions.h"

#include <QThread>

#include <algorithm>
#include <utility>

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
    if (doing == Doing::Nothing && !m_closeNotice.isEmpty() && app == m_closeNoticeApp) {       // what it waited for is over
        m_closeNotice.clear();
        emit closeNoticeChanged();
    }
}

void Actions::dismiss(const QString &app)
{
    say(app, {});
    if (const auto tell = std::exchange(m_apps[app].later, {})) tell();
}

QString Actions::installedVersion(const QString &app) const
{
    const Inventory now = m_offers.installed(app);
    return now.entries.isEmpty() || now.entries.first().version.isEmpty() ? m_apps.value(app).version : now.entries.first().version;
}

void Actions::say(const QString &app, const Message &message, bool fromRecovery)
{
    App &a = m_apps[app];
    if (a.message.isEmpty() && message.isEmpty()) return;
    a.message = message;
    a.number = ++m_number;
    a.fromRecovery = fromRecovery;
    if (message.isEmpty()) m_messages.take(app);
    else m_messages.put(app, a.number, m_offers.name(app), message);
    emit messagesChanged();
}

Situation Actions::situation(const QString &app) const
{
    const App a = m_apps.value(app);
    return {m_offers.name(app), a.removing, m_offers.request(app, a.version).has_value(), a.failedRemovals, a.repairToRemove, a.install.release.version};
}

QVariant MessageList::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= m_rows.size()) return {};
    const Row &r = m_rows[index.row()];
    switch (role) {
    case AppRole: return r.app;
    case NumberRole: return r.number;
    case NameRole: return r.name;
    case TextRole: return r.message.text;
    case FolderRole: return r.message.folder;
    case ErrorRole: return r.message.isError;
    case CarefulRole: return r.message.isCareful;
    case OffersRole: {
        QVariantList offers;
        for (const Offer &o : r.message.offers) offers << QVariantMap{{QStringLiteral("choice"), int(o.choice)}, {QStringLiteral("label"), o.label}, {QStringLiteral("isNo"), o.choice == Choice::Dismiss}};
        return offers;
    }
    }
    return {};
}
QHash<int, QByteArray> MessageList::roleNames() const
{
    return {{AppRole, "app"}, {NumberRole, "number"}, {NameRole, "name"}, {TextRole, "text"}, {FolderRole, "folder"}, {OffersRole, "offers"},
            {ErrorRole, "isError"}, {CarefulRole, "isCareful"}};
}
void MessageList::put(const QString &app, int number, const QString &name, const Message &message)
{
    take(app);
    beginInsertRows({}, 0, 0);
    m_rows.prepend({app, number, name, message});
    endInsertRows();
}
void MessageList::take(const QString &app)
{
    for (int i = 0; i < m_rows.size(); ++i) {
        if (m_rows[i].app != app) continue;
        beginRemoveRows({}, i, i);
        m_rows.removeAt(i);
        endRemoveRows();
        return;
    }
}

QString Actions::busyText(const QString &app) const
{
    const App a = m_apps.value(app);
    const bool mayClose = m_work.mayClose();               // the window doesn't offer what it would refuse
    switch (a.doing) {
    case Doing::Nothing: return {};
    case Doing::Downloading: return tr("Downloading, %1%").arg(a.percent);
    case Doing::Installing: return !a.stillRunning ? tr("Installing…") : mayClose ? tr("Still installing. It is never stopped; you can wait or close this window.") : tr("Still installing. It is never stopped; please wait.");
    case Doing::Removing: return !a.stillRunning ? tr("Removing…") : mayClose ? tr("Still removing. It is never stopped; you can wait or close this window.") : tr("Still removing. It is never stopped; please wait.");
    case Doing::Forgetting: return tr("One moment…");
    }
    return {};
}
QString Actions::signOutReason() const
{
    QStringList installing, removing;
    for (auto it = m_apps.cbegin(); it != m_apps.cend(); ++it) {
        if (it->doing == Doing::Installing) installing << m_offers.name(it.key());
        if (it->doing == Doing::Removing) removing << m_offers.name(it.key());
    }
    return whyToStaySignedIn(installing, removing);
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
    const QString installed = installedVersion(app);
    const auto request = m_offers.request(app, repair ? installed : QString());
    a.removing = false;
    a.repairToRemove = what == Install::RepairToRemove;
    if (const auto no = m_work.refusedAtOnce()) { say(app, about(*no, situation(app))); return; }
    if (!request) { say(app, nothingOffered(m_offers.name(app), m_offers.listing(app))); return; }
    a.install = *request;
    a.install.personWantsRepair = repair;
    say(app, askToInstall(what, m_offers.name(app), request->release.version, installed, request->release.isSigned, m_offers.listAge ? m_offers.listAge() : ListAge{}));
}

void Actions::askRemove(const QString &app)
{
    App &a = m_apps[app];
    if (a.doing != Doing::Nothing || m_closing) return;
    a.removing = true;
    a.saysClosed = false;
    if (const auto no = m_work.refusedAtOnce()) { say(app, about(*no, situation(app))); return; }
    emit installedChanged(app);                                          // what is there now, not at the last refresh
    a.asked = m_offers.installed(app);
    say(app, askToRemove(m_offers.name(app), installedVersion(app)));
}

void Actions::choose(const QString &app, int number, int choice)
{
    App &a = m_apps[app];
    const auto chosen = Choice(choice);
    const auto &offers = a.message.offers;
    if (a.doing != Doing::Nothing || m_closing || number != a.number) return;
    if (std::none_of(offers.begin(), offers.end(), [&](const Offer &o) { return o.choice == chosen; })) return;
    const QString folder = a.message.folder;

    switch (chosen) {
    case Choice::OpenWindowsList: m_work.openWindowsList(); return;      // the message stays
    case Choice::OpenFolder: m_work.openFolder(folder); return;
    case Choice::Dismiss: dismiss(app); return;
    case Choice::Keep:
        if (a.removalWaits) forget(app);
        else dismiss(app);                                               // the record is gone already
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
        if (!a.removing) {
            // What the channel lists now, which may have been put right since. The yes was for that version only, signed or not as
            // the question said; and what an earlier run began had none here.
            const bool repair = a.install.personWantsRepair;
            const auto now = m_offers.request(app, repair ? a.install.release.version : QString());
            if (a.install.app.isEmpty() || !now || now->release.version != a.install.release.version || now->release.isSigned != a.install.release.isSigned) {
                if (repair) ask(app, a.repairToRemove ? Install::RepairToRemove : Install::Repair);
                else askInstall(app);
                return;
            }
            a.install = *now;
            a.install.personWantsRepair = repair;
        } else if (m_offers.installed(app).entries != a.asked.entries) {
            askRemove(app);                                              // not what the yes was for
            return;
        }
        // a new try: whatever the person agreed to was for the last one
        a.saysClosed = a.install.personSaysClosed = a.install.personGoesOn = a.install.personAskedForOlder = false;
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
    dismiss(app);
}

void Actions::startRemoval(const QString &app)
{
    set(app, Doing::Removing);
    onWorker([this, app, request = RemovalRequest{app, m_apps[app].saysClosed, m_apps[app].asked}] {
        const Work::Done done = m_work.remove(request, [this, app] { post([this, app] { m_apps[app].stillRunning = true; ++m_revision; emit progressChanged(); }); });
        post([this, app, done] { ended(app, done); });
    });
}

void Actions::forget(const QString &app)
{
    say(app, {});
    set(app, Doing::Forgetting);
    onWorker([this, app] {
        const auto no = m_work.forget(app);
        post([this, app, no] {
            set(app, Doing::Nothing);
            App &a = m_apps[app];
            if (!no) { a.removalWaits = false; a.failedRemovals = 0; a.later = {}; }
            else say(app, cantForget(m_offers.name(app), *no));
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
        if (!a.removing) a.asked = m_offers.installed(app);              // for a removal that it may offer to finish
        // a file that isn't right is fetched anew the next time
        if (no->why == Refusal::CheckFailed || no->why == Refusal::WrongApp || no->why == Refusal::WrongVersion) m_work.discard(a.install.downloadedFile);
        if (no->why == Refusal::Unfinished && m_looked && m_skipped.contains(app)) { say(app, notLookedAt(m_offers.name(app))); return; }
        if (no->why == Refusal::Unfinished && (!m_looked || m_waitedFor.contains(app))) {       // only recovery can say what became of it
            a.later = {};                                                // at most that it still runs, which is said here
            say(app, m_stillRunning.contains(app) ? stillThere(m_offers.name(app)) : notCheckedYet(m_offers.name(app)), true);
            recover();
            return;
        }
        say(app, about(*no, situation(app)));
        return;
    }
    const Outcome &o = std::get<Outcome>(done);
    a.later = {};                                                        // older than this. A refusal changed nothing
    if (o.kind == Record::Kind::Install) m_work.discard(a.install.downloadedFile);
    else if (o.result == Result::NotRemoved || o.result == Result::RemovalUnfinished || o.result == Result::EntryLeft) ++a.failedRemovals;
    came(app, o);
    a.repairToRemove = false;
}

void Actions::came(const QString &app, const Outcome &o, bool fromRecovery)
{
    App &a = m_apps[app];
    a.removing = o.kind == Record::Kind::Removal;
    a.removalWaits = o.removalWaits || (a.removing && o.result == Result::CantCheck);
    if (a.removing) a.asked = m_offers.installed(app);                   // finishing it, or trying again, is for this
    if (!o.version.isEmpty()) a.version = o.version;
    if (o.result == Result::Installed || o.result == Result::InstalledRestartNeeded || o.result == Result::Removed || o.result == Result::RemovedFilesLeft)
        a.failedRemovals = 0;
    if (o.result == Result::CantCheck) { m_cantTell = app; m_cantTellRemoving = a.removing; }
    say(app, about(o, situation(app)), fromRecovery);
}

// What the person began comes first, and so does a message that waits for an answer. It is told when that is gone.
void Actions::recovered(const QString &app, std::function<void()> tell)
{
    App &a = m_apps[app];
    if (a.doing != Doing::Nothing || (!a.message.isEmpty() && !a.fromRecovery)) a.later = std::move(tell);
    else tell();
}

void Actions::recover()
{
    if (std::exchange(m_recovering, true)) return;
    onWorker([this] {
        const auto tell = [this](const QString &app, std::function<void()> f) { post([this, app, f] { m_waitedFor.remove(app); recovered(app, f); }); };
        RecoveryNews news;
        news.settled = [this, tell](const Outcome &o) { tell(o.app, [this, o] { m_apps[o.app].install = {}; emit installedChanged(o.app); came(o.app, o, true); }); };
        news.unresolved = [this, tell](const Unresolved &u) { tell(u.app, [this, u] { say(u.app, about(u, m_offers.name(u.app)), true); }); };
        news.stillRunning = [this](const QString &app) { post([this, app] { m_stillRunning.insert(app); recovered(app, [this, app] { say(app, stillThere(m_offers.name(app)), true); }); }); };
        news.looked = [this](const QStringList &skipped, const QStringList &waitedFor) {
            post([this, skipped, waitedFor] { m_looked = true; m_skipped = {skipped.begin(), skipped.end()}; m_waitedFor = {waitedFor.begin(), waitedFor.end()}; });
        };
        m_work.recover(news);
        post([this] { m_looked = true; m_waitedFor.clear(); });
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
        m_closeNoticeApp = app;
        emit closeNoticeChanged();
        return false;
    }
    m_closing = true;
    m_work.stopWaiting();
    return true;
}
