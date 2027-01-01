# Design: the installer runner

Status: **agreed by the coordinating session on 31 Dec 2026** (the owner may overrule). Steps 1 to 5 and 7 to 9 are built in
`src/core/runner.*`, over the thin Windows layer in `src/core/system.*`; the window calls them through `src/app/actions.*`. The part for
all users is in [ELEVATED-INSTALL.md](ELEVATED-INSTALL.md).

## Measured first

With real Inno Setup installers on GitHub's Windows Server 2025 runner
([run](https://github.com/Stealthx3/icesuite-manager/actions/runs/52952416012)):

- **An installer runs while its file is held** with read sharing only. Install and update both finished with exit code 0.
- **Every Inno installer tells Windows it needs no special rights** (`asInvoker`), even one built with
  `PrivilegesRequired=admin`. So CreateProcess doesn't make it fail; Inno asks for administrator rights itself, later.
- **Left without a scope switch, an installer that defaults to admin installed for all users.** With `/CURRENTUSER`, and
  built to allow it, the same one installed for the current user only.

- **Installing the same version again changes the app's entry every time**
  ([run](https://github.com/Stealthx3/icesuite-manager/actions/runs/52957859945)), because Inno makes it anew. So "changed"
  also works for a repair. It would not for an installer that only rewrites the same values.

Read from the pipeline's sample installer: Inno Setup 6.7.0; its product name and product version hold the app's name and
the exact release version, padded with spaces.

**An installer that wants administrator rights, started without them,** ended with exit code 1 and installed nothing, without
a prompt ([run](https://github.com/Stealthx3/icesuite-manager/actions/runs/52962168974)). That was on GitHub's runner, where
Windows is set to raise rights without asking and the process ran with a filtered token. On an ordinary PC a prompt is still
to be expected; that needs the lab guest.

## One object, one way in

`PreparedInstall` holds the private folder, the held file, its verdict, the scope, the arguments, the version to expect and
the lock on this app. It can't be copied, and only `prepare()` can make one, after a good verdict. `run()` takes a
`PreparedInstall` and nothing else, so nothing can be started unchecked, or for another scope than it was checked for.

## What the feed may not decide

- **Which program is "the app".** The uninstall key is always built from the app's own id: `IceSuite.<app>_is1`. A feed that
  names another is refused, so it can't point the manager at someone else's program. icesuite-release
  builds every installer with that id and its publisher refuses any other key (its #16). For one user the
  entry is in this user's list; for all users it is in the 64-bit list.
- **The switches.** The manager always passes its own, whatever the feed lists: `/VERYSILENT /SUPPRESSMSGBOXES /NORESTART
  /CURRENTUSER /RESTARTEXITCODE=3010 /NOCLOSEAPPLICATIONS`. The feed's `silentArgs` may only add `/NOCANCEL` and `/SP-`.
  - Without `/RESTARTEXITCODE`, Inno reports a needed restart as plain success. 3010 is Windows' own number for it.
  - `installer.iss` lets Inno close running apps; `/NOCLOSEAPPLICATIONS` stops that. An open app is the manager's question
    to the person, before anything starts.

## Installing for one user

1. **Stop if the manager runs as administrator.** Everything it starts would too. This covers uninstalling as well, and
   there is no way around it, not even for tests. The message says which case it is:
   - started as administrator: "Close IceSuite Manager and start it normally.";
   - User Account Control is off, or this is the built-in Administrator account: "On this PC every program runs as
     administrator, so IceSuite Manager can't install apps safely. You can download the app from its GitHub page and
     install it yourself."
2. **Take the lock for this app,** held until step 9, so two installs of one app can't overlap.
3. **Look at what is there now,** for this user and for all users, in the 64- and 32-bit lists: present or not, version,
   folder, and when the entry last changed. **Refuse if a list couldn't be read,** and if the app is installed for all users.
   If it is open, ask the person to close it. If Windows can't say whether it is open, refuse and let the person confirm that
   it is closed, because otherwise a broken entry could never be repaired. An entry whose folder is gone may pass. A program
   that Windows won't let us look at, with the name of one in the app's folder, counts as "can't say": that is how the app
   looks when it is open in another account. `unins<digits>.exe` is left out, because nearly every app has one. **Another
   person's own copy of the app on the same PC causes the question too:** it has the same program names, and Windows gives a
   normal program no way to tell the two apart.
   **More than 20,000 files in the app's folder:** its program names aren't collected, so that the check stays short. If a
   running program then can't be looked at, which a standard account always has, the answer is "can't say", and the person is asked.
   - **The rule for that confirmation (`personSaysClosed`):** only the answer to that one question sets it, for that one
     install. It is never stored, never taken from the command line, and never used for "update all". It doesn't help
     against an app that is seen open.
   - **"Update all" can't ask,** so it skips such apps and names them. The same goes for the other questions: "restart first"
     (files planned for deletion), "removal unfinished", and "remove it or keep it?" after a repair.
4. **Make a private folder** in the manager's own data folder, named `run-` and 32 random hex digits. It has two folders:
   `setup` for the installer and nothing else, and `temp` for what the installer unpacks. Copy the download in, checking
   that neither is a link. The copy is called `installer-` and the first 8 digits of the folder's name, and Inno names its
   second program after it. So each install has a name of its own.
5. **Verify the copy** through its held handle, and ask the handle for its real path. Refuse if that is outside the folder.
   Then read the program's own product name and version, as text and without the spaces Inno pads them with. They must be
   exactly the feed's name and the release's version. icesuite-release promises both, and the check
   catches mistakes in publishing. **It doesn't protect against a tampered feed:** such a feed can name another app and offer
   that app's own installer. Only signed feeds do. The numeric version fields are never used: they can't tell alpha.1 from alpha.2. A
   version older than the installed one is refused unless the person asked for it. The same version is allowed, as a repair.
6. **Tell the person** before starting: "Windows should not ask you for permission during this install. If it does, choose
   No."
7. **If the window is closing, start nothing.** Checked before the start and once more before the installer may run.
   **Start it** with CreateProcess, paused: the path from step 5, the system folder as working folder, a clean environment
   whose TEMP is the `temp` folder, no inherited handles. Never ShellExecute or `QProcess::startDetached`, which ask for
   elevation themselves. If Windows says elevation is needed, stop there.
   - Compare the file the process was made from with the held one.
   - Write the record (below), then let it run.
8. **Wait, holding the file, until nothing runs from the private folder any more.** The program we started ending isn't
   enough: Inno's second program does the work, and goes on if someone ends the first. Then the first one's exit code says
   nothing and isn't used. Before giving it up, the manager looks again after 100 ms, because a program that just ended may
   still be listed. If the second program finishes within that look (about 100 ms here, about 600 ms in `recover()`, which
   only looks twice a second), the ended one's code does count; the table below keeps that from being called a failure. If it
   can't be told whether something still runs, the folder and the record stay. A program with this
   install's own name (step 4) that Windows won't let us look at counts as "can't be told": that is how an installer looks
   once someone gave it another account's administrator rights. Other installs' programs don't count. After 10 minutes, say it is still running. Never kill it: a half-finished install is worse.
9. **Check the result** against step 3, then delete the folder and release the lock.

## What counts as success

Only entries under this app's own key are looked at, so another program updating itself at that moment changes nothing.

The rows are checked from the top, and the first that fits counts:

| What is found | What the person sees |
| --- | --- |
| An entry for all users appeared **or changed**, whatever else is true | "*App* was installed for everyone on this PC, not only for you. To undo it, open Installed apps in Windows Settings, choose *App*, then Uninstall. Windows will ask for permission." With a button that opens that page |
| A list couldn't be read | "The installer finished, but the result couldn't be checked." Never "wasn't installed" |
| Exit code 8 | "Windows needs a restart before this can be installed. Restart, then try again." |
| Exit code 0, this user's entry **changed**, and it has the expected version | Installed |
| Exit code 3010, otherwise the same | "Installed. Restart your PC to finish." The manager never restarts it |
| Exit code 0 or 3010, but the entry didn't change or has another version | "The installer finished, but *App* isn't there as expected." |
| No exit code (after a crash, or the first program was ended), but this user's entry changed and has the expected version | "*App* seems to be installed, but the install was interrupted. Repair it?" Never "Installed": Inno writes the entry before the last of its work |
| No exit code otherwise | "The install was interrupted. Install again?" |
| Any other exit code, but this run made the entry, or changed it to the expected version | "*App* seems to be installed, but the install was interrupted. Repair it?" A failing Inno installer takes its entry back, so most likely only its first program was ended |
| Any other exit code, also in a repair of the same version, whose entry was there before | "The install didn't finish," with the code and the option to try again |

**No message holds a path,** because a path holds the user's name and a message can end up in a report. The install record
holds paths too, so it is never attached to a report.

"Changed" matters: an update that did nothing leaves the right version in place and would otherwise look like success.

## After a crash or a power cut

Before the installer is allowed to run, a record is written to disk: app, version, scope, private folder, what step 3 found,
and the installer's process number with its start time (numbers are reused; the pair isn't). At the next start:

- **The crash came before the installer was let go:** Windows ends it with the manager, because it is tied to it until then.
  Nothing was installed.
- **That process still runs:** wait for it, as in step 8.
- **It doesn't:** do step 9. Without an exit code the best answer is "seems to be installed", with a repair offered.
- **Then clean up:** delete private folders by their exact name pattern, only directly inside the manager's own folder, never
  through a link, never one a manager holds, and never one something still runs from.

**Finished ones first.** Every record that can be settled at once is, and only then does the manager wait for the rest, all at
the same time. An installer that hangs holds up no other app. This runs on a worker thread and tells the window about each
app as soon as it is known, after cleaning up and unlocking it, so a repair can start at once. The window never waits for it,
and the calls come from the worker thread. Closing the window ends the waiting, not the install.

**What can't be sorted out is named.** If a record can't be opened, or it can't be told whether its installer or uninstaller still runs, the
person sees at once: "An earlier install or removal of *App* couldn't be checked. Restart your PC, then open IceSuite Manager again."
If a newer manager wrote the record, a restart doesn't help, so it says: "A newer IceSuite Manager started an install or removal of *App*.
Update IceSuite Manager to finish it." That record and its folder are left alone.

The record is removed before the app's lock is released, and read again once the lock is held, so two managers can't judge or
delete each other's. A record that can't be opened stays. A damaged one is removed, but not while something runs from a folder
no other record speaks for: that may be its installer.

## What this can't prevent

- **An installer that ignores the switch and asks for administrator rights.** What remains is the switch, installers built
  to obey it (`PrivilegesRequiredOverridesAllowed=commandline`), the sentence in step 6, and the check in step 9. The
  publisher should refuse installers built without that setting.
- **The held file isn't what does the installing.** Inno unpacks a second program into TEMP and runs that. Holding the file
  protects what was checked up to the start; the `temp` folder keeps the rest away from other programs' leftovers.
- **A program already running as this user** can change any of this. The comparison in step 7 catches accidents, not that.

## Uninstalling

Has its own page: [UNINSTALL.md](UNINSTALL.md).

## For all users: what waits

| Part | Waits for |
| --- | --- |
| The administrator-only copy, checked and started there | Nothing technical, but useless without the next two |
| Deciding for itself: checksum, arguments, version | **Signed feeds.** Otherwise it has only the user's word for them |
| Channel, publisher pin, "overridden" | Built into the helper. It has no option for another source |
| Being trusted at the admin prompt | **A signed helper.** Until then the prompt says "Unknown publisher" for ours too |

P1b builds none of it. `prepare()` refuses the machine scope with the reason.

**Revocation** follows [REVOCATION.md](REVOCATION.md): our own chain, the computer's certificate lists, never the user's
policy; until feeds are signed, no answer means refuse. It comes before the first pin, together with signed feeds, the
issuer in the pin, and a test with an expired signer. **No publisher is pinned before the verifier refuses both a withdrawn
certificate and one whose state can't be checked.** Today that holds only because nothing is pinned.

## Order, and the gate

1. **Inventory:** read-only, what is installed for this user and for all users.
2. **`prepare()` and `run()`** for one user, with the refusals.
3. **Install, update, uninstall**, then the P1 gate with the sample apps.

**GitHub's runner can't pass step 1.** It works as administrator, and a scheduled task with limited rights keeps full rights
there ([run](https://github.com/Stealthx3/icesuite-manager/actions/runs/52960315894)). A token that Windows' own functions
filtered is really limited (administrators group only for denying, normal integrity, no write access to `C:\Windows`), but
Windows still marks it "elevated" ([run](https://github.com/Stealthx3/icesuite-manager/actions/runs/52962168974)), and the
check refuses on any one sign. So the tests replace that single answer and use everything else for real, and the gate's proof
that a normal manager installs needs the Windows lab guest.

**Still to be seen on the lab guest:** a whole install by a manager that isn't elevated, for a standard user and for an ordinary
administrator account, neither refused wrongly; an installer that wants administrator
rights there; a real power cut.
