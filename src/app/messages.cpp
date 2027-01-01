#include "messages.h"

#include <QCoreApplication>

using namespace icesuite;

namespace {

QString tr(const char *text) { return QCoreApplication::translate("Messages", text); }

Offer offer(Choice c)
{
    switch (c) {
    case Choice::Start: return {c, tr("Yes")};
    case Choice::Dismiss: return {c, tr("Close")};
    case Choice::TryAgain: return {c, tr("Try again")};
    case Choice::SaysClosed: return {c, tr("It's closed")};
    case Choice::GoOn: return {c, tr("Install anyway")};
    case Choice::InstallAnyway: return {c, tr("Install this version")};
    case Choice::Repair: return {c, tr("Repair")};
    case Choice::Remove: return {c, tr("Remove")};
    case Choice::FinishRemoval: return {c, tr("Finish removing")};
    case Choice::Keep: return {c, tr("Keep")};
    case Choice::Forget: return {c, tr("Forget it")};
    case Choice::OpenWindowsList: return {c, tr("Open Windows' list of apps")};
    case Choice::OpenFolder: return {c, tr("Open the folder")};
    }
    return {c, {}};
}
Message say(const QString &text, std::initializer_list<Choice> choices = {}, const QString &folder = {})
{
    Message m{text, folder, {}};
    for (const Choice c : choices) m.offers << offer(c);
    m.offers << offer(Choice::Dismiss);
    return m;
}
void add(Message &m, Choice c) { m.offers.insert(m.offers.size() - 1, offer(c)); }      // before "Close"
// Without a version to put back, Windows' own list is what remains.
void addRepair(Message &m, const Situation &at) { add(m, at.canRepair ? Choice::Repair : Choice::OpenWindowsList); }
void addForget(Message &m)
{
    m.text += u'\n' + tr("If nothing else helps, IceSuite Manager can forget this. Files that are left then stay where they are.");
    add(m, Choice::Forget);
}

Message removalUnfinished(const Situation &at, const QString &folder, bool forEveryone)
{
    if (forEveryone) {
        // neither finishing nor a repair works beside that install
        Message m = say(tr("An earlier removal of %1 wasn't finished, and %1 is now installed for everyone on this PC. So IceSuite "
                           "Manager can't finish it. You can have it forgotten: files that are left then stay where they are.").arg(at.name), {}, folder);
        add(m, Choice::Forget);
        add(m, Choice::OpenWindowsList);
        return m;
    }
    Message m = say(tr("Removing %1 wasn't finished.").arg(at.name), {}, folder);
    if (at.failedRemovals < kTriesToRemove) add(m, Choice::FinishRemoval);
    if (at.canRepair) add(m, Choice::Repair);       // without Windows' entry, its list wouldn't help
    if (at.failedRemovals >= kTriesToRemove || !at.canRepair) addForget(m);
    return m;
}
Message keepOrRemove(const Situation &at, const QString &folder)
{
    Message m{tr("%1 is complete again. Remove it, or keep it?").arg(at.name), folder, {offer(Choice::Remove), offer(Choice::Keep)}};
    return m;
}

} // namespace

