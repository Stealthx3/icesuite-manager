# Usage Plan — icesuite-manager
_Standard: TOKEN-USAGE-OPTIMIZATION-STANDARD v1.4 · Created 2026-12-31_
_Plan: Claude Max; weekly reset and the project's share follow the suite plan (SUITE-USAGE-PLAN.md)_

## Routing (A)
Project default effort: medium (`.claude/settings.json` → `effortLevel` is not set yet: creating that file was blocked
by this session's permission mode, so it waits for the owner)
| Task type | Tier | Effort | Why |
|---|---|---|---|
| Design (feed fields, verifier rules, installer runner) | opus | high | security-relevant, and other repos build on it |
| Review of verifier, runner and self-update changes | opus | high | a mistake runs untrusted code |
| Executing planned code (core parts, QML, tests) | sonnet | medium | the default build work |
| Reading CI logs, inventories | haiku | low | conclusion only |
| Mechanical edits (changelog, decision log) | haiku | low | fully specified |

## Agents (B)
None defined yet; general-purpose agents get the model and effort from the table above and this usage block.

## Tools (C)
| Tool | Path | Scope | Replaces |
|---|---|---|---|
| --list-and-exit | src/app/main.cpp | project | watching the window to check the catalog loaded |
| ci-results.sh | scripts/ci-results.sh | project | reading whole CI logs for the test results |
| icesuite (devkit 1.3.2) | ../icesuite-devkit | shared | PII scan, repo check, lab |
Candidates to watch: a PowerShell gate script for P1 (install, update, uninstall per scope, with evidence output).

## Pacing (D)
| Session | Covers | Size | Checkpoint |
|---|---|---|---|
| 1 (31 Dec) | P0 locally, feed proposal | M | branch sent to the coordinator |
| 2 | P1 core (downloader, verifier, runner, inventory) | L | unit tests green in CI |
| 3 | P1 gate in the Windows guest (shared slot) | M | docs/gates/P1.md |

## Context (E)
- Never read by default: `build/`, `dist/`, `docs/standards/` (vendored), full CI logs.
- On-demand docs: `docs/PLAN.md`, `docs/FEED-PROPOSAL.md`, icesuite-release's `docs/WINDOWS-FEED.md` (read only).
- CLAUDE.md line budget: 60 (none yet: its text is proposed to the owner through the coordinating session).

## Log
- 2026-12-31 — Plan created. P0 written on opus (design and core types), no slides.

## Handoff
P0 is on branch `feat/p0-skeleton`, not built yet: building needs CI (the GitHub repository, the owner's) or the
Windows guest (a shared slot through the coordinating session). Next: P1's downloader and verifier, unit-tested in CI.
