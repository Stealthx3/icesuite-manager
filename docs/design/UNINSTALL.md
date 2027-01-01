# Design: uninstalling one app

Status: **agreed by the coordinating session on 31 Dec 2026** (the owner may overrule), after two security reads. The
core is built in `src/core/removal.*`; the window calls it through `src/app/actions.*`. It builds on [RUNNER.md](RUNNER.md). **(measure)** marks what isn't known yet: a CI test must show it before the code
relies on it.

## 1. What it does
The manager runs the app's own Inno Setup uninstaller with the person's normal rights, and then looks at what is left.
It never deletes an app's files or edits Windows' list itself. Only per-user installs of apps in our catalog.

## 2. Refused before anything runs
Every refusal names a way out: **repair** (install again, then remove) or **Windows' own app list**.

| Refused when | Way out |
|---|---|
| The manager runs as administrator | start it normally |
| The app is installed for all users, or both ways | Windows' list |
| It is the manager itself | Windows' list |
| Windows' list can't be read | try again later |
| Another install or uninstall of this app is running or not sorted out | wait, or restart the PC |
| The app is open | close it |
| It can't be told whether it is open | the person confirms it is closed, as for installing |
| The entry's command isn't exactly one quoted path to `unins<digits>.exe` | repair, or Windows' list |
| The uninstaller is missing, or the `.dat` of the same name beside it is missing or empty | repair |
| The uninstaller is signed, and the `.msg` of the same name beside it is missing or empty: it can't run without | repair |
| The folder fails the rules below | Windows' list |

`QuietUninstallString` is ignored.

**An empty `.dat` is a missing one, everywhere on this page.** Inno empties it, then deletes it, then deletes the `.exe`. An
install that broke off can leave an empty one too.

**Path rules.** Real paths come from open handles and are compared ignoring case.
- The uninstaller must lie directly in the entry's InstallLocation.
- Neither the folder, the `.exe` nor the `.dat` may be a link.
- The folder must be on a local drive. It must not be a drive root, the profile or a folder above it, Windows, Program
  Files, `%LOCALAPPDATA%\Programs`, the shared `IceSuite` folder, or a folder that holds another listed app's folder. The same
  goes for anything above one of these, and for anything inside Windows' own folder.

## 3. What the person is asked
"Remove *App*? Everything in its folder may be deleted, including files you put there. Settings kept elsewhere may stay on
this PC."

Before the start, as for installing: "If Windows asks for administrator rights, answer No. Removing this app doesn't need
them." The `.dat` can make the uninstaller ask, and the user's programs can change it. The manager never calls the
uninstaller verified: it runs with the person's own rights, so it can do nothing that a program of theirs couldn't already.

## 4. Running it
1. Take the app's lock. Make a private run folder, which becomes the uninstaller's TEMP. The working folder is the system
   folder, as for installing: any other would get in the way of its own clean-up.
2. Read the entry again and repeat every check in section 2, holding the `.exe` and `.dat` open.
3. Start it paused in the job with `/VERYSILENT /SUPPRESSMSGBOXES /NORESTART` and nothing else.
4. **While it is paused, write the record**: kind `removal`, app, version, the entry as it was, the uninstaller's real
   path (folder and `.dat` follow from it), process and start time, run folder.
5. Close our handles on `.exe` and `.dat`, let it go, and **untie it from the job at once**. From then on, closing or
   crashing the manager doesn't stop it. If untying fails, the job stays open and the window refuses to close until it is over
   (`System::mayClose()`, asked before `stopWaiting()`).
6. While this runs, and while an app is being installed, the window asks Windows to hold a sign-out, restart or shutdown and
   gives the reason (`src/app/signout.*`). Windows only shows it: the person can go on anyway, and a forced one doesn't ask at
   all. So section 5 must cope with a stop at any point. Two things keep the record for the next start:
   - The manager asks to be ended before the programs it started (shutdown level 0x3FF, theirs is 0x280). **(measure in the lab)**
   - If the program ends while a sign-out is pending, the manager waits up to 10 seconds before it judges. If its own end comes
     in that time, it judges nothing and the record stays. Otherwise the result is told as usual.
   Not covered: after the window was closed and opened again, an install that still runs from before isn't held, only recovered.

**Over** means all three are gone: the process we started, anything running from that exact uninstaller file, and
anything running from the private TEMP. Inno 6.7.0 does the work in `_unins.tmp` in a subfolder of TEMP. The app's other
programs don't count, so starting the app again can't make this endless.