namespace {
Message textFor(const Refused &no, const Situation &at)
{
    const QString &n = at.name;
    // What helps when the app itself can't be removed: a repair, and for an old removal without Windows' entry, forgetting it.
    const auto repairOr = [&](Message m, bool windowsList) {
        if (at.canRepair) add(m, Choice::Repair);
        if (windowsList && !no.removalWaits) add(m, Choice::OpenWindowsList);
        m.folder = no.oldFolder;
        if (no.removalWaits) addForget(m);
        return m;
    };
    switch (no.why) {
    case Refusal::AllUsers: return say(tr("IceSuite Manager can't install apps for everyone on this PC yet."));
    case Refusal::StartedElevated: return say(tr("IceSuite Manager runs as administrator. Close IceSuite Manager and start it normally."));
    case Refusal::AlwaysElevated:
        if (at.removing) return say(tr("On this PC every program runs as administrator, so IceSuite Manager can't remove apps safely. You can use Windows' own list of apps."), {Choice::OpenWindowsList});
        return say(tr("On this PC every program runs as administrator, so IceSuite Manager can't install apps safely. You can download the app from its GitHub page and install it yourself."));
    case Refusal::NotInstallable: return say(tr("%1 can't be installed: the channel doesn't say how.").arg(n));
    case Refusal::Busy: return say(tr("Another install or removal of %1 is going on. Try again when it's done.").arg(n), {Choice::TryAgain});
    case Refusal::Unfinished: return say(tr("An earlier install or removal of %1 couldn't be checked yet. Restart your PC, then open IceSuite Manager again.").arg(n));
    case Refusal::RemovalUnfinished: return removalUnfinished(at, no.oldFolder, false);
    case Refusal::AppIsBack: return keepOrRemove(at, no.oldFolder);
    case Refusal::RestartFirst: return say(tr("At the next restart Windows deletes or replaces files of %1. Restart your PC before installing it.").arg(n), {Choice::GoOn});
    case Refusal::CantReadInstalled: return say(tr("Windows' list of installed apps couldn't be read. Try again later."), {Choice::TryAgain});
    case Refusal::InstalledForAll:
        if (no.removalWaits) return removalUnfinished(at, no.oldFolder, true);
        return say(tr("%1 is installed for everyone on this PC. IceSuite Manager can't change that; Windows' own list of apps can remove it.").arg(n), {Choice::OpenWindowsList});
    case Refusal::AppIsOpen: return say(tr("%1 is open (%2). Close it, then try again.").arg(n, oneLine(no.detail, 200)), {Choice::TryAgain});
    case Refusal::CantTellIfOpen:
        return say(tr("Windows can't say whether %1 is open. Someone else who is signed in on this PC may be using it. Is it closed?").arg(n), {Choice::SaysClosed});
    case Refusal::Older: {
        const QString offered = tr("The version offered here is %1.").arg(at.offered);
        Message m = no.detail.isEmpty()
            ? say(tr("%1 is installed, but its version can't be told. It may be newer.").arg(n) + u' ' + offered)
            : say(tr("Version %2 of %1 is installed.").arg(n, oneLine(no.detail, 40)) + u' ' + offered + u' ' + tr("It is older, or the two can't be compared."));
        m.offers.prepend({Choice::InstallAnyway, tr("Install %1").arg(at.offered)});
        return m;
    }
    case Refusal::FolderFailed: return say(tr("The installer of %1 couldn't be prepared on this PC. Is there enough free space? Nothing was started.").arg(n), {Choice::TryAgain});
    case Refusal::CheckFailed: return say(tr("The downloaded file for %1 isn't what the channel promises, so it wasn't started.").arg(n), {Choice::TryAgain});
    case Refusal::SignatureWithdrawn: return say(tr("The signature of the installer of %1 was withdrawn, so it can't be trusted any more. It wasn't started.").arg(n));
    case Refusal::CheckNotCompleted: return say(tr("The safety check for %1 couldn't be completed, so it wasn't started. Is your PC's date right? If it is, this network may be blocking the check: try again on another network, or later.").arg(n), {Choice::TryAgain});
    case Refusal::WrongApp: return say(tr("The downloaded file isn't the installer of %1, so it wasn't started.").arg(n), {Choice::TryAgain});
    case Refusal::WrongVersion: return say(tr("The downloaded installer of %1 has another version than the channel says, so it wasn't started.").arg(n), {Choice::TryAgain});
    case Refusal::Changed: return say(tr("Something about %1 changed meanwhile. Nothing was started.").arg(n), {Choice::TryAgain});
    case Refusal::NeedsElevation:
        if (at.removing) return repairOr(say(tr("Windows wants administrator rights to remove %1, which IceSuite Manager doesn't use. Nothing was started.").arg(n)), true);
        return say(tr("Windows wants administrator rights to install %1, which IceSuite Manager doesn't use. Nothing was started.").arg(n));
    case Refusal::NotStarted:
        if (at.removing) return repairOr(say(tr("The uninstaller of %1 couldn't be started.").arg(n), {Choice::TryAgain}), true);
        return say(tr("The installer of %1 couldn't be started.").arg(n), {Choice::TryAgain});
    case Refusal::Closing: return {};
    case Refusal::ThisManager: return say(tr("IceSuite Manager can't remove itself. Windows' own list of apps can."), {Choice::OpenWindowsList});
    case Refusal::NotInstalled: return say(tr("%1 isn't installed for you.").arg(n));
    case Refusal::StrangeUninstaller: return repairOr(say(tr("Windows' entry for %1 doesn't name its own uninstaller, so IceSuite Manager can't remove it.").arg(n)), true);
    case Refusal::UninstallerMissing: return repairOr(say(tr("Parts of %1 that are needed to remove it are missing.").arg(n)), !at.canRepair);
    case Refusal::UninstallerBusy: return say(tr("Another program is using the uninstaller of %1. Try again in a moment.").arg(n), {Choice::TryAgain});
    case Refusal::FolderNotAllowed: return repairOr(say(tr("IceSuite Manager can't be sure that only %1 would be deleted, so it doesn't remove it.").arg(n)), true);
    }
    return {};
}

// Something went wrong. The others are questions, or only need a step or a moment.
bool isError(Refusal why)
{
    switch (why) {
    case Refusal::AllUsers:
    case Refusal::Busy:
    case Refusal::RemovalUnfinished:
    case Refusal::AppIsBack:
    case Refusal::RestartFirst:
    case Refusal::InstalledForAll:
    case Refusal::AppIsOpen:
    case Refusal::CantTellIfOpen:
    case Refusal::Older:
    case Refusal::Closing:
    case Refusal::ThisManager:
    case Refusal::NotInstalled:
    case Refusal::UninstallerBusy: return false;
    default: return true;
    }
}
bool isError(Result result)
{
    switch (result) {
    case Result::NotInstalled:
    case Result::InstalledForAllUsers:
    case Result::Failed:
    case Result::CantCheck:
    case Result::NotRemoved:
    case Result::EntryLeft: return true;
    default: return false;
    }
}

Message textFor(const Outcome &o, const Situation &at)
{
    const QString &n = at.name;
    const auto withRestart = [&](QString text) {
        return o.restart ? text + u' ' + tr("Restart your PC, then repair %1.").arg(n) : text;
    };
    switch (o.result) {
    case Result::Installed:
    case Result::InstalledRestartNeeded:
    case Result::SeemsInstalled: {
        QString text = o.result == Result::Installed ? tr("%1 %2 is installed.").arg(n, oneLine(o.version, 40))
            : o.result == Result::InstalledRestartNeeded ? tr("%1 %2 is installed. Restart your PC to finish.").arg(n, oneLine(o.version, 40))
                                                         : tr("%1 seems to be installed, but the install was interrupted.").arg(n);
        if (o.result != Result::InstalledRestartNeeded) text = withRestart(text);
        if (o.result != Result::SeemsInstalled && (o.removalWaits || at.repairedToRemove)) {
            Message m = keepOrRemove(at, o.oldFolder);
            m.text = text + u'\n' + tr("Remove it now, or keep it?");
            return m;
        }
        Message m = say(text, {}, o.oldFolder);
        if (o.result == Result::SeemsInstalled) addRepair(m, at);
        return m;
    }
    case Result::RestartFirst: return say(tr("Windows needs a restart before %1 can be installed. Restart, then try again.").arg(n));
    case Result::NotInstalled: return say(tr("The installer finished, but %1 isn't there as expected.").arg(n), {Choice::TryAgain});
    case Result::InstalledForAllUsers:
        return say(tr("%1 was installed for everyone on this PC, not only for you. To undo it, open Installed apps in Windows Settings, choose %1, then Uninstall. Windows will ask for permission.").arg(n), {Choice::OpenWindowsList});
    case Result::Failed: {
        Message m = say(o.exitCode ? tr("The install of %1 didn't finish (code %2).").arg(n, QString::number(*o.exitCode)) : tr("The install of %1 didn't finish.").arg(n), {Choice::TryAgain});
        return m;
    }
    case Result::CantCheck: {
        if (o.kind == Record::Kind::Install)
            return say(tr("The result of installing %1 couldn't be checked. Restart your PC, then open IceSuite Manager again.").arg(n));
        Message m = say(tr("It couldn't be checked whether %1 was removed. Restart your PC, then open IceSuite Manager again.").arg(n), {}, o.oldFolder);
        addForget(m);
        return m;
    }
    case Result::Interrupted: {
        Message m = say(tr("The install of %1 was interrupted. Install it again?").arg(n));
        if (at.canRepair) add(m, Choice::Repair);
        return m;
    }
    case Result::Removed:
        return say(o.forEveryone ? tr("%1 was removed for you. It is still installed for everyone on this PC.").arg(n) : tr("%1 was removed.").arg(n));
    case Result::RemovedFilesLeft: {
        QString text = o.forEveryone ? tr("%1 was removed for you. It is still installed for everyone on this PC.").arg(n) : tr("%1 was removed.").arg(n);
        text += u' ' + tr("Some files are left in its folder.");
        if (o.restart) text += u' ' + tr("A restart of your PC may delete the rest.");
        Message m = say(text, {}, o.oldFolder);
        if (!o.oldFolder.isEmpty()) add(m, Choice::OpenFolder);
        return m;
    }
    case Result::NotRemoved: {
        Message m = say(tr("%1 wasn't removed completely. Some of its files may be gone.").arg(n));
        if (at.failedRemovals < kTriesToRemove) add(m, Choice::FinishRemoval);
        addRepair(m, at);
        return m;
    }
    case Result::EntryLeft: {
        Message m = say(tr("Windows still lists %1, but its uninstaller is gone.").arg(n));
        addRepair(m, at);
        return m;
    }
    case Result::RemovalUnfinished: return removalUnfinished(at, o.oldFolder, o.forEveryone);
    case Result::InstalledAgain:
        if (o.oldFolder.isEmpty()) return {};
        return say(tr("%1 was installed again in another folder. Files of the old one may still be there.").arg(n), {Choice::OpenFolder}, o.oldFolder);
    case Result::KeepOrRemove: return keepOrRemove(at, o.oldFolder);
    }
    return {};
}

Message error(Message m) { m.isError = true; return m; }
} // namespace

