# icesuite-manager plan

The binding plan is the IceSuite planning folder's `plan/components/manager.md` (Phases, Design, Decisions and Risks).
This file tracks it as checkboxes. Dates are forecasts; work starts when its dependencies are ready (owner, 24 Dec).

## P0 Skeleton
- [x] Repository set up locally: GPL-3.0, public identity, devkit 1.3.2 pin, vendored standards, decision log
- [x] Qt 6 / QML app in a plain QML style (IceTheme's receiver comes later; plan, Risks)
- [x] Feed parser for feed v1 and the proposed index, tolerant of missing, wrong and newer fields
- [x] Feed client: `windows/index.json`, then each app's feed; one bad feed never breaks the catalog
- [x] Unit tests (versions, feed parsing, feed client against a fixture channel)
- [x] Windows CI workflow (build, tests, deploy, smoke run), ready for when the GitHub repository exists
- [ ] The four feed fields and `windows/index.json` agreed with icesuite-release (docs/FEED-PROPOSAL.md)
- [ ] GitHub repository `Stealthx3/icesuite-manager` (the owner's), then CI green
- [ ] Gate: the app opens in the Windows guest and lists the test channel's apps from `index.json`
      (the IceSuite look follows with IceTheme's receiver)

## P1 The core
- [x] Channel override: https only (or this machine), marked in the window with what it means; feeds checked after
      redirects; percent-encoded `..` refused
- [x] Downloader: own host allow-list (GitHub release assets, the channel), every redirect hop checked; resumes or
      restarts; a partial file never gets its final name; never more bytes than the feed says
- [x] Verifier: size, SHA-256 and Authenticode through one held handle; signer must equal the channel's pin; unsigned
      means a well-formed program with no signature; tampered, untrusted, malformed or appended-to files refused
- [ ] Nothing unsigned, and nothing from a different source, is ever installed for all users (`verify()` refuses it;
      done when the runner can't start anything without that verdict)
- [ ] Installer runner: `.exe` (Inno Setup first, silent arguments and scope from the feed), `.msi`, `.msix`, `.zip`; timeout
- [x] Runner, the file it starts, for one user: a fresh private folder per run, links refused, the copy verified there and
      started by the path its handle reports, nothing beside it (for all users: with the signed helper, later)
- [x] Runner, for one user: refusals, result from the entry before and after, a record on disk and recovery after a crash
- [x] Revocation: the chain is built and checked by ourselves; withdrawn and "no answer" are refused, for everyone until feeds are signed
- [ ] Before any publisher is pinned: the five points below; signed feeds (a proposal; the keys are the owner's), product and version checked
      against the release, and the issuer or key in the pin, because SignPath Foundation signs every project as itself
- [ ] Before any publisher is pinned, each with a test (review of #24):
      1. **Clock put back:** then an old list of withdrawn certificates counts as in date. No answer if the PC's clock is earlier than the manager's
         build or the file's timestamp
      2. **A signer that has run out,** with a timestamp from before; also one that was withdrawn first and then ran out, because authorities may drop
         those from their lists
      3. **One time limit for everything:** the 10 seconds cover only the questions about withdrawal. Issuers aren't fetched at all
         (`CERT_CHAIN_DISABLE_AIA`, held ones only in both `WinVerifyTrust` calls), and a limit of our own around it
      4. **What is pinned comes from the chain that was judged** (`judgeChain`), because Windows may choose another path in `signature()`
      5. **The owner knows what a shared certificate can cost** (`docs/design/REVOCATION.md`)
- [x] Inventory: reads installed apps and versions from Windows' uninstall entries (this user and all users, both lists), by
      a key built from the app's own id; unreadable is never reported as not installed
- [x] Uninstall, the core: checks, the run, the result from what is left, recovery, deletions planned for the restart
- [x] Install, update, repair and uninstall flows in the window, for one user; refuses to update a running app
- [x] The sign-out notice: Windows is asked to hold a sign-out or shutdown while an app is being installed or removed
      **Known limit:** if the window was closed and opened again while an install still runs, nothing is held; the next start sorts
      it out. A real sign-out is on the lab list (`docs/LAB-VISIT.md`)
- [ ] Gate: the pipeline's sample Qt and Compose apps install, update and uninstall, per user and per machine, in the
      Windows guest; a wrong checksum and a wrong publisher are both refused. Evidence in `docs/gates/P1.md`
      **Owner, 31 Dec (row 2m): yes.** The samples are unsigned, so the half for all users shows the refusal for now
      **Open, not failed:** it waits for a Windows feed on the test channel, and that publish is the owner's
- [ ] Withdrawing a version, an app or a key: a proposal (`docs/design/WITHDRAWAL.md`); built with signed lists, not before
- [ ] Before installs for all users are built: a test that only the computer's own authorities count for them, not one that the user added
- [ ] After the gate: the real install for all users, tested once signed samples or signed feeds exist (owner, row 2m)
- [ ] Signing of the app list, method agreed by the owner (31 Dec, row 2n): one ECDSA P-256 signature over the whole list,
      checked by Windows itself, one key and a spare for each channel. The owner makes the keys later in their own sitting;
      until then nothing is signed or created
      - [x] The check itself, with keys made inside the tests (`src/core/signedlist.h`): signature, number, dates, the spare, 30 days
      - [x] Its limits and its memory: the keys belong to the channel, how far a number may jump, how long a list may last, one answer for one list,
            the kept list with a lock (`src/core/liststore.h`)
      - [ ] One example signed by `openssl`, read by our check
      - [ ] The manager uses it: fetches `index.json.sig`, both again once if they don't match, each feed by its checksum, the list kept on
            disk, asked with every question and again before the installer starts. The list's `withdrawn` entries

## P2 The interface (waits for IceTheme)
- [ ] Catalog, app pages, updates, settings, the first-run update question; icereport for failures
- [ ] Gate: icesuite-lab's crawler walks every screen by mouse, keyboard and pad; preview to the test channel

## P3 Updates and adoption
- [ ] Self-update; adopting apps installed from GitHub; the logon check; IceFin Player's entry
- [ ] Gate: the manager updates itself from the preview; a hand-installed sample shows as installed and updates

## P4 1.0
- [ ] IceBreaker's entry; signed builds through SignPath if approved
- [ ] Gate: IceFin Player and IceBreaker install and update through the manager from the test channel
