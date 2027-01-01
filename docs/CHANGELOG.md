# Changelog

All notable changes to this project are documented here. Format: [Keep a Changelog](https://keepachangelog.com/en/1.1.0/); versions follow [SemVer](https://semver.org/).

## [Unreleased]

### Added

- Project structure per REPO-STRUCTURE-STANDARD.
- P0: the Qt 6 / QML app in a plain style, listing a channel's Windows apps; the feed parser (feed v1, the proposed
  fields and `windows/index.json`) and feed client; unit tests; Windows CI.
- P1a: the downloader and the verifier (SHA-256 and Authenticode through one locked handle, signer pinned per
  channel); a banner and no per-machine installs when the channel's source is overridden; redirect checks.
- P1a.2, after the security review: a feed may pass only listed switches to an installer; a different source must be
  https or this machine; nothing unsigned and nothing from a different source passes for an all-user install; a strict
  reader of the program's own header, which also refuses data appended after a signature (CVE-2013-3900); a size
  limit, and only 200 or 206 counts as a download; feed text is always shown as plain text; a failed app list keeps
  its reason on screen.
- P1b.0, after the second review: the manager always adds the installer's scope switch itself; only `.exe` installers
  pass, and only when the file is a program; the 4 MB limit on app lists works (it never did); sources with backslashes
  are refused.
- P1b.1: the inventory. The window shows which apps are installed, for whom, in which version, and whether a newer one is
  offered. It only reads.
- P1b.2: the core can install one app for one user, check the result and sort out an install that a crash interrupted. The
  manager adds every safety switch itself. Nothing in the window uses it yet.
  After the second security read: an installer the manager may not look at counts as still running, interrupted installs are
  sorted out side by side, and the banner for a different source no longer shows a folder's path.
  After the third: another account's installer no longer holds up anyone else's install, closing the window starts nothing
  any more, and what can't be sorted out is told at once, with what helps.
- P1b.3: the core can remove one app for one user with the app's own uninstaller, and says what is left. A removal that
  stopped halfway is remembered, and can be finished or repaired. Before an install the manager looks whether Windows is
  about to delete files in the app's folder at the next restart. Nothing in the window uses it yet.
  An install whose first program was ended is now offered for repair instead of called failed.
- P1c: the window installs, updates, repairs and removes an app for one user. It asks before anything starts, says what came of
  it and offers what helps. At the start it tells what an earlier run left unfinished. An old removal is named with its folder
  before it can be forgotten.
  While an app is being installed or removed, Windows is asked to hold a sign-out or shutdown, with the reason. The person can
  go on anyway; the record then stays for the next start. CI keeps pictures of the window.
  The window works with the keyboard alone: a new question takes the keyboard from its app and is read first; someone at another
  app only hears it. A button that has just appeared or moved takes no key, and neither does a key that is held down. The question before removing, or before an older version, starts on the no. Errors have a
  sign and a heading, and are announced as errors. Row buttons
  name their app for screen readers. "Try again" takes the channel's current list and asks anew when it offers another version.
  The last list stays without the network. One that is an hour old, or couldn't be refreshed, says when it came, and is
  refreshed when the window is opened again or the PC wakes up. Apps that are installed for this user are shown from Windows'
  own list, also when the channel doesn't have them or was never reached, so that they can still be removed. An administrator is refused before
  anything is asked or fetched. While one old installer still runs, the others' state is told.
- Withdrawn certificates: before a signed installer runs, the manager asks the authorities itself, for at most 10 seconds. A withdrawn
  certificate is refused, and so is one that nobody can say anything about; then the message says to try another network.
