# The visit to the Windows lab guest

What GitHub's runner can't show: an ordinary account on an ordinary PC, prompts for administrator rights, other accounts, a
sign-out, a power cut. One command does all of it, and only when the coordinating session has given this project the guest:

```bash
scripts/lab-visit.sh lab-kit.zip ./out
```

`lab-kit.zip` is an artifact of this commit's CI run: `gh run download RUN_ID -n lab-kit`. Nothing is built in the guest. It
holds `lab-probe` (the core with nothing replaced, `tests/lab_probe.cpp`; never shipped) and the made-up installers.

**Needs:**
- icesuite-lab with `win copy` and the token of `win visit` (its #44) beside this checkout, or named by `ICESUITE_LAB`.
- A finished cold copy of the guest in `win copy list`, with the firmware variables and the TPM state, which the owner adds.
  `--disk-only` in front accepts one without them; that is normally enough, unless BitLocker is on. Unfinished copies don't
  count. The list can't say whether the guest was used since the copy: the coordinating session checks its date.

Single parts: name them at the end. The first time, run `normal` alone.

**On the day, before the visit:** `win autologon on` for good, which the owner has agreed to for this guest. Then automatic
sign-in was on before, and the visit never touches it. Take the kit from `main`'s CI run, and the script from the same commit.

**If the script is killed, or couldn't remove everything,** the guest may stay on with the test accounts in it. This does the
last visit alone, and can be repeated:

```bash
scripts/lab-visit.sh --clean-up ./out
```

`./out` is the folder of that visit: its token is in `begin/token`. If the guest isn't kept with that token any more, the
clean-up waits for a turn like anyone else, up to two hours, because what the visit made may still be in the guest. It refuses
at once while a `win visit` of the killed script still runs, and names its process.

**While a visit waits for its turn, Ctrl+C ends the wait,** and nothing is started. If the script was killed meanwhile, the visit
still waits and would start the guest later: `lab-visit.log` has the command that ends it.

## How it runs
1. **First visit** (`win visit --keep`): before it changes anything, writes down the guest's state: IceSuite's uninstall entries,
   the app folders, the planned deletions, the Run and RunOnce keys, our accounts, the profiles, our tasks, and whether Windows
   signs in by itself. Then unpacks the kit to `C:\icesuite-manager-lab` and makes two accounts there.
2. **Automatic sign-in** is turned on if it was off, because Windows is started several times, and off again at the end. After a
   kill the clean-up does that. If this visit didn't turn it on, it stays as it is: on before means on afterwards, and so
   does on by somebody else meanwhile (a NOTE in the comparison).
   Before the first part the visit asks whether Windows is installing something or waits for a restart, and says so in the log. It
   goes on either way; only a power cut is refused then.
3. **The parts**, by `win desktop` (the signed-in account, ordinary rights) and `win ssh` (administrator rights). Each step has a
   time limit.
4. **Last visit** (with the first one's token): brings the results home, stops a step that still runs, removes both accounts with
   their profiles and passwords, then the apps and the folder, each step on its own, **compares the guest with the state from
   before**, and shuts it down. It comes after a failure or Ctrl+C too. Only accounts with our description are deleted. Without
   that first state it removes nothing and says so. The state stays in the guest until nothing of ours is left, so that a
   second clean-up can go on.

**The guest may become someone else's.** Before every part, restart and power cut the script checks that it is still kept with
our token, and stops otherwise. It touches no other guest than `lab-icesuite-lab-win11dev`. Only one `lab-visit.sh` can run at a time. Ctrl+C doesn't interrupt the first or the last visit once it has its turn.

| Part | What it shows | Review's point |
| --- | --- | --- |
| `normal` | For an ordinary administrator and for a standard account: the whole install, repair, update and removal; whether the list of planned deletions can be read and added to; closing and crashing midway; the manager ended from outside during a removal | 1, 2, 8 |
| `others` | The standard account has its own copy of the app open, and runs an `installer.exe` and uninstallers meanwhile | 6 |
| `elevate` | An uninstaller that asks for administrator rights (a per-user app whose setup was once run with them), and an installer that does: no answer, accepted by this account, accepted by another administrator. Which TEMP the uninstaller uses, whether the manager can read its path, what is left at once and after 5 s, whether our entry stays | 3 |
| `signout`, `restart` | During the deletion of files; then recovery. The sign-out also during an install | 4 |
| `power` | The power is cut just after the start, during the deletion, 1.5 s after "Removed", and during an install. The entry, the files and the record after each | 5 |
| `drive` | The app lies on a second drive (a virtual disk) that goes away while its removal is unfinished: "can't check", then forget it | 7 |
| `planned` | Only when named: a file marked for deletion, the app installed again, a restart: is the new file gone? | |

## For the visit after the first one
With the shipped program itself, as an ordinary user, by a person at the guest's desktop (review of #16):
- Install, update, repair and remove from the real channel.
- The network cut during a download, then resumed. A full disk. The app open. A second manager running.
- The window closed during a download, an install and a removal. The manager killed, then what it says at the next start.
- An app that is installed for everyone. The manager started as administrator.
- Everything with the keyboard only, and with Narrator.
- Windows' high-contrast mode: the buttons and messages draw their own background and edge. Can everything be read, and is it
  visible where the keyboard is?
- A real sleep with the window open, for longer than an hour: about a minute after waking up the list is refreshed by itself.
- A real sign-out during an install and during a removal: what Windows shows, and whether the manager is ended before the
  installer. Once with "sign out anyway" in the middle, once cancelled, and once with more than 10 seconds of waiting on
  Windows' screen. Then a forced shutdown (`shutdown /s /f`), which doesn't ask the manager.

## What it doesn't do
- **Nobody and nothing answers a prompt.** "No answer" should end as a refusal when Windows gives up; a click on "No" isn't
  tried. "Accepted" is played: a step that already has the rights starts the same program, as this account and as another
  administrator, and then ends the manager's own copy, which still waits at the prompt. So how Windows hands over TEMP when a
  person really accepts isn't covered; that needs a person at the guest.
- **The other person isn't signed in at a desktop.** Their programs are started under their account from ours.
- **No setting of Windows' security is changed.**
- **The passwords** of the two accounts are random, made in the guest, kept only there and never printed.
- **The guest has no snapshot** (icesuite-lab's LAB.md: reverting means rebuilding). So the visit removes what it made, and
  says what it couldn't remove. Whether the guest is as before is told by the comparison, not by that list.
- **Not P1's gate:** the sample apps have to be on the test channel first.

## Before a power cut
If Windows is installing something for longer than ten minutes, or waits for a restart, the power isn't cut. After the last cut,
drive C is scanned (`Repair-Volume -Scan`) and icesuite-lab's `win check` builds with every toolchain; both are reported.

Everything the test isn't about is done first and flushed to the disk (the registry, then the whole drive); if that fails, the
power isn't cut. Nothing is flushed after the run has started, because that would save the very changes whose loss is being
tested. So a cut can still cost the last lines of the guest's own results; `lab-visit.log` on the host has the steps' messages.

## What a cut here can't show
- **`virsh reset` is milder than a real power cut:** what Windows has handed to its disk is kept, because the host still has it.
- **So after "Removed", trust only the answer about Windows' entry** (it decides about `RegFlushKey`), not "the record is gone" or "the
  files are gone". The probe forces none of its output to the disk in these cases, because that could save the removal's own
  changes with it.

## Reading the results
`out/end/results/comparison.txt`: each FAIL is a difference from before the visit, and fails the visit. Windows and its own apps
can cause one too (a changed Run key, for example), so read them. A planned deletion or RunOnce entry that is gone is only a
NOTE: a start of Windows carries those out. The states are `begin/results/state-before.txt` and `end/results/state-after.txt`.
They hold account names and paths: nothing from them goes into the repository.

`out/end/results/results.txt` has a PASS or FAIL for every check and a FINDING where the answer isn't known beforehand.
`MISSED` means that an install or removal was over before the interruption came; the power isn't cut then. It counts as a failure: run that part again. CI runs `normal` for a standard
account on GitHub's runner, and the host script against a made-up lab (`tests/lab-visit/`).
