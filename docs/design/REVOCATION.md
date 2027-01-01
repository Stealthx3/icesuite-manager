# When Windows can't check whether a signing certificate was withdrawn

Status: **agreed by the coordinating session on 31 Dec 2026** (the owner may overrule). **Built on 1 Jan 2027
for one user and ready for all users, without the warning:** the verifier builds the chain itself and refuses a withdrawn certificate and one
that nobody can say anything about. No publisher is pinned yet, so no signed file passes anyway.

A signing certificate can be withdrawn (revoked) after a theft or misuse. Checking needs the internet, unless Windows
still holds a recent answer. The question is what the manager does when there is no answer.

## How it is built, and what that leaves out

- `verify()` asks only after everything else was right: size, checksum, signature, publisher. So a file that is refused anyway asks nobody.
- **Withdrawn is withdrawn**, also when that happened after the file was signed. Windows' documentation lets a file with a timestamp from before
  that date pass (not measured). We don't: a new build costs us little.
- The signer and everyone above it are asked about, except the root, which nobody can withdraw. A certificate that names no address to ask
  counts as "no answer".
- **Not tested:** that a root certificate added by the user counts for nothing for all users. On the test runner Windows itself ignores one
  that is written past its own question, so there was none to refuse. It has to be tried before installs for all users are built.
- **Not asked about:** the certificate of the timestamp. And a test with a signer whose certificate has run out, with a timestamp from
  before, is still missing; it has to come before the first publisher is pinned.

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
- The warning says what to do, not what a certificate is: "The safety check for this app couldn't be completed. This
  network may be blocking it. Try again on another network, or later." The preselected button is **Not now**; the other
  is **Install anyway**.
