#!/usr/bin/env python3
"""Static checks for BitTorrent BEP hardening plan and wiring."""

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
    plan = read("BEP_INTEROP.md")
    plan_md = read("PLAN.md")
    check("BEP-44 CAS" in plan and "BEP-54" in plan and "BEP-43" in plan and
          "drop_blocks" in plan and "BEP-32" in plan and "BEP-45" in plan and
          "BEP-52" in plan and "BEP-40" in plan and "ut_pex" in plan and
          "BEP_INTEROP.md" in plan_md and
          "BitTorrent BEP hardening" in plan_md and
          "codec only" in plan_md and
          "no external-IP binding" in plan_md,
          "BEP hardening sequence embedded in plan and status notes reconciled")

    dht_c = read("core/src/dht_fork/dht.c")
    dht_h = read("core/src/dht_fork/dht.h")
    check("STORE_MUTABLE_ERR_CAS" in dht_c and "301" in dht_c and
          "302" in dht_c and "205" in dht_c and "206" in dht_c and
          "207" in dht_c and "include_value = !(m.has_seq" in dht_c and
          "dht_mutable_target(stored_target" in dht_c and
          "dht_set_read_only" in dht_c and "dht_get_read_only" in dht_c and
          "2:roi1e" in dht_c and "dht_set_read_only" in dht_h,
          "BEP-44 CAS/error/conditional-get and BEP-43 read-only implemented in DHT fork")

    daemon_h = read("core/include/p2pp/daemon.h")
    daemon_c = read("core/src/daemon.c")
    server_cfg = read("server/src/config.cpp")
    node_cpp = read("server/src/node.cpp")
    check("dht_read_only" in daemon_h and
          "dht_set_read_only(d->config.dht_read_only" in daemon_c and
          "p2pp_daemon_set_dht_read_only" in daemon_c and
          "--dht-read-only" in server_cfg and
          "PEERIA_DHT_READ_ONLY" in server_cfg and
          "pc.dht_read_only" in node_cpp,
          "BEP-43 read-only DHT exposed through core daemon and Node config/env")
    app_c = read("desktop-qml/src/app_controller.cpp")
    app_h = read("desktop-qml/src/app_controller.h")
    core_c = read("desktop-qml/src/core_thread.cpp")
    settings = read("qml/pages/SettingsPage.qml")
    check("dhtReadOnly" in app_h and "setDhtReadOnly" in app_c and
          "dht_read_only" in app_c and "cfg.dht_read_only = 1" in app_c and
          "p2pp_daemon_set_dht_read_only" in core_c and
          "app.setDhtReadOnly" in settings and "Read-only DHT mode" in settings,
          "desktop/Android Settings toggle persists and applies BEP-43 mode")

    content_h = read("common/content_sync.h")
    content_cpp = read("common/content_sync.cpp")
    client = read("common/catalog_client.cpp")
    server_content = read("server/src/content.cpp")
    check("DropBlocks" in content_h and "drop_blocks" in content_cpp and
          "subtractBlockRanges" in content_cpp and
          "ContentMessageType::DropBlocks" in client and
          "sendDropBlocks" in client and
          "ContentMessageType::DropBlocks" in server_content and
          "announceBlocksDropped" in server_content and
          "announceBlocksDropped" in read("server/src/node.cpp") and
          "announceBlocksDropped" in read("server/src/retention.cpp") and
          "announceBlocksDropped" in read("server/src/catalog.cpp") and
          "announceBlocksDropped" in read("server/src/live.cpp"),
          "BEP-54-style drop_blocks eviction notices wired on client and Node eviction paths")

    bt_wire = read("core/src/bt_wire.c")
    bt_metadata = read("core/src/bt_metadata.c")
    check('"ut_metadata,chat,torrents,outbox,catalog,content"' in bt_wire and
          '"ut_pex"' not in bt_wire.split("p2pp_ext_handshake_encode_ex", 1)[1].split("conn_status", 1)[0] and
          'bencode_dict_insert(m, "ut_pex"' not in bt_metadata and
          (ROOT / "core/src/pex.c").is_file(),
          "PEX is codec-only and no longer advertised in extension handshakes")

    cmake = read("tests/CMakeLists.txt")
    check("test_bep44_codes" in cmake and "test_bep43" in cmake and
          "test_content_sync" in cmake and "test_catalog_client" in cmake,
          "new BEP hardening tests are registered")
    print("test_bep_interop: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
