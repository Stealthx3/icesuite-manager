# CLAUDE.md — icesuite-manager

The IceSuite manager for Windows: Qt 6 / QML, a C++ core (`src/core`: feed client, downloader, verifier, installer runner, inventory) and the QML interface (`src/app`). Read `docs/USAGE-PLAN.md` (its handoff first), `docs/PLAN.md`, `docs/DECISIONS.md` and the binding plan (IceSuite planning folder, `plan/components/manager.md`).

## Standards (vendored in docs/standards/)
- `TOKEN-USAGE-OPTIMIZATION-STANDARD.md` v1.4: route work per `docs/USAGE-PLAN.md`.
- `PII-REDACTION-STANDARD.md` v1.2: placeholders only; `icesuite pii scan` before every push.
- `REPO-STRUCTURE-STANDARD.md` v1.1: `icesuite repo-check check`; log decisions with `icesuite repo-check log`.
- `VM-LAB-STANDARD.md` v1.6: build and test only in CI (GitHub's Windows runner) or the Windows lab guest, never on the host. Windows sessions share one lab slot: ask the coordinating session before starting a guest.

## Rules
- Branch, then commit; one branch per piece; public identity repo-locally. No force-pushes or history rewrites.
- The feed belongs to icesuite-release: propose changes through the coordinating session, never edit it.
- Trust comes from the configured channel (`src/core/channel.h`), never from a feed.
- Nothing runs before it is verified (SHA-256, then signer), and the bytes verified are the bytes run; unsigned only on the test channel.
- No keys, certificates or credentials of any kind.
