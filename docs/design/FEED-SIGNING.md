# Proposal: sign the channel's app list

Status: **proposed to icesuite-release through the coordinating session, 31 Dec 2026.** No key exists, and none is
created by this proposal. The keys are the owner's.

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

The manager carries both public keys of its channel, so switching to the spare needs no update first. A manager update
then drops the old key.

**What it protects, and what it doesn't**

- Protects against: a changed Pages site, a swapped release file, an old list replayed, updates held back.
- Doesn't protect against: someone who controls icesuite-release's `main` or its environment. On the test channel that is
  enough to sign. On stable, the owner's review stands in between.
- So on the test channel a signed list means "our publisher put it there", not "a person checked it". Whether that is
  enough to install unsigned test builds for all users is a separate decision. I recommend no.

**Before a publisher is pinned**, the manager also checks that the installer's product name and version match the
release (SignPath requires both to be set), and pins the certificate's issuer with its subject. To ask SignPath: is the
certificate shared between projects? If so, another project's misuse could get ours withdrawn too.

**The cost: `expires` needs a routine.** With 30 days, the publisher must re-sign at least monthly even when nothing is
published. A weekly scheduled run does it, but GitHub stops scheduled runs in a public repository after 60 days without
activity. The manager should therefore warn first, and refuse new installs only after the date.

**Order:** the owner agrees; icesuite-release adds the fields and the signing step, tested with throwaway keys; the owner
makes the keys in the stable-key sitting; the manager requires the signature from its next version.
