#!/usr/bin/env python3
"""Static checks for the legal disclaimer across repo, sites and app UI."""

from __future__ import annotations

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
    disclaimer = read("DISCLAIMER.md")
    for phrase in [
        "Legal Disclaimer and Limitation of Liability",
        "AS IS",
        "WITHOUT WARRANTY",
        "TO THE MAXIMUM EXTENT PERMITTED BY APPLICABLE LAW",
        "WILL NOT",
        "BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL",
        "Your responsibility",
        "Third-party services and content",
        "Indemnity",
        "severability",
        "GPLv3",
        "not legal advice",
    ]:
        check(phrase.lower() in disclaimer.lower(),
              f"DISCLAIMER.md covers {phrase}")

    readme = read("README.md")
    check("DISCLAIMER.md" in readme and "legal disclaimer" in readme.lower() and
          "without warranty" in readme.lower(),
          "README links and summarizes the legal disclaimer")

    legal = ROOT / "website/peeria.social/disclaimer.html"
    check(legal.is_file(), "peeria.social legal disclaimer page exists")
    legal_text = legal.read_text(encoding="utf-8")
    check("Legal disclaimer" in legal_text and
          "AS IS" in legal_text and
          "LIABLE" in legal_text and
          "maximum extent permitted" in legal_text.lower() and
          "indemnify" in legal_text.lower() and
          "not legal advice" in legal_text.lower(),
          "website disclaimer page contains full liability and warranty text")
    for page in ["index.html", "download.html", "contact.html", "docs.html",
                 "privacy.html"]:
        text = read("website/peeria.social/" + page)
        check('href="disclaimer.html"' in text and
              "Legal disclaimer" in text,
              f"peeria.social/{page} links the legal disclaimer")
    privacy = read("website/peeria.social/privacy.html")
    privacy_main = privacy.split("<main>", 1)[1].split("</main>", 1)[0]
    privacy_footer = privacy.split("<footer", 1)[1]
    check("Legal disclaimer" not in privacy_main and
          "accept no liability" not in privacy_main and
          'href="disclaimer.html"' in privacy_footer and
          "Legal disclaimer" in privacy_footer,
          "security/privacy page omits the redundant legal notice and links it from the footer only")
    for page in list((ROOT / "website/peeria.social").glob("*.html")) + \
                list((ROOT / "website/peeria.social/bg").glob("*.html")) + \
                [ROOT / "website/peeria.net/index.html",
                 ROOT / "website/peeria.net/bg/index.html"]:
        text = page.read_text(encoding="utf-8")
        header = text.split("<header", 1)[1].split("</header>", 1)[0]
        footer = text.split("<footer", 1)[1]
        check("disclaimer.html" not in header and "disclaimer.html" in footer,
              f"{page.relative_to(ROOT)} keeps legal link in footer footnote, not top navigation")
    net = read("website/peeria.net/index.html")
    check("https://peeria.social/disclaimer.html" in net and
          "Legal disclaimer" in net and "accept no liability" in net,
          "peeria.net links and summarizes the legal disclaimer")

    dialog = read("qml/dialogs/DisclaimerDialog.qml")
    check("objectName: \"disclaimerDialog\"" in dialog and
          "AS IS" in dialog and
          "LIMITATION OF LIABILITY" in dialog and
          "https://peeria.social/disclaimer" in dialog and
          "Project Authors" in dialog,
          "shared QML legal disclaimer dialog contains full text and online link")
    settings = read("qml/pages/SettingsPage.qml")
    check('import "../dialogs"' in settings and
          "disclaimerDialog" in settings and
          "Legal disclaimer" in settings and
          "accept no liability" in settings and
          "https://peeria.social/disclaimer" in settings,
          "Settings About section exposes the legal disclaimer dialog")
    onboarding = read("qml/pages/OnboardingPage.qml")
    check('import "../dialogs"' in onboarding and
          "onboardingDisclaimerDialog" in onboarding and
          "Before you start" in onboarding and
          "accept no liability" in onboarding and
          "https://peeria.social/disclaimer" in onboarding,
          "first-run onboarding shows the legal disclaimer notice and dialog")
    web = read("server/web/index.html")
    check("accept no liability" in web and
          "https://peeria.social/disclaimer" in web and
          "Legal disclaimer" in web,
          "Peeria Node Web UI About card includes the legal disclaimer")

    pkg = read("scripts/package-peeria-desktop.sh")
    check("DISCLAIMER.md" in pkg and pkg.count("DISCLAIMER.md") >= 2,
          "desktop .deb and tarball packages install DISCLAIMER.md")
    flatpak = read("packaging/flatpak/org.peeria.Peeria.yaml")
    check("DISCLAIMER.md" in flatpak and
          "/share/doc/peeria/DISCLAIMER.md" in flatpak,
          "Flatpak manifest installs DISCLAIMER.md")

    comparison = ROOT / "fdroid/SOCIAL_NETWORK_COMPARISON.md"
    check(comparison.is_file(), "F-Droid social comparison document exists")
    comp_text = comparison.read_text(encoding="utf-8")
    check("**Peeria**" in comp_text and
          comp_text.count("https://f-droid.org/en/packages/") == 50,
          "comparison table includes Peeria and all 50 F-Droid Social Network apps")
    print("test_legal_disclaimer: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