Message about(const Refused &no, const Situation &at)
{
    Message m = textFor(no, at);
    m.isError = isError(no.why);
    m.isCareful = no.why == Refusal::Older;
    return m;
}
Message about(const Outcome &o, const Situation &at)
{
    Message m = textFor(o, at);
    m.isError = isError(o.result);
    return m;
}

Message about(const Unresolved &u, const QString &name)
{
    if (u.why == Unresolved::NewerManager)
        return error(say(tr("A newer IceSuite Manager started an install or removal of %1. Update IceSuite Manager to finish it.").arg(name)));
    return error(say(tr("An earlier install or removal of %1 couldn't be checked. Restart your PC, then open IceSuite Manager again.").arg(name)));
}

Message askToInstall(Install what, const QString &name, const QString &version, const QString &there, bool isSigned, const ListAge &age)
{
    const QString installed = oneLine(there, 40);          // any program of this user can write in Windows' list
    QString text;
    const bool repair = what == Install::Repair || what == Install::RepairToRemove;
    switch (what) {
    case Install::New: text = tr("Install %1 %2?").arg(name, version); break;
    case Install::Update: text = installed.isEmpty() ? tr("Update %1 to %2?").arg(name, version) : tr("Update %1 from %2 to %3?").arg(name, installed, version); break;
    case Install::Repair: text = tr("Install %1 %2 again to repair it?").arg(name, version); break;
    case Install::RepairToRemove: text = tr("Parts of %1 are missing. IceSuite Manager can install version %2 again and then remove it properly.").arg(name, version); break;
    }
    if (repair && !installed.isEmpty() && installed != version)
        text += u'\n' + tr("The channel no longer has version %1, so version %2 is installed.").arg(installed, version);
    if (!isSigned) text += u'\n' + tr("The app isn't signed yet: IceSuite Manager can check that the file is the one the channel lists, but not who made it.");
    if (!age.since.isEmpty())
        text += u'\n' + (age.couldNotRefresh ? tr("This list is from %1 and couldn't be refreshed, so there may be a newer version.")
                                             : tr("This list is from %1, so there may be a newer version.")).arg(age.since);
    text += u'\n' + tr("Windows should not ask you for permission during this install. If it does, choose No.");
    return {text, {}, {{Choice::Start, what == Install::Update ? tr("Update") : what == Install::New ? tr("Install") : tr("Repair")}, {Choice::Dismiss, tr("Cancel")}}};
}
Message askToRemove(const QString &name, const QString &there)
{
    const QString installed = oneLine(there, 40);
    Message m{(installed.isEmpty() ? tr("Remove %1 (its version isn't known)?").arg(name) : tr("Remove %1 %2?").arg(name, installed)) + u' '
                + tr("Everything in its folder may be deleted, including files you put there. Settings kept elsewhere may stay on this PC.\n"
                     "If Windows asks for administrator rights, answer No. Removing this app doesn't need them."),
            {}, {{Choice::Start, tr("Remove")}, {Choice::Dismiss, tr("Cancel")}}};
    m.isCareful = true;
    return m;
}
Message stillThere(const QString &name) { return say(tr("An earlier install or removal of %1 is still running. IceSuite Manager waits for it and never stops it.").arg(name)); }
Message notCheckedYet(const QString &name) { return say(tr("An earlier install or removal of %1 is still being checked. Nothing was started. Try again in a moment.").arg(name), {Choice::TryAgain}); }
Message notLookedAt(const QString &name) { return error(say(tr("An earlier install or removal of %1 couldn't be checked, because another one was going on. Close IceSuite Manager and open it again.").arg(name))); }
Message cantForget(const QString &name, const Refused &no)
{
    switch (no.why) {
    case Refusal::StartedElevated:
    case Refusal::AlwaysElevated: return about(no, {name, true});
    case Refusal::Busy: return say(tr("This can't be forgotten now, because another install or removal of %1 is going on. Try again when it's done.").arg(name), {Choice::Forget});
    default: return error(say(tr("This can't be forgotten now, because the uninstaller of %1 may still be running. Restart your PC, then open IceSuite Manager again.").arg(name)));
    }
}
Message cantDownload(const QString &name, const QString &reason) { return error(say(tr("%1 couldn't be downloaded: %2").arg(name, reason), {Choice::TryAgain})); }
Message nothingOffered(const QString &name, Listing listing)
{
    switch (listing) {
    case Listing::Loading: return say(tr("The channel's list is still loading. Try %1 again in a moment.").arg(name));
    case Listing::Unreachable: return error(say(tr("The channel's list couldn't be read, so IceSuite Manager doesn't know which version of %1 it offers. Check your connection, then choose Refresh.").arg(name)));
    case Listing::Known: break;
    }
    return say(tr("The channel has no version of %1 that can be installed here.").arg(name), {Choice::OpenWindowsList});
}
QString whyTheWindowStays(const QString &name, bool cantTell, bool removing)
{
    if (cantTell)
        return (removing ? tr("IceSuite Manager can't tell whether %1 is still being removed.") : tr("IceSuite Manager can't tell whether %1 is still being installed.")).arg(name)
            + u' ' + tr("Closing it now could stop that halfway. If nothing has happened for a while, restart your PC.");
    return (removing ? tr("%1 is being removed.") : tr("%1 is being installed.")).arg(name) + u' ' + tr("Closing IceSuite Manager now would stop that halfway. Wait until it's done.");
}
QString whyToStaySignedIn(const QStringList &installing, const QStringList &removing)
{
    const qsizetype all = installing.size() + removing.size();
    if (all == 0) return {};
    const QString what = all > 1 ? tr("Installing or removing %1 apps.").arg(all)
        : installing.isEmpty() ? tr("Removing %1.").arg(removing.first().left(60)) : tr("Installing %1.").arg(installing.first().left(60));
    return what + u' ' + tr("If you go on, this can stop halfway. Open IceSuite Manager afterwards: it then says what to do.");
}
