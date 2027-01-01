# Proposal: sign the channel's app list

Status: **agreed as a design by the coordinating session on 31 Dec 2026, waiting for the owner** (sign-off row 2n), because
it changes P3 and the keys are theirs. No key exists, and none is created by this proposal.

**The problem.** The manager trusts a file because its checksum is in the feed, and trusts the feed because it came from
our GitHub Pages address. Whoever can change that site can offer any unsigned program. SignPath doesn't close this by
itself: its certificates name "SignPath Foundation" as the publisher for every project it signs.

**The proposal: one signature, on `windows/index.json`.**

1. The index gains the SHA-256 of each app's feed. Each feed already has the SHA-256 of each installer. So one signature
   covers everything, and old and new feeds can't be mixed.
2. `windows/index.json.sig` holds the signature over the exact bytes of the index. The manager checks it before reading
   a word of the index, against public keys built into the manager.
3. The index also gains a `sequence` number that only goes up and an `expires` date. The manager refuses a lower number
   than it has seen (an old list replayed) and an expired list (updates being held back).

This replaces the plan's idea of one `.sig` per feed: fewer signatures, and nothing to mix.

**The kind of signature: ECDSA P-256 with SHA-256.** Windows can check it itself, so the manager needs no extra
cryptography library, and `openssl` on the build runner can make it. The channel's existing OpenPGP key would need an
OpenPGP library inside the manager.

**Keys, all the owner's:**

| Key | Where | Used |
| --- | --- | --- |
| Test channel | icesuite-release's `test-channel` environment, `main` only | By the publisher, automatically |
| Stable channel | The stable environment, released only after the owner's review | At each promotion |
| One spare per channel | Offline, never on GitHub | Only if the first is lost or stolen |

**What it protects, and what it doesn't**

- Protects against: a changed Pages site, a swapped release file, an old list replayed, updates held back.
- Doesn't protect against: someone who controls icesuite-release's `main` or its environment. On the test channel that is
  enough to sign. On stable, the owner's review stands in between.
- So on the test channel a signed list means "our publisher put it there", not "a person checked it". Whether that is
  enough to install unsigned test builds for all users is a separate decision. I recommend no.

**Before a publisher is pinned**, the manager also checks that the installer's product name and version match the
release (SignPath requires both to be set), and pins the certificate's issuer with its subject. To ask SignPath: is the
certificate shared between projects? If so, another project's misuse could get ours withdrawn too.

## How long a list stays current

The date stops someone from hiding updates by serving an old list for ever. But stable's key is released only after the
owner's review, so a weekly renewal would need the owner every week. Two ways out:

- **A long date.** Stable lists last 180 days, and any real release renews them. One key, one file, nothing to run.
  Someone who controls the site could hide updates for up to 180 days. If nothing is released for that long, the owner
  must renew by hand.
- **Two roles, as TUF does.** The reviewed key signs the content. A second, weaker key signs only "this list is still
  current", every week by itself. Updates could be hidden for days, not months, and stealing the weaker key gains an
  attacker nothing but that. The price is a second key and file per channel, and a weekly job that can stop everyone from
  installing when it breaks. GitHub also switches scheduled jobs off after 60 days without activity in a public repository.

**Recommended: the long date.** Hiding updates needs control of our site, and the weekly job is the likelier thing to fail
in a project this size. The manager makes up for some of it: from 60 days on it shows the list's date. Two roles can be
added later without changing the list itself.

Test lists last 30 days, and the publisher renews them by itself.

## The sequence number

- **Who gives it:** the publisher adds one to the number in the list it replaces. Its existing guard against two
  publishes at once keeps numbers unique.
- **Where it is kept:** the manager stores the highest number seen, per channel, in the user's own settings. A program
  running as that user could change it, but such a program can already do more than that. The later helper for all-user
  installs keeps its own, where only administrators can write.
- **A new install** has seen none. Each manager version has a lowest acceptable number built in, from the day it was
  made, so a new install can't be given a list older than itself.
- **The same number with different content** is refused.
- **Undoing a publish** means a new, higher number with the old content, never a lower number. People who already
  installed the bad version keep it, because the manager doesn't downgrade by itself. They need a fixed, higher version.

## While a new list is being published

The list and its `.sig` are two files, so for a moment someone can get one new and one old. If the signature doesn't match,
the manager fetches both once more before it reports a bad signature. The same goes for a feed that doesn't match its
checksum in the list.

## When the PC's clock is wrong

An expired list and a clock that runs ahead look the same, so the manager looks for signs and says what it found:

