# Proposal: the manager's four feed fields and `windows/index.json`

Status: **proposed to icesuite-release through the coordinating session, 31 Dec 2026.** Nothing here changes
icesuite-release until it is agreed. The manager already parses these fields when they are present, and still lists an
app whose feed lacks them, without offering to install it (`src/core/feed.h`).

All four are **new optional fields inside feed version 1**: the v1 contract allows new optional fields, and managers
ignore fields they don't know. No `feedVersion: 2` is needed. icesuite-release's schema
(`schemas/windows-feed-v1.schema.json`, `additionalProperties: false`) would list them, and `publish-windows` would
write them from the app's release manifest.

## The four fields

### 1. How to run the installer: `installers[].silentArgs`

```json
"silentArgs": ["/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART"]
```

- A list of arguments, never one string, so nothing is ever split or quoted by guesswork.
- Required for `type: "exe"`. For `msi`, `msix` and `zip` the manager knows how to run them quietly (`msiexec /qn`
  with a log, the package manager API, unpacking), so the field is absent there.
- For the shared Inno Setup script (`tools/windows/installer.iss`), `windows.yml` writes the value above.

### 2. Where it can install: `installers[].scopes`

```json
"scopes": { "user": ["/CURRENTUSER"], "machine": ["/ALLUSERS"] }
```

- Each key is a scope the installer supports; each value holds the extra arguments that scope needs (empty for
  `msi`, where the manager sets `ALLUSERS`/`MSIINSTALLPERUSER` itself).
- The manager offers only the listed scopes. Per user is the default; per machine only when the user has allowed
  it in settings, through Windows' own admin prompt.
- **One change this needs in icesuite-release's installer script:** it has `PrivilegesRequiredOverridesAllowed=dialog`.
  For `/ALLUSERS` and `/CURRENTUSER` to be honoured from the command line, it should be
  `PrivilegesRequiredOverridesAllowed=commandline dialog`. Until then, the feed should list only `user`.

### 3. How Windows will list it: `installers[].identity`

```json
"identity": { "uninstallKey": "IceSuite.icesuite-hello-qt_is1" }
```

- Exactly one of `uninstallKey` (an `.exe` installer's key name under `…\CurrentVersion\Uninstall`, in HKCU or HKLM
  by scope), `productCode` (`.msi`) or `packageFamilyName` (`.msix`).
- For the shared Inno Setup script it is `<AppId>_is1`, and `windows.yml` already knows the AppId (`IceSuite.<app>`
  by default), so it can write it.
- The inventory reads the installed version back from that entry. An install only counts as done when the version
  matches, and P3's adoption finds apps installed by hand from GitHub the same way.
- It must be a single key name; the manager refuses one containing `\` or `/`.

### 4. Who must have signed it: top-level `publisher`

```json
"publisher": { "subject": "CN=<the SignPath certificate's subject>" }
```

- The expected Authenticode subject for every signed installer in this feed. The verifier refuses a signed installer
  whose signer differs, and refuses an installer that claims `signed: true` but isn't.
- An unsigned installer passes only when the feed's `channel` is `test` and the release says `signed: false`. That
  is the binding plan's rule, so stable never accepts an unsigned build.
- Absent until SignPath is in. While it's absent, the manager installs only unsigned test-channel releases.

## `windows/index.json`

The channel-level catalog, so the manager's catalog is one fetch:

```json
{
  "indexVersion": 1,
  "channel": "test",
  "updated": "2026-12-31T12:00:00Z",
  "apps": [
    {
      "app": "icesuite-hello-qt",
      "name": "IceSuite Hello Qt",
      "summary": "The pipeline's sample Qt app",
      "icon": "../icons/icesuite-hello-qt.svg",
      "feed": "icesuite-hello-qt.json",
      "version": "0.1.1",
      "minManagerVersion": "0.1.0"
    }
  ]
}
```

- `publish-windows` (and `build-site`) regenerates it from every `windows/<app>.json` on the site, so it can never
  disagree with the feeds. `summary` and `icon` come from the catalog.
- `feed` and `icon` are relative to the index. The manager refuses a feed address that leaves the channel's site.
- `version` and `minManagerVersion` are the newest release's, so the catalog shows them without waiting for each feed.
- It is signed like the feeds once P3 signs `windows/<app>.json` (`windows/index.json.sig`), and the manager will
  verify both.

## What the manager does with a feed that lacks them

| Missing | Effect |
| --- | --- |
| `index.json` | The catalog can't load. The manager reports it and shows nothing (no guessing of app names) |
| `silentArgs` on an `.exe` | Listed, not installable |
| `scopes` | Listed, not installable |
| `identity` | Listed, not installable (the manager couldn't confirm an install) |
| `publisher` | Only unsigned test-channel releases are installable |
