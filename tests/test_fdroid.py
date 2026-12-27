#!/usr/bin/env python3
"""Static checks for F-Droid release preparation and F-Droid build variant."""

from __future__ import annotations

import re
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


def png_size(path: Path) -> tuple[int, int]:
    data = path.read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n" or data[12:16] != b"IHDR":
        raise SystemExit(f"FAIL: {path} is not a PNG")
    return struct.unpack(">II", data[16:24])


def version_code(version: str) -> int:
    parts = [int(x) for x in version.split(".")[:3]]
    parts += [0] * (3 - len(parts))
    return parts[0] * 1000000 + parts[1] * 1000 + parts[2]


def main() -> int:
    version = read("VERSION").strip()
    code = version_code(version)
    props = read("android/version.properties")
    check(f"VERSION_NAME={version}" in props and
          f"VERSION_CODE={code}" in props,
          "android/version.properties matches VERSION and versionCode formula")
    check(f"project(p2pp VERSION {version}" in read("CMakeLists.txt"),
          "CMake project version matches VERSION")

    fastlane = ROOT / "fastlane/metadata/android/en-US"
    title = (fastlane / "title.txt").read_text(encoding="utf-8").strip()
    short = (fastlane / "short_description.txt").read_text(encoding="utf-8").strip()
    full = (fastlane / "full_description.txt").read_text(encoding="utf-8").strip()
    check(0 < len(title) <= 50 and 0 < len(short) <= 80 and
          0 < len(full) <= 4000,
          "fastlane title/short/full descriptions exist within F-Droid limits")
    changelog = fastlane / "changelogs" / f"{code}.txt"
    check(changelog.is_file() and 0 < len(changelog.read_text(encoding="utf-8")) <= 500,
          "fastlane changelog exists for the current versionCode (<= 500 chars)")
    icon = fastlane / "images/icon.png"
    feature = fastlane / "images/featureGraphic.png"
    check(icon.is_file() and png_size(icon) == (512, 512) and
          feature.is_file() and png_size(feature) == (1024, 500),
          "fastlane icon (512x512) and feature graphic (1024x500) are valid PNGs")

    meta = read("fdroid/metadata/org.peeria.app.yml")
    check("License: GPL-3.0-or-later" in meta and
          "RepoType: git" in meta and
          "Repo: https://github.com/antzi/p2pp.git" in meta and
          "SourceCode: https://github.com/antzi/p2pp" in meta and
          f"versionName: {version}" in meta and
          f"versionCode: {code}" in meta and
          re.search(r"^\s+commit: ([0-9a-f]{40}|REPLACE_WITH_[A-Z0-9_]+)$",
                    meta, re.M) is not None,
          "fdroid metadata pins the release, source repo and license")
    check("Qt6@v6.10.2" in meta and "OpenSSL@openssl-3.0.22" in meta and
          "ndk: 28.2.13676358" in meta and
          "init-repository" in meta and "scripts/fdroid-build.sh" in meta and
          "android-build-release-unsigned.apk" in meta,
          "fdroid recipe builds Qt6 and OpenSSL from source and outputs the unsigned APK")
    qt_srclib = read("fdroid/srclibs/Qt6.yml")
    check("RepoType: git" in qt_srclib and
          "https://github.com/qt/qt5.git" in qt_srclib,
          "Qt6 srclib points at the public Qt supermodule")

    app_cpp = read("desktop-qml/src/app_controller.cpp")
    settings = read("qml/pages/SettingsPage.qml")
    check("option(PEERIA_FDROID" in read("CMakeLists.txt") and
          "PEERIA_FDROID=1" in read("android/CMakeLists.txt") and
          "fDroidBuild" in read("desktop-qml/src/app_controller.h") and
          "Updates are managed by F-Droid" in app_cpp and
          "Updates for this build are managed by F-Droid." in settings and
          "#ifdef PEERIA_FDROID" in app_cpp and
          "m_linkPreviewsEnabled = false;" in app_cpp,
          "F-Droid variant disables automatic update checks and defaults previews off")
    build_android = read("scripts/build-android.sh")
    build_openssl = read("scripts/build-android-openssl.sh")
    fdroid_build = read("scripts/fdroid-build.sh")
    check("--fdroid" in build_android and
          "PEERIA_FDROID=ON" in build_android and
          "VERSION_CODE=" in build_android and
          "--source-dir" in build_openssl and
          "VERSION_SHA256" in build_openssl,
          "F-Droid build flags and OpenSSL source-dir support are wired")
    check("--fdroid" in fdroid_build and
          "--qt-src" in fdroid_build and "--openssl-src" in fdroid_build and
          "build-qt-host" in fdroid_build and "build-qt-android" in fdroid_build,
          "scripts/fdroid-build.sh builds Qt host/Android, OpenSSL and the F-Droid APK")
    subprocess.run(["bash", "-n", str(ROOT / "scripts/build-android.sh")], check=True)
    subprocess.run(["bash", "-n", str(ROOT / "scripts/build-android-openssl.sh")], check=True)
    subprocess.run(["bash", "-n", str(ROOT / "scripts/fdroid-build.sh")], check=True)

    notices = read("THIRD_PARTY_NOTICES.md")
    for dep in ["Qt", "OpenSSL", "libsodium", "SQLite", "miniupnpc",
                "qrcodegen", "qrcodejs", "AndroidX Core", "ZXing Core"]:
        check(dep in notices, f"third-party notices cover {dep}")
    readme = read("fdroid/README.md")
    check("6 months" in readme and "Qt 6.10.2" in readme and
          "OpenSSL 3.0.22" in readme and "AllowedAPKSigningKeys" in readme and
          "Binaries" in readme and "fdroidserver" in readme and
          "fastlane" in readme and "self-hosted" in readme.lower(),
          "fdroid README documents investigation findings, blockers and submission steps")

    # No compiled native/JVM binary artifacts should be tracked in git.
    try:
        tracked = subprocess.check_output(
            ["git", "-C", str(ROOT), "ls-files"], text=True).splitlines()
    except Exception:
        tracked = []
    banned = [p for p in tracked if p.lower().endswith(
        (".so", ".a", ".jar", ".aar", ".apk", ".aab", ".jks", ".keystore"))]
    check(not banned, "no prebuilt native/JVM binary artifacts are tracked in git")

    print("test_fdroid: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