- The clock is wrong for certain if it shows a time before this manager was built, or before the list was signed (with a
  day's margin).
- If the list looks expired, the manager compares the clock with the time our web server gave in its answer. If they
  differ by more than a day: "Your PC's date looks wrong (it says 3 March 2031). Correct it and try again."
- Otherwise: "This app list ran out on 3 March. Updates may be delayed. If your PC's date is wrong, correct it first."

The server's time only chooses the message. It never makes an expired list acceptable. A badly wrong clock usually breaks
the secure connection before any of this, so that error gets the same hint.

## A lost or stolen key

Each manager version carries two public keys per channel, main and spare. **The first valid list signed by the spare
retires the main key for good:** the manager remembers it and from then on refuses the old key, whatever the number. That
needs no manager update and no extra file. Numbers are counted per key, so a thief who signed an enormous number can't
lock out the real list.

Afterwards the spare is the main key. The owner makes a new spare, and the next manager version carries that pair.

**What this can't do:** a thief who has the main key **and** controls our site can simply never show the spare's list. A
manager that hasn't seen one keeps trusting the old key. Either alone isn't enough: with only the key they can't publish,
and with only the site they can't sign. If both keys are lost, people must download a new manager by hand.

## What the signature doesn't cover

Only Windows. Nobody should read "the feeds are signed" as more than that:

| | How it is protected |
| --- | --- |
| Windows app list, feeds, installers | **This signature**, through the chain of checksums |
| Icons and release notes shown for Windows apps | Not covered. They only change what is shown, but the manager must treat them as untrusted |
| Flatpak, APT | The channel's OpenPGP key, as today |
| F-Droid | Its own signing key, as today |
| Jellyfin plug-ins | **Not signed.** The list carries checksums only |
| Container images | Their digests; not part of this site |

## The exact form (for icesuite-release)

Built and tested in the manager with keys made inside the tests (`src/core/signedlist.cpp`); nothing uses it yet.

**The list,** `windows/index.json`:

- UTF-8 without a byte order mark. Spaces and line endings don't matter, but not one byte may change after the signing. So sign last, and no step
  afterwards (Git, a formatter) may touch the file.
- Required: `indexVersion`, `channel`, `updated`, `apps`, and in a signed list also `sequence`, `signedAt` and `expires`.
- `sequence`: a whole number, one more than in the list before, at least 1 and at most 9007199254740991. **The manager refuses a jump of more than
  100,000** over the last one it accepted, or over the lowest one built in. At ten lists a day that is 27 years of missed lists, and one
  slip or one thief can't use up all numbers with a single list. It doesn't help against a stolen key; that is what the spare is for.
- `signedAt` and `expires`: with their time zone, such as `2027-03-03T12:00:00Z`. `signedAt` is the time of the signing, not ahead of it. `expires` is
  later, by at most 30 days for test and 180 for stable; the manager refuses a list that lasts longer.
- Each app once, with `feedSha256`: the SHA-256 of its feed's bytes exactly as the site serves them, 64 lowercase hex digits. So the feeds
  are finished first. An app without it is left out; the same app twice makes the whole list unusable.

**The signature,** `windows/index.json.sig`: what `openssl dgst -sha256 -sign KEY windows/index.json` writes, as it is: one signature,
binary DER, at most 72 bytes, nothing before or behind it.

**The public key** in the manager: 64 bytes, X then Y, each 32 bytes with the highest byte first, without the `04` that other programs put in front.
Each key has the lowest number that the manager accepts from it.

**Whose keys:** they are a part of the channel (`src/core/channel.h`), from one table. No key may be in it twice, as main or spare, of this channel or
another; a test checks that. So the test channel's keys never open a stable list, whatever that list says about itself. They come from
nowhere else, and another source (`--channel-url`) needs the same signature.

## What is kept on the PC

One file for each channel, `lists/<channel>.json` in the manager's own folder of this user (`src/core/liststore.h`): the list, its signature and what is
remembered.

- **Accepting** happens with a lock: read the file, check the new list against it, write it under another name, rename. So of two managers the second one sees
  what the first accepted: the highest number, and a retired key stays retired. If it can't be written, the list doesn't count and the one before stays.
- **Looking at the kept list again** at a start checks its signature, but renews nothing. Only a list that the server sent starts the 30 days anew.
- **The answer "may install"** is about exactly one list, by number and checksum. If another one was accepted meanwhile, the person is asked again.
- **Damaged or gone:** nothing installs until the server sent a list. If only what is remembered is damaged, the list is still shown. What is lost with
  it: a retired key counts again until the spare's list is seen once more, an older list is accepted again, and the 30 days start anew. What
  still holds: the keys, the lowest numbers and the build date in the manager, and the list's own end. Somebody who can delete this file
  runs programs as the same user and could do more without us. After a stolen key, a new manager without it is therefore due soon.

**Two details decided while building:**

- **What is remembered goes by the key itself,** not by "main" and "spare". The next manager brings a new pair with the old spare as its main
  key, and a retired key must stay retired.
- **This PC's clock alone is never remembered as a known time,** only signed dates and times that our server confirmed within a day. Otherwise a clock that
  once ran years ahead would make the right time look wrong ever after, and nothing could be installed.

**Order:** the owner agrees (row 2n); icesuite-release adds the fields and the signing step; the owner makes the keys in the
stable-key sitting; the manager requires the signature from its next version. The manager's checking code may be written
earlier, against keys made inside a test run and never stored.