**An elevated copy** probably doesn't use our TEMP. A process we can't open that is called like the uninstaller or `_unins.tmp`
may be ours, or anyone else's: Inno gives every uninstaller's second program that name. So **the disk decides**. If the entry,
the `.dat` and the `.exe` are gone, the app is removed, whoever else is running. "Can't tell" counts only while one of these
three is left. The folder doesn't count: a file of the person's own may keep it. An `_unins.tmp` that we can look at, but that
runs from a folder that isn't ours, counts as "can't tell" too, unless it started before our uninstaller did.

**Once the uninstaller is known to be over** (a removal that wasn't finished, looked at again later), names say nothing any more.
Only a program that runs from that exact uninstaller file counts then. Otherwise another program's open uninstaller would
make the manager say "restart your PC".

## 5. The result
Inno removes the entry **first**, then the files, then the `.dat`, then the `.exe`. So a missing entry alone proves nothing.
Judged from entry, `.dat`, `.exe` and folder at the recorded paths, in this order. **Only this user's entry counts.** One for all
users that appears meanwhile is another install, which doesn't touch this user's files.

| What is there | Result | Offered |
|---|---|---|
| The entry can't be read | Can't check | restart, look again |
| The entry, the `.dat` or the `.exe` is left, and it can't be told whether the uninstaller still runs | Can't check | restart, look again |
| An entry that differs from the one before, even if the old drive is gone | Someone installed it again: not judged, no retry | nothing |
| The folder can't be read, or the drive is gone | Can't check | restart, look again |
| Same entry, `.exe` and `.dat` there | Wasn't removed completely (some files may be gone) | try again |
| Same entry, `.exe` or `.dat` gone | Windows' entry was left behind | repair, then remove |
| No entry, `.dat` there | **Wasn't finished** | finish removing; if that can't run, repair |
| No entry, no `.dat`, folder there | Removed, some files are left in its folder | open the folder |
| No entry, no folder | Removed (if the app is still installed for everyone, the window says so) | nothing |

- **The `.exe` goes last,** half a second after the rest. If only it is left, the manager looks again for up to 5 seconds.
- **The exit code never decides.** Inno returns 0 as soon as its second program reports success, even if files
  couldn't be deleted, and non-zero only says it wasn't completed. It is kept as a detail for a report.
- **"Some files are left"** says nothing about whose files they are, or that all of the person's files are still there.
- **"Finish removing"** has no entry to check against, so it uses the recorded paths with the same rules, and the `.exe` and
  `.dat` must both be there. A changed record gains an attacker nothing: whoever can write it can already run programs as
  this user.
- **After two failed tries** the manager stops offering "try again" and offers repair. The window counts them.
- **"Can't check" keeps the record,** so that it can be looked at again. If that never works, for example because the drive is
  gone for good, the person can have it forgotten (`forgetRemoval()`), but not while the uninstaller may still run.

**Repair** installs the same version again, and only after the person agrees: "Parts of the app are missing. IceSuite can put
them back and then remove it properly." After the repair the person chooses: **remove it now, or keep the app**.
- If the feed no longer has that version, the manager offers the newest and says so. If it has none, it offers Windows' list.
- If the entry is gone and the app was in a folder the person chose, the repair lands in the standard folder. The manager
  compares the two and says that the old folder stays.

## 6. The record and recovery
- The format number becomes 2 and gets a kind. Version 2 reads format 1 as an install. A manager that knows only format 1
  leaves a format 2 record alone and names the app as unresolved (in #9).
- While an uninstall is running or can't be judged, installing that app is refused, and the reverse.
- **"Wasn't finished" keeps the record**, because it is the only place that still knows the uninstaller's path. Then only three
  things are allowed: finish removing, repair, or forget it when neither works.
- **A record is never deleted because another couldn't be written.** The old one stays, and the next start sorts it out.
- **A repair's install record carries the unfinished uninstall inside it.** There is one record per app, so without this a
  crash during the repair would lose the old folder and the uninstaller's path. Whatever becomes of the repair, the
  unfinished uninstall is there again afterwards. It goes when the removal succeeds, or when the person keeps the
  repaired app.
- **When an unfinished uninstall's app is there again** (coordinating session, 31 Dec; the owner may overrule):
  - **Installed again by hand:** that is the answer. The record goes, and nobody is asked. If the old files lie in another folder,
    the result names it, for information. Before an install or update, the record stays until that run replaces it, so it
    isn't lost when the person doesn't go on. A folder that is known to be gone is never named.
  - **Installed for all users by hand:** no answer. The record stays, because that install doesn't touch the old files. The
    manager can't finish the removal beside it, so what helps is Windows' list, or forgetting the removal. The refusal says that
    there is one, and the window offers "forget it" directly, after naming the old folder.
  - **Installed for all users into the same folder:** its `.dat` is then taken for the old one's, so the manager says "wasn't
    finished" until the person has it forgotten.
  - **After our own repair, whatever its result was:** "Remove *App*, or keep it?", right away and once more at the next start. No answer then means keep.
    Until the question at the next start, an update is refused with this reason. If the old files lie in another folder, the
    question names it: after "keep", nobody remembers it.
  - **Windows brought the old entry back** (a power cut, System Restore): the app isn't there again. It counts as not removed
    completely, or as an entry left behind.
- **What the window must say or do** (security review of #11):
  - **"Keep" at the second question** needs no `forgetRemoval()`: the record is gone already. The call would return false, which
    must not show as an error.
  - **`mayClose()` can stay false after "can't tell"**, if Windows would end the uninstaller with the manager. Then the window says
    why it stays open and what ends that: "IceSuite Manager can't tell whether *App* is still being removed. Closing it now could
    stop that halfway. If nothing has happened for a while, restart your PC."
- `recover()` treats both kinds alike: finished ones first, the rest side by side.

## 7. Deletions planned for the next restart

Windows can delete or replace files at the next restart, from a list (`PendingFileRenameOperations`). If an old
uninstall put files of the app there and the app is installed again first, the restart takes the new files.

Microsoft documents that only administrators and LocalSystem can add to it, so an uninstaller with normal rights shouldn't be able
to. **(measure**, for a standard user and an ordinary administrator account**)** It can still happen after an elevated or an
older uninstall. The manager therefore looks at the list itself. An uninstall log would hold the user's name in every path,
and its wording isn't a promise, so none is written.

**When:** after a successful uninstall nobody knows the old folder any more. So the check is made around every install:
1. **Before,** for the folder of the app's entry, or without one for the standard folder. On a match: "Restart your PC before
   installing *App* again."
2. **After,** for the folder in the new entry. On a match: "Restart your PC, then repair *App*."

After an uninstall that left files, the folder is still known and is checked too.

**How to read it:**
- `PendingFileRenameOperations` **and** `PendingFileRenameOperations2`, under HKLM. Whether a normal program may read them:
  **(measure)**.
- **As raw bytes over their whole length.** A deletion is a path and an empty text, and a normal list reader stops there.
- **Both halves of each pair,** because a file planned to be moved *into* the folder overwrites one there. `!` and `\??\` are
  taken off the front first.

**It never blocks for good.** Some entries are known to survive restarts. If the same ones are still there after a restart,
or the person chooses to go on, the install goes on. To know them again, the manager keeps a checksum of them and when Windows
had started, never the paths. If the list can't be read, the install goes on too, and a restart is
advised when an uninstall left files.

**Known limit:** whether Windows was restarted is told by the clock. If the clock jumps forward by more than a minute between two
tries, that counts as a restart, and the warning is skipped once.

## 8. Our installers must not set uninstall logging

Then the entry's command would end in ` /LOG`, and the manager would refuse it. The shared `installer.iss` in icesuite-release
doesn't set it, and Inno's default is no. The check belongs in icesuite-release's `prove-installer.ps1`, which installs every
built installer; the coordinating session has passed it on.

## 9. Tests
**CI, failing first; a stand-in for every row of section 5 and every refusal, then real Inno installers:**
- normal removal; with an extra file in the folder; while a file in it is held open
- the uninstaller stopped after the entry is gone (a slow test uninstaller): "wasn't finished", then finish removing
- the first program ended while `_unins.tmp` goes on; the manager ended midway, then recovery
- the app started again during removal: it still ends
- entry left with the files gone: repair, then remove
- links, a wrong command, a shared parent folder, `/LOG` in the command: refused
- reinstalled in between: not judged
- installing while an uninstall is unfinished, and the reverse; a format 1 and a format 3 record
- a crash during the repair of an unfinished uninstall: its paths are still known; keeping the app after a repair
- an empty `.dat`, in every row and in section 2
- everything gone while someone else's `_unins.tmp` runs: removed
- planned deletions: raw list with empty halves, both values, both halves of a pair, entries that survive a restart

**Lab guest:** an uninstaller that asks for elevation (refused, no answer, accepted, accepted with another account's
password) and whether the manager still sees it; sign-out and power cut in the middle.

## 10. Order
1. Core: `prepareRemoval()`, `runRemoval()`, the record's kind, `recover()`. Done.
2. The window: install, update, remove and repair. Done.
3. The sign-out notice. Done; a real sign-out is for the lab.
