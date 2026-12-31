# Decision & action log

User decisions and actions on this project, oldest first. Maintained by Claude per REPO-STRUCTURE-STANDARD;
add entries with `node scripts/repo-check.mjs log <kind> "<text>" --why "<reason>"`.

- **2026-12-31** · action · Adopted REPO-STRUCTURE-STANDARD v1.1 — _why:_ standard included in the project
- **2026-12-31** · decision · Owner, 29 Nov (binding plan): Qt 6 and QML with IceTheme's QML receiver; per-user installs by default, per-machine as a setting (admin prompt); automatic updates asked on first launch, nothing preselected; public, GPL-3.0. Owner, 28 Nov: the manager goes everywhere, the Store included; apps only through it or GitHub. SignPath for signing; unsigned builds only on the test channel. Owner, 24 Dec: Inno Setup .exe installers for now (row 44) — _why:_ recorded from plan/components/manager.md and chapter 6
- **2026-12-31** · decision · Claude, 31 Dec (owner's veto open): P0 starts in Qt Quick Controls' plain Basic style; IceTheme's receiver replaces it when released (plan, Risks) — _why:_ the look isn't on the critical path
- **2026-12-31** · decision · Claude, 31 Dec (owner's veto open): the four feed fields are proposed as optional v1 fields (installers[].silentArgs, installers[].scopes, installers[].identity, top-level publisher) plus windows/index.json, in docs/FEED-PROPOSAL.md; an app whose feed lacks them is listed, not installable — _why:_ plan: 'What the feed needs to add'; agreed through the coordinating session, never by editing icesuite-release
- **2026-12-31** · decision · Claude, 31 Dec (owner's veto open): the manager's tests run on GitHub's Windows runner (signed-in desktop) as far as possible, the Windows lab guest for what needs it (per-machine installs, the P1 gate); a --list-and-exit option lets CI and the lab check the P0 gate unattended — _why:_ coordinating session, 31 Dec: Windows sessions share one lab slot
