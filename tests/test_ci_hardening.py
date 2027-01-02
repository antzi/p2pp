#!/usr/bin/env python3
"""Static checks for sanitizer, fuzz and locale CI hardening."""

from __future__ import annotations

from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def check(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"FAIL: {message}")
    print(f"  ok: {message}")


def read(rel: str) -> str:
    return (ROOT / rel).read_text(encoding="utf-8")


def main() -> int:
    ci = read(".github/workflows/ci.yml")
    check("sanitize-linux:" in ci and
          "scripts/run-sanitizer-tests.sh" in ci and
          "ASan" in ci and "UBSan" in ci,
          "CI defines ASan/UBSan sanitizer job using the shared helper script")
    check("locales" in ci and "locale-gen" in ci and
          "LC_ALL: bg_BG.UTF-8" in ci and
          "test_locale_json" in ci and
          "PEERIA_REQUIRE_COMMA_LOCALE" in ci,
          "CI generates locales and runs comma-decimal locale regression tests")

    script = ROOT / "scripts/run-sanitizer-tests.sh"
    check(script.is_file() and (script.stat().st_mode & 0o111) != 0,
          "sanitizer helper script exists and is executable")
    script_text = read("scripts/run-sanitizer-tests.sh")
    for needle in ["-fsanitize=address,undefined", "test_catalog_fuzz",
                   "test_locale_json", "test_seed_at_rest",
                   "test_node_file_at_rest",
                   "test_comment_attachments", "test_media_sanitize",
                   "ASAN_OPTIONS", "UBSAN_OPTIONS", "ctest"]:
        check(needle in script_text,
              f"sanitizer script covers {needle}")

    cmake = read("tests/CMakeLists.txt")
    check("test_locale_json" in cmake and "test_ci_hardening" in cmake,
          "locale and CI-hardening tests are registered with CTest")
    fuzz = read("tests/test_catalog_fuzz.cpp")
    check("parsePostActivityJson" in fuzz and
          "parseCommentMediaAlt" in fuzz and
          "parseCommentRetractExtra" in fuzz and
          "stripImageMetadata" in fuzz,
          "catalog fuzz harness covers post-activity/comment parsers and image sanitizer")
    check("media_sanitize.h" in fuzz and "post_activity.h" in fuzz,
          "fuzz harness includes parser/sanitizer headers")

    json_cpp = read("common/json.cpp")
    check("number_stream.imbue(std::locale::classic())" in json_cpp and
          "std::strtod" not in json_cpp,
          "JSON number parsing uses the classic locale instead of strtod")
    ai_cpp = read("common/ai_assist.cpp")
    server_ai = read("server/src/ai.cpp")
    check(ai_cpp.count("out.imbue(std::locale::classic())") >= 2 and
          "out.imbue(std::locale::classic())" in server_ai,
          "AI config/status/sync JSON streams use the classic locale")

    docs = (read("PLAN.md") + read("README.md") + read("scripts/README.md") +
            read("CHANGELOG.md"))
    check("run-sanitizer-tests.sh" in docs and
          "ASan" in docs and "UBSan" in docs,
          "sanitizer/fuzz/locale CI hardening is documented")

    print("test_ci_hardening: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
