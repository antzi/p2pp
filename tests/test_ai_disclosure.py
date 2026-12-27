#!/usr/bin/env python3
"""Static checks for the AI disclosure footnote, freedom goals and posters."""

from __future__ import annotations

import re
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def check(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8")


def main_content(rel: str) -> str:
    return re.search(r"<main>(.*?)</main>", read(rel), re.S).group(1)


def section_by_id(rel: str, section_id: str) -> str:
    match = re.search(
        r'<section[^>]*id="' + re.escape(section_id) + r'".*?</section>',
        read(rel), re.S)
    if not match:
        raise SystemExit(f"FAIL: section #{section_id} missing in {rel}")
    return match.group(0)


def norm(text: str) -> str:
    return " ".join(text.lower().split())


def has_no_ai(text: str) -> bool:
    return (not re.search(r"\bAI\b", text) and
            "artificial intelligence" not in text.lower() and
            "изкуствен интелект" not in text.lower() and
            "ai декларация" not in text.lower())


def main() -> int:
    # Repository-level disclosure footnotes.
    ai = read("AI_DISCLOSURE.md")
    check("**Peeria is developed using artificial intelligence (AI) tools.**" in ai and
          "human project maintainers" in ai and
          "No AI service is required to use Peeria" in ai and
          "GPLv3" in ai and
          "DISCLAIMER.md" in ai,
          "AI_DISCLOSURE.md clearly states AI development, human review and runtime independence")

    readme = read("README.md")
    readme_top = readme.split("## Why Peeria", 1)[0]
    readme_repo = readme.split("## Repository", 1)[1]
    check("AI disclosure" not in readme_top and
          "AI disclosure" in readme_repo and
          "AI_DISCLOSURE.md" in readme_repo and
          "DISCLAIMER.md" in readme_repo and
          "developed using artificial intelligence (AI) tools" in readme_repo,
          "README keeps AI disclosure as a bottom footnote alongside the legal disclaimer")
    check("freedom of software" in norm(readme) and
          "freedom from censorship and platform bias" in norm(readme) and
          "https://www.fsf.org/" in readme and
          "https://f-droid.org/" in readme and
          "https://www.bittorrent.org/" in readme and
          "https://keepandroidopen.org/" in readme and
          "website/peeria.social/assets/posters/fsf-poster.svg" in readme and
          "peeria.social/freedom" in readme,
          "README states freedom goals, endorsements, external links and posters")
    check("AI_DISCLOSURE.md" in readme and "AI.md" in readme,
          "README file list keeps the separate AI disclosure document")

    end = read("ENDORSEMENTS.md")
    check("freedom of software" in norm(end) and
          "freedom from censorship and platform bias" in norm(end),
          "ENDORSEMENTS.md states Peeria's freedom goals")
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
    check("posters" in end.lower() and "AI" not in end,
          "ENDORSEMENTS.md links posters and contains no AI disclosure content")

    third = read("THIRD_PARTY_NOTICES.md")
    check("ENDORSEMENTS.md" in third and "https://www.qt.io/" in third and
          "https://www.openssl.org/" in third and "https://libsodium.org/" in third,
          "THIRD_PARTY_NOTICES links ENDORSEMENTS and project sites")

    # AI disclosure page in both languages, footnote-style and separate.
    ai_en = read("website/peeria.social/ai-disclosure.html")
    ai_bg = read("website/peeria.social/bg/ai-disclosure.html")
    check('data-site="social"' in ai_en and 'data-page="ai_disclosure"' in ai_en and
          'data-lang="en"' in ai_en and
          "Peeria is developed using artificial intelligence (AI) tools" in ai_en and
          "This page is a footnote to the project documentation" not in ai_en and
          "Human oversight" in ai_en and "No AI service is required" in ai_en and
          "AI_DISCLOSURE.md" in ai_en and "ai-disclosure.html" in ai_en and
          "disclaimer.html" in ai_en and "freedom.html" in ai_en,
          "English AI disclosure page exists as a standalone footnote page without meta commentary")
    check('<base href="/bg/">' in ai_bg and 'lang="bg"' in ai_bg and
          'data-page="ai_disclosure"' in ai_bg and
          "инструменти за изкуствен интелект (AI)" in ai_bg and
          "Тази страница е бележка под линия" not in ai_bg and
          "Човешки преглед" in ai_bg and "Не е необходима AI услуга" in ai_bg and
          "AI_DISCLOSURE.md" in ai_bg and "ai-disclosure.html" in ai_bg and
          "disclaimer.html" in ai_bg and "freedom.html" in ai_bg,
          "Bulgarian AI disclosure page exists as a standalone footnote page without meta commentary")

    # Footer links on all social pages and net pages.
    for section, suffix, lang in [
        (ROOT / "website/peeria.social", "", "en"),
        (ROOT / "website/peeria.social/bg", "/bg", "bg"),
    ]:
        for page in sorted(section.glob("*.html")):
            text = page.read_text(encoding="utf-8")
            footer = text.split("<footer", 1)[1]
            check('href="ai-disclosure.html"' in footer and
                  ('AI disclosure' in footer if lang == "en" else "AI декларация" in footer) and
                  'href="freedom.html"' in footer,
                  f"{page.relative_to(ROOT)} footer links AI disclosure and freedom as footnotes")
    for rel, url, label in [
        ("website/peeria.net/index.html", "https://peeria.social/ai-disclosure.html", "AI disclosure"),
        ("website/peeria.net/bg/index.html", "https://peeria.social/bg/ai-disclosure.html", "AI декларация"),
    ]:
        text = read(rel)
        footer = text.split("<footer", 1)[1]
        check(url in footer and label in footer and
              label in main_content(rel) and url in main_content(rel),
              f"{rel} has an AI disclosure footnote and footer link")

    # Privacy pages omit redundant legal/AI notices; footer footnotes remain.
    for rel, marker, legal_marker, link in [
        ("website/peeria.social/privacy.html", "AI disclosure", "Legal disclaimer", "ai-disclosure.html"),
        ("website/peeria.social/bg/privacy.html", "AI декларация", "Правен отказ", "ai-disclosure.html"),
    ]:
        page = read(rel)
        main = main_content(rel)
        footer = page.split("<footer", 1)[1]
        check(marker not in main and legal_marker not in main and
              'href="' + link + '"' in footer,
              f"{rel} omits legal/AI notices from the page and keeps the AI disclosure footer footnote")

    # Freedom pages: no AI mentions in main, goals and endorsements present.
    for rel, suffix, asset_prefix, goal_terms, footer_label in [
        ("website/peeria.social/freedom.html", "", "assets/",
         ["freedom of software", "freedom from censorship", "freedom from platform bias"],
         "AI disclosure"),
        ("website/peeria.social/bg/freedom.html", "/bg", "../assets/",
         ["свобода на софтуера", "свобода от цензура", "пристрастие на платформите"],
         "AI декларация"),
    ]:
        page = read(rel)
        main = main_content(rel)
        check(has_no_ai(main),
              f"peeria.social{suffix}/freedom.html main content has no AI mentions")
        check(all(term in norm(main) for term in goal_terms) and
              "Qt" in main and "OpenSSL" in main and "libsodium" in main and
              "SQLite" in main and "miniupnpc" in main and "ZXing" in main and
              "https://www.fsf.org/" in main and
              "https://f-droid.org/" in main and
              "https://www.bittorrent.org/" in main and
              "https://keepandroidopen.org/" in main and
              asset_prefix + "posters/fsf-poster" + ("-bg" if suffix else "") + ".svg" in main and
              asset_prefix + "posters/keepandroidopen-poster" + ("-bg" if suffix else "") + ".svg" in main,
              f"peeria.social{suffix}/freedom.html states freedom goals, endorsements, posters and CTA")
        check('href="ai-disclosure.html">' + footer_label in page.split("<footer", 1)[1],
              f"peeria.social{suffix}/freedom.html keeps AI disclosure only as a footer footnote")

    # Home pages, net pages, docs and news keep freedom sections AI-free.
    for rel, terms, asset_prefix in [
        ("website/peeria.social/index.html",
         ["freedom of software", "freedom from censorship", "freedom from platform bias"],
         "assets/"),
        ("website/peeria.social/bg/index.html",
         ["свобода на софтуера", "свобода от цензура", "пристрастие на платформите"],
         "../assets/"),
    ]:
        main = main_content(rel)
        check(has_no_ai(main) and
              all(term in norm(main) for term in terms) and
              asset_prefix + "posters/fsf-poster" + ("-bg" if "/bg/" in rel else "") + ".svg" in main and
              "https://keepandroidopen.org/" in main,
              f"{rel} freedom section states goals without AI mentions")

    for rel, terms, asset_prefix in [
        ("website/peeria.net/index.html",
         ["freedom of software", "freedom from censorship", "platform bias"], "assets/"),
        ("website/peeria.net/bg/index.html",
         ["свобода на софтуера", "свобода от цензура", "пристрастие на платформите"], "../assets/"),
    ]:
        section = section_by_id(rel, "freedom")
        check(has_no_ai(section) and
              all(term in norm(section) for term in terms) and
              asset_prefix + "posters/fdroid-poster" + ("-bg" if "/bg/" in rel else "") + ".svg" in section and
              "https://keepandroidopen.org/" in section,
              f"{rel} freedom section states goals and posters without AI mentions")

    for rel in ["website/peeria.social/docs.html", "website/peeria.social/bg/docs.html"]:
        main = main_content(rel)
        check(has_no_ai(main) and "freedom.html" in main,
              f"{rel} links the freedom page without AI mentions in main content")
    for rel, marker in [("website/peeria.social/news.html", "freedom"),
                        ("website/peeria.social/bg/news.html", "свобода")]:
        main = main_content(rel)
        check(has_no_ai(main) and marker in norm(main),
              f"{rel} freedom news entry has no AI mentions")

    # i18n mapping includes the AI disclosure page on both sites.
    for rel in ["website/peeria.social/assets/i18n.js",
                "website/peeria.net/assets/i18n.js"]:
        check('ai_disclosure: "ai-disclosure.html"' in read(rel),
              f"{rel} maps the AI disclosure page for language switching")

    # Posters exist and are valid SVG XML.
    posters = ["fsf", "fdroid", "bittorrent", "keepandroidopen"]
    for site in [ROOT / "website/peeria.social", ROOT / "website/peeria.net"]:
        for name in posters:
            for suffix in ["-poster.svg", "-poster-bg.svg"]:
                p = site / "assets/posters" / (name + suffix)
                check(p.is_file(), f"{site.name} poster exists: {p.name}")
                ET.parse(p)

    website_readme = read("website/README.md")
    check("AI disclosure footnote" in website_readme and
          "kept separate from the freedom and endorsements content" in norm(website_readme) and
          "freedom from censorship and freedom from platform bias" in norm(website_readme) and
          "peeria.social/ai-disclosure.html" in website_readme and
          "not duplicated in the security & privacy page" in norm(website_readme) and
          "no separate comparison page" in norm(website_readme),
          "website README documents the separate AI disclosure footnote, freedom goals and news-only comparison")

    print("test_ai_disclosure: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
