#!/usr/bin/env python3
"""Static checks for Peeria public website content and VPS deployment files."""

from __future__ import annotations

import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def check(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8")


def main() -> int:
    social = ROOT / "website/peeria.social"
    net = ROOT / "website/peeria.net"
    check((social / "index.html").is_file() and
          (social / "download.html").is_file() and
          (social / "docs.html").is_file() and
          (social / "privacy.html").is_file() and
          (social / "contact.html").is_file() and
          (social / "assets/styles.css").is_file() and
          (social / "assets/app.js").is_file() and
          (social / "assets/contact.js").is_file() and
          (social / "assets/peeria.svg").is_file(),
          "peeria.social site contains landing, download, docs, privacy, contact card and assets")
    check((net / "index.html").is_file() and (net / "assets/peeria.svg").is_file() and
          "peeria.social" in read("website/peeria.net/index.html"),
          "peeria.net has initial developer/infrastructure landing content")
    check("Your people. Your media. Your network" in read("website/peeria.social/index.html") and
          "No central server" in read("website/peeria.social/index.html") and
          "open source" in read("website/peeria.social/index.html").lower(),
          "landing page uses approved brand messaging")

    download = read("website/peeria.social/download.html")
    app_js = read("website/peeria.social/assets/app.js")
    check("data-release-asset" in download and
          "api.github.com/repos/antzi/p2pp/releases/latest" in app_js and
          "antzi/peeria-node" in download and
          "SHA256SUMS" in download and
          "Android" in download and "AppImage" in download,
          "download page resolves latest GitHub Release assets with fallback and covers platforms")
    check('kPeeriaDownloadUrl = "https://peeria.social/download"' in
          read("common/post_share.h") and
          "https://peeria.social/download" in read("website/README.md"),
          "canonical shared-post download URL is documented")

    all_site = "\n".join(p.read_text(encoding="utf-8")
                         for p in list(social.rglob("*")) + list(net.rglob("*"))
                         if p.is_file() and p.suffix in {".html", ".js", ".css"})
    for disallowed in ["google-analytics", "googletagmanager", "facebook.net",
                       "doubleclick", "hotjar", "segment.com"]:
        check(disallowed not in all_site.lower(),
              f"site avoids third-party tracking service {disallowed}")
    check("navigator.share" not in all_site,
          "website does not request browser sharing permissions")
    check("Quick start" in read("website/peeria.social/docs.html") and
          "Peeria Node" in read("website/peeria.social/docs.html"),
          "quick-start docs cover desktop, Android and Peeria Node")

    analysis_link = ("https://github.com/antzi/p2pp/blob/master/"
                     "fdroid/SOCIAL_NETWORK_COMPARISON.md")
    news_en = read("website/peeria.social/news.html")
    news_bg = read("website/peeria.social/bg/news.html")
    check(not (social / "compare.html").exists() and
          not (social / "bg/compare.html").exists() and
          "compare.html" not in all_site and
          "Peeria compared with F-Droid Social Network apps" in news_en and
          "research snapshot 2026-12-27" in news_en and
          "all 50 social apps" in news_en and analysis_link in news_en and
          "Peeria в сравнение с приложенията в Social Network на F-Droid" in news_bg and
          "изследователски преглед 2026-12-27" in news_bg and
          "всички 50 социални приложения" in news_bg and analysis_link in news_bg,
          "F-Droid comparison is published only as a dated post in the news section")

    system_id = "aa295059fa7c050f156c8700e975c6c5937d06d8111dad3ee7b958840dc0a681"
    contact_uri = "peeria://contact/v1/" + system_id
    contact_page = read("website/peeria.social/contact.html")
    net_index = read("website/peeria.net/index.html")
    contact_js = read("website/peeria.social/assets/contact.js")
    check(system_id in contact_page and contact_uri in contact_page and
          system_id in net_index and contact_uri in net_index,
          "both sites expose the official system identity ID and contact link")
    check("Scan" in contact_page and "Add person" in contact_page and
          "Peeria never adds anyone automatically" in contact_page and
          "private key" in contact_page and
          "signed profile" in contact_page and
          "download=\"peeria-contact-card.png\"" in contact_page and
          'data-copy-target="peeria-contact-uri"' in contact_page,
          "contact page explains secure manual adding, verification and card download")
    check("contact.html" in read("website/peeria.social/index.html") and
          "peeria-contact-qr.png" in read("website/peeria.social/index.html") and
          "peeria-contact-qr.png" in net_index and
          'src="assets/contact.js"' in contact_page and
          'src="assets/contact.js"' in net_index,
          "landing pages and developer portal link the contact card and copy script")
    for site in [social, net]:
        card = site / "assets/peeria-contact-card.png"
        qr = site / "assets/peeria-contact-qr.png"
        card_data = card.read_bytes()
        qr_data = qr.read_bytes()
        card_dims = struct.unpack(">II", card_data[16:24]) if card_data[:8] == b"\x89PNG\r\n\x1a\n" else (0, 0)
        qr_dims = struct.unpack(">II", qr_data[16:24]) if qr_data[:8] == b"\x89PNG\r\n\x1a\n" else (0, 0)
        check(card_dims == (1080, 1350) and qr_dims[0] == qr_dims[1] and qr_dims[0] >= 400,
              f"{site.name} contact card and QR PNG assets are valid")
    check("navigator.clipboard" in contact_js and
          "execCommand(\"copy\")" in contact_js and
          "fetch(" not in contact_js and
          "navigator.share" not in contact_js,
          "contact link copy script has clipboard fallback and makes no network requests")
    for page in ["index.html", "download.html", "docs.html", "privacy.html"]:
        check('href="contact.html"' in read("website/peeria.social/" + page),
              f"peeria.social/{page} links the official contact card")

    # Multilingual sites, news and anonymous language-preference collection.
    for page in ["index", "download", "contact", "docs", "privacy",
                 "disclaimer", "news", "freedom"]:
        en = read(f"website/peeria.social/{page}.html")
        bg = read(f"website/peeria.social/bg/{page}.html")
        check('data-site="social"' in en and f'data-page="{page}"' in en and
              'data-lang="en"' in en and 'src="assets/i18n.js"' in en and
              "data-lang-select" in en,
              f"peeria.social/{page}.html wires English i18n metadata and selector")
        check('lang="bg"' in bg and 'data-site="social"' in bg and
              f'data-page="{page}"' in bg and 'data-lang="bg"' in bg and
              '<base href="/bg/">' in bg and
              'src="../assets/i18n.js"' in bg and "data-lang-select" in bg,
              f"peeria.social/bg/{page}.html is a Bulgarian translation with i18n metadata")
    check((social / "bg/news.html").is_file() and
          (net / "bg/index.html").is_file() and
          'lang="bg"' in read("website/peeria.net/bg/index.html") and
          'data-site="net"' in read("website/peeria.net/bg/index.html"),
          "peeria.net has a Bulgarian index page")
    i18n = read("website/peeria.social/assets/i18n.js")
    net_i18n = read("website/peeria.net/assets/i18n.js")
    check(i18n == net_i18n and
          "navigator.languages" in i18n and
          "localStorage" in i18n and
          "data-lang-select" in i18n and
          "peeria_lang_manual" in i18n and
          "/api/lang/pref" in i18n and
          "location.replace" in i18n and
          "sendBeacon" in i18n and
          "navigator.share" not in i18n,
          "shared i18n script detects browser language, supports manual selection and reports anonymously")
    news = read("website/peeria.social/news.html")
    bg_news = read("website/peeria.social/bg/news.html")
    check("<time datetime=\"2026-12-27\">2026-12-27</time>" in news and
          "Public websites launched" in news and
          "Peeria 0.7.1 released" in news and
          "Peeria 0.7.0 released" in news and
          "Websites now available in Bulgarian" in news and
          "data-lang-select" in news,
          "English news page lists non-technical features and events with dates")
    check("Пуснати са публичните сайтове" in bg_news and
          "Peeria 0.7.1 е публикувана" in bg_news and
          "Сайтовете вече са достъпни и на български" in bg_news and
          'lang="bg"' in bg_news,
          "Bulgarian news page translates the non-technical news entries")
    check((ROOT / "website/lang-pref-server.py").is_file() and
          "browser_languages" in read("website/lang-pref-server.py") and
          "selected_languages" in read("website/lang-pref-server.py") and
          "no IP addresses" in read("website/lang-pref-server.py"),
          "anonymous language preference collector stores aggregate counts only")

    header_pages = (list(social.glob("*.html")) +
                    list((social / "bg").glob("*.html")) +
                    [net / "index.html", net / "bg/index.html"])
    for page in header_pages:
        text = page.read_text(encoding="utf-8")
        header = text.split("<header", 1)[1].split("</header>", 1)[0]
        nav = header.split('<nav class="nav-links"', 1)[1].split("</nav>", 1)[0]
        lang_pos = header.find('class="lang-picker"')
        check('class="brand-cluster"' in header and
              'class="github"' in header and
              header.find('class="brand-cluster"') < header.find('class="github"') <
              header.find('<nav class="nav-links"') and
              "lang-picker" not in nav and
              "github" not in nav.lower() and
              "disclaimer.html" not in nav and
              "compare.html" not in nav and
              lang_pos > header.find("</nav>"),
              f"{page.relative_to(ROOT)} header puts GitHub next to Peeria and the language selector top right")
    caddy_http = read("website/vps/Caddyfile.http")
    caddy_tls = read("website/vps/Caddyfile")
    check("/api/lang/*" in caddy_http and
          "/api/lang/*" in caddy_tls and
          "reverse_proxy 127.0.0.1:8790" in caddy_http and
          "reverse_proxy 127.0.0.1:8790" in caddy_tls and
          "peeria-lang-pref.service" in read("website/deploy-vps.sh") and
          "lang-pref-server.py" in read("website/deploy-vps.sh") and
          (ROOT / "website/vps/peeria-lang-pref.service").is_file(),
          "Caddy and deploy script serve the anonymous language-collector API")

    caddy_http = read("website/vps/Caddyfile.http")
    caddy_tls = read("website/vps/Caddyfile")
    check("auto_https off" in caddy_http and
          "/var/www/peeria.social" in caddy_http and
          "/var/www/peeria.net" in caddy_http and
          "peeria.social {" in caddy_tls and
          "Strict-Transport-Security" in caddy_tls and
          "X-Content-Type-Options" in caddy_tls and
          "Content-Security-Policy" in caddy_tls,
          "Caddy HTTP and production TLS configs serve both domains with security headers")
    deploy = ROOT / "website/deploy-vps.sh"
    check(deploy.is_file() and
          "185.239.208.220" in deploy.read_text() and
          "rsync" in deploy.read_text() and
          "--tls" in deploy.read_text(),
          "VPS deploy script targets the existing VPS and supports TLS mode")
    subprocess.run(["bash", "-n", str(deploy)], check=True)
    readme = read("website/README.md")
    check("peeria.social" in readme and "peeria.net" in readme and
          "185.239.208.220" in readme and "DNS" in readme and
          "contact card" in readme.lower(),
          "website README documents domain roles, deployment, contact card and DNS cutover")
    print("test_website: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
