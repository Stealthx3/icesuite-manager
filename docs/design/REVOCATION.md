# When Windows can't check whether a signing certificate was withdrawn

Status: **agreed by the coordinating session on 31 Dec 2026** (the owner may overrule). **Built on 1 Jan 2027
for one user and ready for all users, without the warning:** the verifier builds the chain itself and refuses a withdrawn certificate and one
that nobody can say anything about. No publisher is pinned yet, so no signed file passes anyway.

A signing certificate can be withdrawn (revoked) after a theft or misuse. Checking needs the internet, unless Windows
still holds a recent answer. The question is what the manager does when there is no answer.

## How it is built, and what that leaves out

- `verify()` asks only after everything else was right: size, checksum, signature, publisher. So a file that is refused anyway asks nobody.
- **Withdrawn is withdrawn**, also when that happened after the file was signed. Windows' documentation lets a file with a timestamp from before
  that date pass (not measured). We don't. What that can cost is under "A certificate we share".
- The signer and everyone above it are asked about, except the root, which nobody can withdraw. A certificate that names no address to ask
  counts as "no answer".
- **Not tested:** that a root certificate added by the user counts for nothing for all users. On the test runner Windows itself ignores one
  that is written past its own question, so there was none to refuse. It has to be tried before installs for all users are built.
- **Not asked about:** the certificate of the timestamp. And a test with a signer whose certificate has run out, with a timestamp from
  before, is still missing; it has to come before the first publisher is pinned.

- **"Try again" helps after some seconds, not at once.** Windows remembers briefly that there was no answer, and asks nobody until then.
  Neither `pftCacheResync` nor a chain engine of our own gets past that (both tried on the test runner), so the manager does nothing about it.

## A certificate we share

SignPath signs every project with the same certificate, its own. So if another project misuses it and it is withdrawn:

- No installer signed with it starts any more, whoever's it is: no install, no update, and no repair. That is all our apps at once.
- Apps that are installed already keep running, and can still be removed.
- It lasts until SignPath has a new certificate and we have built, signed and published every app again with it. If the pin
  names the certificate's key or issuer, a new manager is needed, too, and the old one can't install it: people download it by hand.

**What we'd do:** say so on the download page, publish again once there is a new certificate, and not loosen the rule in between. Somebody who has
the stolen key can sign whatever they like, and nobody can tell it from ours. The way out is the signed app list: it names the exact file,
so the owner could then decide to let it vouch where the certificate can't.

**For the owner, with the decision about SignPath:** is this risk acceptable? To ask SignPath: is the certificate shared between
projects, and how fast is a new one there?

## What others learn when we ask

Only when a signed file passed every other check, so not today: no publisher is pinned.

- **The certificate authority** sees the PC's internet address and the time. If it is asked about one certificate (OCSP), it also sees which one. If
  its whole list is fetched, only which list. The certificate is the publisher's, so it says "somebody here installs something from them", not which app.
- **The network in between** can usually see the same, because these questions mostly go over plain HTTP. The answers are signed, so it can't change them.
- **We** learn nothing, and the manager adds nothing about the person to the question. Windows asks, as it does for other programs.

That belongs in the privacy text of the first version with signed apps.

## What others do

| Who | What happens offline | How we know |
| --- | --- | --- |
| **Windows** (`WinVerifyTrust`, what the manager calls today) | Accepts the file and says nothing | Measured, below. Its default policy (`0x23C00`) trusts publishers when the source is offline, and it is kept per user, so any program running as the user can change it |
| **winget**, `.exe` and `.msi` | Never asks: it compares the SHA-256 with its catalog and doesn't check the signature | Its source, `DownloadFlow.cpp` |
| **winget**, its own catalog and `.msix` | Uses only answers Windows already holds, never the network; no answer counts as fine | Its source, `MsixInfo.cpp`, with the Windows default above |
| **Microsoft's advice** for web servers | Treat it as best effort and ignore "offline" | `CertGetCertificateChain`, Remarks |

**Measured** on GitHub's Windows Server 2025 runner with Microsoft's signed `pwsh.exe`
([run](https://github.com/Stealthx3/icesuite-manager/actions/runs/52951595280)):

| Situation | `WinVerifyTrust` | Chain built by hand |
| --- | --- | --- |
| Online | valid | good |
| Server blocked, answer held from a moment before | valid | good |
| Server blocked, nothing held | **valid** | **unknown** |

So the reviewer was right, and building the chain ourselves does tell the cases apart. This is one file on one Windows
version. How SmartScreen and the admin prompt behave offline was not tested.

## Who this affects

Few people. An installer comes from GitHub, so someone fully offline has nothing to install. What remains:

- a network that allows GitHub but blocks the certificate server (company filters, hotel sign-in pages);
- an outage at the certificate authority;
- someone deliberately blocking the check, to pass off a stolen, withdrawn certificate. This is the case that counts.

"Offline with a recent answer" mostly solves itself: Windows keeps each answer until the date the authority gave it. The
lists seen in the measurement ran for 8 days and for 3 months. Answers are signed by the authority, so nobody can forge one.

## The choices, when there is no answer

| Choice | For the person | Against a withdrawn certificate |
| --- | --- | --- |
| **Refuse** | Can't install until the network allows it, through no fault of their own | Safe |
| **Warn and allow** | Can go on, after a question few can judge | Weak: people click through |
| **Allow if a recent answer is held** | Notices nothing | As good as the answer's age, set by the authority. Needs no record of our own, which a program running as the user could fake |

## The rules

| | Install for me | Install for all users | Automatic update |
| --- | --- | --- | --- |
| Withdrawn | Refuse | Refuse | Refuse, and say so |
| Answer held and still in date | Allow | Allow | Allow |
| **No answer** | **Warn; the safe choice is preselected** | **Refuse** | **Wait and try again later** |

- **The warning stays switched off in code until feeds are signed.** Until then, no answer means refuse for everyone, so the
  warning can't be reached by accident. Once feeds are signed, the feed's signature already vouches for the exact file and
  revocation is a second line.
- For all users, use the computer's certificate lists, not the user's, so a root certificate added by the user counts
  for nothing.
- Wait at most 10 seconds for an answer in total. Windows' default is up to 15 seconds per address.
- The warning says what to do, not what a certificate is: "The safety check for this app couldn't be completed. Is your PC's
  date right? If it is, this network may be blocking the check: try again on another network, or later." The preselected button is **Not now**; the other
  is **Install anyway**.
