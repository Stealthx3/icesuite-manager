# Design: the installer runner

Status: **proposed, 31 Dec 2026.** Nothing is coded. The part for all users is in [ELEVATED-INSTALL.md](ELEVATED-INSTALL.md).

## Measured first

With a real Inno Setup installer on GitHub's Windows Server 2025 runner
([run](https://github.com/Stealthx3/icesuite-manager/actions/runs/52952416012)):

- **It runs while its file is held** with read sharing only: install and update both finished with exit code 0.
- **Every Inno installer tells Windows it needs no special rights** (`asInvoker`), even one built with
  `PrivilegesRequired=admin`. So CreateProcess doesn't make it fail; Inno asks for administrator rights itself, later.
- **Left without a scope switch, an installer that defaults to admin installed for all users.** With `/CURRENTUSER`, and
  built to allow it, the same one installed for the current user only.

## One object, one way in

`PreparedInstall` holds the private folder, the held file, its verdict, the scope, the arguments, and the identity and
version to expect. It can't be copied, and only `prepare()` can make one, after a good verdict. `run()` takes a
`PreparedInstall` and nothing else, so nothing can be started unchecked, or for another scope than it was checked for.

## For one user (P1b)

1. **Stop if the manager runs as administrator.** Everything it starts would too.
2. **Refuse a downgrade** unless the person asked for that version, and refuse while the app is running.
3. **Make a new private folder** with a random name in the user's app data, and copy the download into it, checking that
   neither is a link. The folder holds only this file.
4. **Verify the copy** through its held handle and ask the handle for its real path. Refuse if that is outside the folder.
5. **Start it** with CreateProcess: that path as the program, arguments from `installArguments()`, Windows' system folder
   as working folder, no inherited handles. Never ShellExecute.
6. **Wait, holding the file.** After 10 minutes say it is still running. Don't kill it: a half-finished install is worse.
7. **Confirm.** Done only if the exit code is 0, the app is listed for this user with the expected version, **and nothing
   new is listed for all users**. Then delete the folder.

**What this can't prevent:** an installer that ignores the switch and asks for administrator rights itself. CreateProcess
stops only programs that declare the need up front. What remains is the switch, installers built to obey it
(`PrivilegesRequiredOverridesAllowed=commandline`, in icesuite-release#16), and step 7, which reports a wrong result
afterwards. The publisher should also check that setting before an installer enters a feed.

**Uninstall** runs the app's own uninstaller, and only when the app is listed for this user and the uninstaller lies in
the app's own folder. For an app installed for all users, the manager opens Windows' own list of apps instead.

## For all users: what waits

| Part | Waits for |
| --- | --- |
| The administrator-only copy, checked and started there | Nothing technical, but useless without the next two |
| Deciding for itself: checksum, arguments, version | **Signed feeds.** Otherwise it has only the user's word for them |
| Channel, publisher pin, "overridden" | Built into the helper. It has no option for another source |
| Being trusted at the admin prompt | **A signed helper.** Until then the prompt says "Unknown publisher" for ours too |

So P1b builds none of it. `prepare()` refuses the machine scope with the reason.

**Revocation** then follows [REVOCATION.md](REVOCATION.md): our own chain, the computer's certificate lists, never the
user's policy; no answer means refuse. The same check serves both scopes and comes before the first pin, together with
signed feeds, product and version against the release, the issuer in the pin, and a test with an expired signer.

## Order

1. **Inventory:** read-only, what is installed for this user and for all users.
2. **`prepare()` and `run()`** for one user, with the refusals.
3. **Install, update, uninstall**, then the P1 gate with the sample apps.

**A problem for the gate:** GitHub's runner works as administrator, so step 1 would refuse there. The plan is to start the
manager through a scheduled task with limited rights for the same account, which needs no password. That has to be tried
first. If it doesn't work, the per-user half needs the Windows lab guest.
