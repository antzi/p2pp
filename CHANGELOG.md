# Changelog

Peeria follows semantic versioning for the application and node packages:

- **Major** (`X.0.0`): incompatible protocol/storage/identity changes.
- **Minor** (`x.Y.0`): significant redesign or new user-facing functionality.
- **Patch** (`x.y.Z`): backwards-compatible fixes and small improvements.

Significant redesigns and new functionality must bump the version in
`VERSION` and the CMake `project(... VERSION ...)` declaration. The desktop app
and Node report their version and include a best-effort update check that
recommends upgrading when the latest published version is newer.

## 0.2.0 — 2026-12-21

- Added signed catalog post comments and threaded replies (`comment` feed
  entries, `/api/catalog/comments`, desktop Feed comment/reply UI, Node Web UI
  comment threads, catalog sync across delegated devices).
- Added desktop and Node version reporting plus update checks that recommend
  upgrading when a newer version is available.
- Added identity-anchored recovery, offsite encrypted backup vaults, encrypted
  operational-state snapshots, desktop own-device encrypted sync, standalone ↔
  dedicated-server identity migration, automatic compromise rotation, and
  first-run identity-anchor onboarding.
- Added queued AI-assistance design (`AI.md`).

## 0.1.0 — initial public baseline

- Core P2P identity/catalog/messaging foundation and Linux desktop/headless
  Peeria Node packages.
