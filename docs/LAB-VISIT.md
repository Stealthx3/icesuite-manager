# The visit to the Windows lab guest

What GitHub's runner can't show: an ordinary account on an ordinary PC, prompts for administrator rights, other accounts, a
sign-out, a power cut. One command does all of it, and only when the coordinating session has given this project the guest:

```bash
scripts/lab-visit.sh lab-kit.zip ./out
```

`lab-kit.zip` is an artifact of this commit's CI run: `gh run download RUN_ID -n lab-kit`. Nothing is built in the guest. It
holds `lab-probe` (the core with nothing replaced, `tests/lab_probe.cpp`; never shipped) and the made-up installers.

**Needs:** icesuite-lab with `win visit` (its #42) beside this checkout, and `win autologon on`, because Windows is started
several times. Single parts: name them at the end.

## How it runs
1. **First visit** (`win visit --keep`): unpacks the kit to `C:\icesuite-manager-lab` and makes two accounts there.
2. **The parts**, by `win desktop` (the signed-in account, ordinary rights) and `win ssh` (administrator rights).
3. **Last visit:** brings the results home, removes the apps, both accounts with their profiles, and the folder, and shuts the
   guest down. It comes after a failure or Ctrl+C too.

| Part | What it shows | Point |
| --- | --- | --- |
| `normal` | For an ordinary administrator and for a standard account: not refused as administrator; whether the list of planned deletions can be read and added to; install, repair, update, remove; closing and crashing midway | 3, 6 |
| `others` | The standard account runs an `installer.exe`, its own copy of the app, and uninstallers meanwhile | 2 |
| `seen` | Whether an elevated program in the run folder is still seen: this account's, another administrator's | 1 |
| `planned` | A file marked for deletion, the app installed again, a restart: is the new file gone? | 4 |
| `elevate` | An uninstaller and an installer that ask for administrator rights: no answer, and accepted | 1 |
| `signout`, `power` | A sign-out and a power cut during an install and during a removal, then recovery | 5 |

## What it doesn't do
- **Nobody and nothing answers a prompt.** "No answer" should end as a refusal when Windows gives up. "Accepted" is played: the
  same program is started with those rights by a step that already has them, as this account and as another administrator. A
  prompt that a person really accepts isn't covered.
- **No setting of Windows' security is changed.**
- **The passwords** of the two accounts are random, made in the guest, kept only there and never printed.
- **The guest has no snapshot** (icesuite-lab's LAB.md: reverting means rebuilding). So the visit removes what it made, and
  says what it couldn't remove.
- **Not P1's gate:** the sample apps have to be on the test channel first.

## Reading the results
`out/end/results/results.txt` has a PASS or FAIL for every check and a FINDING where the answer isn't known beforehand.
`MISSED` means that an install or removal was over before the cut came: run that part again. CI runs `normal` for a standard
account on GitHub's runner, and the host script against a made-up lab (`tests/lab-visit/`).
