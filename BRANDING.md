# Peeria — Brand Identity

> **Your people. Your media. Your network — nobody else's.**

## Name

- **Product name:** Peeria
- **Lowercase form** (binaries, packages, data dir): `peeria`
- **Repository:** `p2pp` (kept for continuity; the working name was p2pp)
- **Fallback name** if domains/trademarks conflict: **Peerdom**
- **Origin:** "peer" + "-ia" (a place/land) — *the land of peers*.

## Positioning

**Peeria is a social, media‑sharing and messaging app that belongs to its users — independent of any service provider and censorship‑free by architecture.**

Peeria replaces the parts of a social network that depend on a company — the account server, the feed host, the file host, the message relay — with direct peer‑to‑peer connections. There is no central service to sign up to, pay, or shut down.

### Brand pillars

1. **Independent & censorship‑free** *(primary message)* — no central provider, no account gatekeeper, no phone number or e‑mail required. Peer discovery runs over the BitTorrent DHT, LAN discovery and relayed store‑and‑forward messages.
2. **Social, media & messaging** — a familiar feed, chats, contacts and transfers so switching from mainstream apps is effortless.
3. **Resilient by replication** — everything published is cached at peers and can be mirrored by personal **Peeria Node** servers. Content remains available as long as at least one peer holds a copy, making it very hard to delete.
4. **Private‑ready** — identity is built on Ed25519 key pairs, so end‑to‑end encryption and stronger privacy can be added later without changing the architecture (driven by user demand).

## Voice & tone

- **Friendly, mainstream, confident** — like a modern messaging/social app, not a crypto or hacker tool.
- Plain language; avoid jargon in the UI (say "shared by your contacts", not "DHT announced").
- Emphasise independence without sounding militant.

### Approved messaging

- **Tagline:** *Your people. Your media. Your network — nobody else's.*
- Alternate lines:
  - *Independent by design. Share without gatekeepers.*
  - *No provider. No gatekeepers. Just peers.*
  - *Your network, your rules.*
- **Short description (app stores / repo):** *Peeria is an independent, censorship‑free peer‑to‑peer social network for sharing media and messaging your contacts — no central server, no account provider, no gatekeepers.*
- **Long description:** *Peeria combines a familiar social feed, private messaging, contact management and a full BitTorrent client into one peer‑to‑peer app. Your identity is a cryptographic key pair; your contacts' media is exchanged directly between peers and cached across the network. Run a Peeria Node on your own server to back up everything you publish — content stays available as long as at least one peer holds a copy.*

### Copy discipline

Say:
- "available as long as at least one peer holds a copy"
- "very hard to censor or erase"
- "independent of any service provider"

Avoid promising "impossible to delete" or absolute anonymity.

## Product naming

| Product | Meaning |
|---|---|
| **Peeria** | The app family (desktop, mobile) |
| **Peeria Node** | The always‑on headless personal backup/seed server (`p2ppd`), for VPS/NAS/Raspberry Pi |
| **Feed** | Timeline of media shared by contacts (replaces "Browse") |
| **Messages** | Chat with contacts |
| **People** | Contacts, connectivity status, auto‑download settings |
| **Transfers** | Unified downloads + seeding list |
| **Profile** | Identity, display name, shared profile magnet |
| **Settings** | Auto‑share folder, theme, notifications, network |

## Visual identity

- **Theme:** dark‑first, modern social app; light mode optional. Neutral charcoal/navy surfaces with a **teal/cyan accent**, rounded corners (8–12 px), 8‑pt spacing grid, Inter/system typography.
- **Semantic colours:** green = seeding, blue = downloading, amber = stalled/queued, red = error.
- **Logo direction:** rounded wordmark; two overlapping speech‑bubble/people dots forming a "P" inside a ring of peer nodes.
- **Iconography:** consistent line/solid icon set (e.g. Lucide/Feather style).
- **Layout:** adaptive shell — left navigation rail on desktop, bottom tab bar on mobile.

## Rename scope (from p2pp to Peeria)

When the rename is implemented:
- User‑facing strings: window title, about, tabs, notifications, installer names, `.desktop` entry, icons.
- Data: default data directory `~/.peeria` (migrate from `~/.p2pp`), default DB/log paths.
- Packaging IDs: Linux app id (`app.peeria.Peeria`), macOS/iOS bundle id, Android `applicationId`.
- Wire identifiers (`p2pp_pk`, `P2PPD1`, `-p2pp` peer prefix, extension keys) may stay for backward compatibility with existing nodes, or be renamed together before public release.

## Privacy roadmap note

No anonymity claims are made today. Because identity uses Ed25519 key pairs and there is no central server, optional end‑to‑end encrypted messaging and related privacy features can be introduced later without changing the architecture; priority will follow user demand.
