# Proposal: withdrawing a version, an app or a key

Status: **the fields, the 14 and 30 days and deleting the installer were decided on 1 January 2027 by the coordinating session (owner's
veto open). The weekly note is the owner's to decide (row 2as). Nothing is built.** It adds to [FEED-SIGNING.md](FEED-SIGNING.md), whose method the owner agreed to
on 31 December (row 2n). Withdrawn *certificates* are a different matter: [REVOCATION.md](REVOCATION.md).

**In short:** the signed app list also says what was withdrawn. The manager warns and recommends; it never removes, closes or blocks
an installed app. One change to the agreed method goes to the owner: a small weekly "still current" note.

## What can be withdrawn, and who signs it

| What | How | Signed by |
| --- | --- | --- |
| One version | An entry in the list; the version also leaves the app's feed, and its installer is deleted from GitHub | The channel's list key. Test: the publisher, by itself. Stable: after the owner's review |
| A whole app | The same entry, for all versions | The same |
| The list key | The first valid list signed by the **spare** retires it for good (already agreed) | The spare, which is never on GitHub |

**Deleting the installer works at once, also against old lists.** Every list names the exact address, so nobody can install the version
from a list that was held back. A copy is made first, to find out what went wrong, and checked against the list's SHA-256. Without it the
command refuses to delete. On stable the deletion is part of what the owner approves; on test the publisher does it by itself.

**If the leaked key is the one that signs,** the thief could sign a false withdrawal, or leave a real one out. So a withdrawal from a key
is only worth as much as the key, and the answer is the spare, not a third key for withdrawals. A false one can do little: a warning, and
an offer that the person has to accept. What remains open, as agreed: a thief with the key **and** our site can hide the spare's list.

## What a person sees when the app is installed

| Situation | What the manager says and offers |
| --- | --- |
| A fixed version exists | "Version 1.2.0 of X was withdrawn on 3 March: it can lose your notes. Update to 1.2.1." **Update**, **Later** |
| None, but an older one is known to work | The same, with **Go back to 1.1.4**. This question starts on the no and says that settings may not fit the older version |
| Neither | "There is no fixed version yet. You can keep using it, or remove it." **Remove**, **Later** |

- **Going back is offered only when we say so** (`goBackTo`), after trying it. An older version can damage newer data.
- "Later" closes the message. The mark at the app stays until the version is gone.
- A security reason is shown as an error, any other as a notice. The sentence comes from us and is checked like every other
  text from the list, by the publisher and again by the manager: one clean line, at most 200 characters, plain text, no links.
- A withdrawn version is never installed, updated to or repaired with. Going back never happens by itself.

## Offline, or held back on purpose

**A network can only block our list, not replace it,** because of the secure connection. Blocking is visible: the refresh fails. Only
someone who controls our site can serve an old list that looks fresh. So there are two ages:

