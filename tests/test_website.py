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

    compare = read("website/peeria.social/compare.html")
    check("<time datetime=\"2026-12-27\">2026-12-27</time>" in compare and
          "Research snapshot: <strong>" in compare and
          "Peeria compared with F-Droid Social Network apps" in compare,
          "comparison page is published with the stated 2026-12-27 snapshot date")
    check(compare.count("https://f-droid.org/en/packages/") == 50 and
          "**Peeria**" not in compare and "compare-peeria" in compare and
          ">Peeria</a>" in compare,
          "comparison page includes Peeria and all 50 F-Droid Social Network apps")
    check('href="compare.html"' in read("website/peeria.social/index.html") and
          'href="compare.html"' in read("website/peeria.social/docs.html") and
          "compare.html" in read("website/peeria.social/docs.html") and
          "https://peeria.social/compare.html" in read("website/peeria.net/index.html"),
          "comparison page is linked from the site navigation/footer, docs and peeria.net")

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
