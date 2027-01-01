# icesuite-manager

The IceSuite manager for Windows: a small Qt 6 / QML app that lists IceSuite's Windows apps from a channel's feed,
installs, updates and removes them, and keeps itself up to date. IceSuite's apps reach Windows only through it or as
downloads from their GitHub releases.

## Goals

- One place to install and update every IceSuite Windows app, from the test channel today and the stable channel in
  Round 2.
- Nothing runs before it is checked: every installer's SHA-256 against the feed, and its signature against the
  publisher the feed names (unsigned builds only on the test channel).
- Per-user installs by default, per-machine only when allowed, through Windows' own prompt.
- Built to the Microsoft Store's rules for traditional installers, so a later listing needs no rework.

Done when 1.0 installs and updates IceFin Player and IceBreaker from the test channel. See [docs/PLAN.md](docs/PLAN.md).

## Screenshots

None yet: P0 is a plain list. The IceSuite look arrives with IceTheme's QML receiver (P2).

## Features

- P0: lists the channel's apps from `windows/index.json` and each app's feed (feed v1), and says which can be
  installed.
- P1: installs, updates, repairs and removes apps for the current user. Each download is checked before it runs.
- Later: installs for everyone on the PC, and the manager's own updates.

## Building

Windows only, with Qt 6.8 (MSVC 2022) and CMake 3.21+. Tests run in CI and the Windows lab guest, never on the
host:

```powershell
cmake -S . -B build -DCMAKE_PREFIX_PATH=C:\Qt\6.8.3\msvc2022_64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

`IceSuiteManager --channel-url <site>` reads another channel (for example `tests/fixtures/channel`), and
`--list-and-exit <file>` writes what it listed and quits.

## Documentation

- [Plan](docs/PLAN.md) and [decision & action log](docs/DECISIONS.md)
- [Feed fields proposal](docs/FEED-PROPOSAL.md)
- Design pages: [installer runner](docs/design/RUNNER.md), [all-user installs](docs/design/ELEVATED-INSTALL.md),
  [withdrawn certificates](docs/design/REVOCATION.md), [feed signing](docs/design/FEED-SIGNING.md)
- [Usage plan](docs/USAGE-PLAN.md) and the [standards this repository follows](docs/standards/)
- [Changelog](docs/CHANGELOG.md)

## License

GPL-3.0. See [LICENSE](LICENSE).
