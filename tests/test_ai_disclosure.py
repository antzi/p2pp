#!/usr/bin/env python3
"""Static checks for AI disclosure, project endorsements and posters."""

from __future__ import annotations

import sys
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def check(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8")


def main() -> int:
    ai = read("AI_DISCLOSURE.md")
    check("**Peeria is developed using artificial intelligence (AI) tools.**" in ai and
          "human project maintainers" in ai and
          "No AI service is required to use Peeria" in ai and
          "GPLv3" in ai and
          "DISCLAIMER.md" in ai,
          "AI_DISCLOSURE.md clearly states AI development, human review and runtime independence")

    readme = read("README.md")
    check("AI disclosure" in readme and "AI_DISCLOSURE.md" in readme and
          "developed using artificial intelligence (AI) tools" in readme and
          "ENDORSEMENTS.md" in readme and
          "https://www.fsf.org/" in readme and
          "https://f-droid.org/" in readme and
          "https://www.bittorrent.org/" in readme and
          "https://keepandroidopen.org/" in readme and
          "website/peeria.social/assets/posters/fsf-poster.svg" in readme,
          "README includes AI disclosure, endorsements, external links and poster images")

    end = read("ENDORSEMENTS.md")
    for link in [
        "https://www.qt.io/", "https://www.openssl.org/",
        "https://libsodium.org/", "https://sqlite.org/",
        "https://miniupnp.tuxfamily.org/", "https://github.com/zxing/zxing",
        "https://www.nayuki.io/page/qr-code-generator-library",
        "https://github.com/kazuhikoarase/qrcode-generator",
        "https://developer.android.com/jetpack/androidx",
        "https://gradle.org/", "https://cmake.org/", "https://www.debian.org/",
        "https://www.fsf.org/", "https://f-droid.org/",
        "https://www.bittorrent.org/", "https://keepandroidopen.org/",
    ]:
        check(link in end, f"ENDORSEMENTS.md links {link}")
    check("posters" in end.lower() and "AI_DISCLOSURE.md" not in end,
          "ENDORSEMENTS.md links posters and is distinct from AI disclosure")

    third = read("THIRD_PARTY_NOTICES.md")
    check("ENDORSEMENTS.md" in third and "https://www.qt.io/" in third and
          "https://www.openssl.org/" in third and "https://libsodium.org" in third,
          "THIRD_PARTY_NOTICES links ENDORSEMENTS and project sites")

    for lang, suffix, asset_prefix, label in [
        ("en", "", "assets/", "AI disclosure"),
        ("bg", "/bg", "../assets/", "AI декларация"),
    ]:
        prefix = "website/peeria.social" + suffix
        page = read(prefix + "/freedom.html")
        check('lang="' + ("bg" if lang == "bg" else "en") + '"' in page and
              label in page and
              ("developed using artificial intelligence (AI) tools" in page or
               "с помощта на инструменти за изкуствен интелект (AI)" in page) and
              "https://www.fsf.org/" in page and
              "https://f-droid.org/" in page and
              "https://www.bittorrent.org/" in page and
              "https://keepandroidopen.org/" in page and
              "Qt" in page and "OpenSSL" in page and "libsodium" in page and
              "SQLite" in page and "miniupnpc" in page and "ZXing" in page and
              "https://github.com/kazuhikoarase/qrcode-generator" in page and
              asset_prefix + "posters/fsf-poster" + ("-bg" if lang == "bg" else "") + ".svg" in page and
              asset_prefix + "posters/keepandroidopen-poster" + ("-bg" if lang == "bg" else "") + ".svg" in page,
              f"peeria.social{suffix}/freedom.html has AI disclosure, endorsements, posters and CTA ({lang})")

    posters = ["fsf", "fdroid", "bittorrent", "keepandroidopen"]
    for site in [ROOT / "website/peeria.social", ROOT / "website/peeria.net"]:
        for name in posters:
            for suffix in ["-poster.svg", "-poster-bg.svg"]:
                p = site / "assets/posters" / (name + suffix)
                check(p.is_file(), f"{site.name} poster exists: {p.name}")
                ET.parse(p)

    en_index = read("website/peeria.social/index.html")
    bg_index = read("website/peeria.social/bg/index.html")
    net_en = read("website/peeria.net/index.html")
    net_bg = read("website/peeria.net/bg/index.html")
    check("AI disclosure" in en_index and "assets/posters/fsf-poster.svg" in en_index and
          "https://keepandroidopen.org/" in en_index and
          "AI декларация" in bg_index and "assets/posters/fsf-poster-bg.svg" in bg_index and
          "https://keepandroidopen.org/" in bg_index,
          "peeria.social home pages show AI disclosure, posters and open-Android CTA")
    check("AI disclosure" in net_en and "assets/posters/fdroid-poster.svg" in net_en and
          "https://www.bittorrent.org/" in net_en and
          "AI декларация" in net_bg and "assets/posters/fdroid-poster-bg.svg" in net_bg and
          "https://keepandroidopen.org/" in net_bg,
          "peeria.net pages show AI disclosure, posters and software-freedom links")

    for p in list((ROOT / "website/peeria.social").glob("*.html")):
        check('href="freedom.html"' in p.read_text(), f"{p.name} links freedom page")
    for p in list((ROOT / "website/peeria.social/bg").glob("*.html")):
        check('href="freedom.html"' in p.read_text(), f"bg/{p.name} links freedom page")
    check("https://peeria.social/freedom.html" in read("website/peeria.net/index.html") and
          "https://peeria.social/bg/freedom.html" in read("website/peeria.net/bg/index.html"),
          "peeria.net links the freedom page in the matching language")
    check("AI disclosure" in read("website/peeria.social/news.html") and
          "AI декларация" in read("website/peeria.social/bg/news.html"),
          "news pages announce AI disclosure, endorsements and posters")
    print("test_ai_disclosure: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
