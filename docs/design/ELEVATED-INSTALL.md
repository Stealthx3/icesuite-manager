# Design: installing for all users

Status: **agreed by the coordinating session on 31 Dec 2026** (the owner may overrule): P1b doesn't build it. Nothing is coded.

## Not in P1b, and why

Nothing may use it yet: unsigned files are refused for all users, and no publisher is pinned. It also can't be made
safe yet, because of the manager itself:

> The manager is installed per user, in a folder that user's programs can change. If it asks for administrator rights and
> restarts itself, a changed `.exe`, or one planted Qt `.dll` beside it, runs as administrator. The admin prompt can't
> warn about it: until the manager is signed, the real one also shows "Unknown publisher".

So P1b builds the per-user runner and shows the refusal for all users. The part below waits for a signed manager and
signed feeds.

## The elevated part, when it comes

**A separate, small program,** not the manager: signed, no Qt, no `.dll` of its own, and told to load Windows' own
libraries from the system folder only.

**It believes nothing it is told.** The manager passes an app, a version and a path. The helper reads the signed app
list, checks its signature with its own built-in key, and takes the checksum, publisher and arguments from there.

**The private copy, step by step:**

1. Make a new folder with a random name under Program Files, where only administrators can create anything, so nobody can
   prepare the place beforehand. Full access for administrators and the system, none for anyone else, nothing inherited.
2. Open the source without following links, and refuse it if it is one. Copy it to a new file; never overwrite.
3. Open the copy the way `VerifiedFile` does and run the full check on it. The source no longer matters.
4. Ask the handle for its real path, and refuse it unless it is inside the new folder.
5. Start exactly that path, with the system folder as working folder. The installer's own folder holds nothing else, so no
   `.dll` can be waiting beside it. Inno Setup unpacks a second program and runs that, so it gets a separate, equally
   protected TEMP folder next to it, and a clean environment.
6. Hold the file open until the installer ends, then delete both folders. A leftover is removed at the next run, unless its
   installer still runs.
7. **Refuse a downgrade itself.** Any program on the PC can hand the helper an old, properly signed version with a known
   hole. So it compares the installed version, the signed list and the file's own version, and never takes "the person
   asked for it" from the manager.

**To prove on Windows:** a normal user can't write to, rename or replace anything in the folder at any step; a link as
source is refused; a planted `.dll` in the download folder isn't loaded; where Inno Setup unpacks its own temporary
files when it runs elevated.

## Per user, in P1b

See [RUNNER.md](RUNNER.md). The private copy there stops accidents, downloads that change under us and planted `.dll` files
in Downloads. It can't stop a program already running as that user, and neither can anything else the manager does.