| Age | The manager says so | It stops installing |
| --- | --- | --- |
| Since the last list that was fetched **and accepted** | At once, with the date (built in #19 and #20) | After 30 days |
| Since the list was last signed as current | After 14 days, and the install question starts on the no | At the list's own end: 180 days stable, 30 days test (agreed) |

- Both are checked when asking **and again just before the installer starts**. A new list that was refused changes neither age.
- **Starting and removing apps never depends on any of this.** An installed app doesn't need the manager to start, and removing uses
  Windows' own list. Updates and repairs need the internet in any case.
- The manager keeps the last accepted list with its signature, and checks both again at each start. So it can warn offline too.

**The change for the owner: the weekly note.** A stable list may be 180 days old because nothing was released, or because someone hides a
withdrawal. Today nobody can tell which. A second, weaker key signs every week, by itself: "list 41 is still the newest". It can't change
the list. FEED-SIGNING.md turned this down because a broken weekly job would stop every install. Here it stops nothing: without the note
the manager only says so after 14 days. The test channel needs no second key; its publisher renews the whole list each week.
Without the note, a hidden withdrawal shows after 60 days at the earliest, as agreed now.

**Who notices when the note stops coming?** GitHub switches scheduled jobs off after 60 days without activity in the repository, and a
job that is switched off can't report itself. So the watching happens in two other places, both from day 8, six days before anyone
sees "the list is old":

- **The test channel's publishing job** looks at stable's note, too, and fails if it is older than 8 days. GitHub mails a failed job to
  the owner. It runs in another repository, but it is a scheduled job as well, so it isn't enough alone.
- **The weekly report on Wednesdays** gives the note's age. It doesn't run on GitHub, so it also notices when both jobs are off.

To put it right, the owner starts the job by hand, which also switches it on again (about 2 minutes).

## A clock that is wrong

The manager knows a time that it can't be earlier than: the latest of its own build date, every signed date it has accepted, and the
latest time that our web server confirmed within a day (not the PC's clock alone: one that once ran ahead would lock the person out).

- **The clock is behind that:** it is wrong. The manager says so and installs nothing until it is right.
- **The clock is ahead:** the list looks too old. The manager compares with the time our web server gives, and says which of the two it is.
- **Any source can only make the manager stricter.** A list has ended when the PC's clock, the server's time or the known time says so.
  None of them can bring an ended list back. (New: until now the server's time only chose the message.)
- **A list signed in the future,** by more than a day: if our server agrees with the PC, the list is wrong and not the clock, and the manager says that.
- What it can't see: a clock that is behind, but not behind the known time, while the network is blocked. Then a list lasts longer by
  that much. A program running as the person could also change the stored time, but it can already do more than that.

## What icesuite-release must produce

Already agreed for signing: `sequence`, `expires` and each feed's SHA-256 in `windows/index.json`, and `index.json.sig`. New, all in the
same signed file, as optional fields of version 1:

```json
"signedAt": "2027-03-03T12:00:00Z",
"withdrawn": [
  {"app": "example-app", "versions": ["1.2.0"], "since": "2027-03-03", "reason": "broken",
   "text": "It can lose your notes.", "goBackTo": "1.1.4"}
]
```

- `versions` is a list of exact versions, or `["*"]` for the whole app. `reason` is `security` or `broken`.
- One command, `withdraw-windows`: writes the entry, takes the version out of the feed, makes and
  checks the copy, builds and signs the list, and deletes the installer last.
  It refuses a `goBackTo` that the feed doesn't have, and keeps that version beyond the usual three.
- Entries are never dropped, and a withdrawn version number is never used again; `check` refuses both.
- `windows/current.json` and its `.sig`: the weekly note (channel, sequence, date), if the owner agrees.
- Shared examples of each kind, which both repositories test against, as for the feed today.

## What the owner does by hand (my estimates)

| When | What | Minutes |
| --- | --- | --- |
| Once, in the key sitting | One more key for stable, for the weekly note. No spare: if it is lost, the next manager version brings a new one | 5 |
| A test version is withdrawn | Nothing | 0 |
| A stable version is withdrawn | Read the entry and approve it | 5 |
| A list key leaked or is lost | Put the spare in place, approve the new list, make a new spare; then a new manager version | 30 |
| Nothing was released on stable for five months | Approve a renewal | 5 |

## Does the agreed method cover it?

| | |
| --- | --- |
| **Covered** | Who signs, the spare, `sequence` against old lists, `expires`, keys in the manager |
| **Added without changing it** | `withdrawn` and `signedAt` in the list, the 30 days since the last accepted list, keeping the list on disk |
| **Changed, for the owner** | The weekly note with its own weak key; "say so" after 14 days instead of 60; the server's time can end a list |

**Still to decide**, by the owner, together with the sitting for the keys: the weekly note for stable (row 2as). I recommend yes. Without it everything else here still works, but a hidden withdrawal stays hidden longer.
