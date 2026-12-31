# Changelog

All notable changes to this project are documented here. Format: [Keep a Changelog](https://keepachangelog.com/en/1.1.0/); versions follow [SemVer](https://semver.org/).

## [Unreleased]

### Added

- Project structure per REPO-STRUCTURE-STANDARD.
- P0: the Qt 6 / QML app in a plain style, listing a channel's Windows apps; the feed parser (feed v1, the proposed
  fields and `windows/index.json`) and feed client; unit tests; Windows CI.
- P1a: the downloader and the verifier (SHA-256 and Authenticode through one locked handle, signer pinned per
  channel); a banner and no per-machine installs when the channel's source is overridden; redirect checks.
