# Peeria websites

Static public websites for the Peeria project, served by Caddy on the existing
VPS alongside the Peeria Node service.

## Domain roles

- **`peeria.social`** — public app website: landing, features, download page
  (`https://peeria.social/download`), quick-start docs, security & privacy.
  Shared Peeria posts automatically include this stable download URL.
- **`peeria.net`** — technical/developer and optional-infrastructure portal;
  reserves space for future optional services such as release mirrors, update
  metadata, status and developer docs.

Release binaries remain canonically hosted on GitHub Releases. The download
page links to the latest GitHub Release assets (and falls back to the GitHub
Releases page if the API is unavailable). No analytics, cookies or third-party
scripts are used; the only optional external request is the GitHub releases API
on `download.html`.

## Legal disclaimer

`peeria.social/disclaimer.html` (served at `/disclaimer`) contains the full
legal disclaimer and limitation of liability, linked from every site page
footer (not the top navigation) and summarized on `peeria.net`. The same text
lives in repository `DISCLAIMER.md`, the desktop/Android app onboarding and
Settings dialogs, and the Peeria Node Web UI About card.

## Languages, news and anonymous language preferences

Both sites are bilingual: English is served at `/`, Bulgarian at `/bg/`
(`index`, `download`, `contact`, `docs`, `privacy`, `disclaimer`, `news`,
`freedom`, `ai-disclosure` on `peeria.social`; `index` on `peeria.net`).
`assets/i18n.js` on every page:

- chooses Bulgarian automatically when the browser language list prefers
  `bg`, otherwise English (unsupported browser languages fall back to English
  and are still counted anonymously for future translation planning);
- provides a manual language selector in the header (`data-lang-select`),
  remembered in `localStorage` as `peeria_lang_manual`, and supports
  `?lang=en|bg`;
- reports the browser primary language, selected language and selection
  source once per browser/combination to `POST /api/lang/pref` using
  `navigator.sendBeacon`/`fetch`; no cookies, accounts or personal data are
  collected.

`peeria.social/news.html` (and `/bg/news.html`) is the non-technical news
section with dated entries for features and project events, also summarized on
the landing page.

### Anonymous collector service

`website/lang-pref-server.py` is a small Python standard-library HTTP service,
installed by `deploy-vps.sh` on `127.0.0.1:8790` with systemd unit
`peeria-lang-pref.service`. Caddy proxies `/api/lang/*` on both domains to it.
It stores only aggregate counters in
`/var/lib/peeria-site-lang/preferences.json`:

- `browser_languages`: totals by browser primary language (e.g. `bg`, `de`, `en`)
- `selected_languages`: totals by chosen site language
- `sources`: totals for `browser` detection vs `manual` selection

No IP address, cookie, user agent, page path or visitor identifier is stored
or logged. Aggregate transparent stats are available at
`https://peeria.social/api/lang/stats` (and `https://peeria.net/api/lang/stats`).

## AI disclosure footnote

`AI_DISCLOSURE.md` in the repository discloses that Peeria is developed using
artificial intelligence (AI) tools. It is kept separate from the freedom and
endorsements content and presented as a footnote like the legal disclaimer:
the full English/Bulgarian pages are at `peeria.social/ai-disclosure.html` and
`/bg/ai-disclosure.html`, linked from every site page footer alongside the
legal disclaimer and summarized on `peeria.net`. It is not duplicated in the
security & privacy page. The site header places the GitHub button next to the
brand and the language selector at the top right.

## Free software, freedom goals, endorsements and posters

`peeria.social/freedom.html` (Bulgarian `/bg/freedom.html`) states Peeria's
goals: freedom of software, freedom from censorship and freedom from platform
bias. It lists and links the free and open-source projects used in development
(Qt, OpenSSL, libsodium, SQLite, miniupnpc, ZXing, qrcodegen,
qrcode-generator, AndroidX, Gradle, CMake, Debian) and publishes posters/links
for FSF.org, F-Droid.org, bittorrent.org and a call to action for
https://keepandroidopen.org/. Poster SVGs (English and Bulgarian) live in
`assets/posters/` on both sites and are summarized on the home pages and
`peeria.net`.

## F-Droid comparison news post

The F-Droid Social Network comparison is published only as a dated news post on
`peeria.social/news.html` (and `/bg/news.html`) with the stated research
snapshot date (`2026-12-27`), summarizing Peeria against all 50 category apps
and linking to the repository document
`fdroid/SOCIAL_NETWORK_COMPARISON.md`. There is no separate comparison page or
navigation/footer item.

## Official Peeria contact card

`peeria.social/contact.html` and the landing/developer pages expose the official
system identity (`Peeria`, ID
`aa295059fa7c050f156c8700e975c6c5937d06d8111dad3ee7b958840dc0a681`) as a
downloadable contact-card PNG (`assets/peeria-contact-card.png`, rendered by the
same app contact-card renderer), a standalone QR (`assets/peeria-contact-qr.png`)
and a copyable `peeria://contact/v1/…` contact link (`assets/contact.js` with a
clipboard fallback). The pages explain manual contact adding, full-ID
verification, signed-profile verification and that the QR contains only the
public identity ID. New users can add the contact to receive signed
`#Peeria #Release` announcements.

## Local preview

```sh
python3 -m http.server 8080 -d website/peeria.social
python3 -m http.server 8081 -d website/peeria.net
```

## VPS deployment

The existing Contabo VPS (`185.239.208.220`, SSH user `deploy`) serves both
sites from:

- `/var/www/peeria.social`
- `/var/www/peeria.net`

Initial deployment (Caddy installed if needed, HTTP-only config while DNS is
pending):

```sh
./website/deploy-vps.sh
```

Once DNS `A`/`AAAA` records for `peeria.social`, `www.peeria.social`,
`peeria.net` and `www.peeria.net` point to the VPS, switch to automatic HTTPS:

```sh
./website/deploy-vps.sh --tls
```

`--tls` installs `website/vps/Caddyfile` (Caddy automatic Let's Encrypt
certificates, HTTP->HTTPS redirects, HSTS and security headers). Until DNS is
updated, `website/vps/Caddyfile.http` serves the sites over HTTP for local
Host-header verification without contacting ACME.

## Required DNS records

At the registrar (currently Namecheap parking/registrar DNS):

| Type | Host | Value |
|---|---|---|
| A | `peeria.social` | `185.239.208.220` |
| A or CNAME | `www.peeria.social` | `185.239.208.220` / `peeria.social` |
| A | `peeria.net` | `185.239.208.220` |
| A or CNAME | `www.peeria.net` | `185.239.208.220` / `peeria.net` |

Future optional services can use subdomains such as `updates.peeria.net`,
`docs.peeria.net` or `status.peeria.net`; keep them optional and
non-authoritative so Peeria remains fully functional without central services.
