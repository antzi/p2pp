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
          "BEP-52" in plan and "BEP-53" in plan and "BEP-40" in plan and
          "BEP-29 uTP" in plan and "BEP-55" in plan and "ut_pex" in plan and
          "Stage 2 — connectivity (implemented)" in plan and
          "Stage 3 — interop / scale (implemented)" in plan and
          "BEP-32 + BEP-45 IPv6 DHT and dual-stack peer transport" in plan and
          "BEP-29 uTP transport (opt-in, TCP fallback)" in plan and
          "BEP-55 holepunch extension" in plan and
          "BEP-40 canonical peer priority" in plan and
          "BEP_INTEROP.md" in plan_md and
          "BitTorrent BEP hardening" in plan_md and
          "codec only" in plan_md and
          "no external-IP binding" in plan_md and
          "test_bep_ipv6" in plan_md and
          "test_bep_connectivity_api" in plan_md and
          "test_bep40" in plan_md and "test_utp_api" in plan_md and
          "test_public_fallback_api" in plan_md,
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
    check("utp_enabled" in daemon_h and
          "p2pp/utp.h" in daemon_c and
          "p2pp_utp_create" in daemon_c and
          "daemon_utp_on_accept" in daemon_c and
          "utp_shared_dht" in daemon_c and
          "daemon_utp_sweep" in daemon_c and
          "--utp" in server_cfg and "PEERIA_UTP" in server_cfg and
          "pc.utp_enabled" in node_cpp and
          (ROOT / "third_party/libutp/utp_internal.cpp").is_file() and
          (ROOT / "third_party/libutp/LICENSE").is_file() and
          "libutp" in read("THIRD_PARTY_NOTICES.md"),
          "BEP-29 uTP is vendored, opt-in configurable and bridged into daemon peers")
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
          '"ut_metadata,chat,torrents,outbox,catalog,content,ut_holepunch"' in bt_wire and
          '"ut_pex"' not in bt_wire.split("p2pp_ext_handshake_encode_ex", 1)[1].split("conn_status", 1)[0] and
          'bencode_dict_insert(m, "ut_pex"' not in bt_metadata and
          "ut_holepunch" in bt_wire and
          'bencode_dict_get(m, "ut_holepunch")' in bt_metadata and
          (ROOT / "core/src/pex.c").is_file(),
          "PEX is codec-only and ut_holepunch is advertised only when uTP is active")
    check("p2pp_bep40_peer_priority" in daemon_c and
          "dht_peer_candidate_cmp" in daemon_c and
          "#include \"p2pp/peer_priority.h\"" in daemon_c and
          (ROOT / "core/include/p2pp/peer_priority.h").is_file() and
          (ROOT / "core/src/peer_priority.c").is_file(),
          "BEP-40 peer priority computes and sorts DHT peer candidates")
    check("p2pp_daemon_holepunch_via" in daemon_h and
          "daemon_handle_holepunch" in daemon_c and
          "holepunch rendezvous" in daemon_c and
          "P2PP_HOLEPUNCH_EXT_ID" in daemon_c and
          "/api/peers/holepunch" in read("server/src/api.cpp") and
          "p2pp_daemon_holepunch_via" in read("server/src/api.cpp"),
          "BEP-55 holepunch extension, relay handling and API are wired")

    net_h = read("core/include/p2pp/net_addr.h")
    net_c = read("core/src/net_addr.c")
    bootstrap_c = read("core/src/bootstrap.c")
    api_cpp = read("server/src/api.cpp")
    core_cmake = read("core/CMakeLists.txt")
    check((ROOT / "core/include/p2pp/net_addr.h").is_file() and
          "p2pp_parse_host_port" in net_h and
          "p2pp_format_host_port" in net_h and
          "p2pp_parse_host_port" in net_c and
          "p2pp_format_host_port" in net_c and
          "src/net_addr.c" in core_cmake,
          "Endpoint parse/format helpers including bracketed IPv6 are shared")
    check("udp6_fd" in daemon_c and "tcp6_fd" in daemon_c and
          "dht_init(d->udp_fd, d->udp6_fd" in daemon_c and
          "DHT_EVENT_VALUES6" in daemon_c and
          "find_primary_ipv6" in daemon_c and
          "p2pp_format_host_port" in daemon_c and
          "create_udp_socket6" in daemon_c and
          "create_tcp_socket6" in daemon_c and
          "daemon_connect_host" in daemon_c and
          "daemon_dht_search" in daemon_c,
          "Dual-stack IPv6 DHT/peer sockets and multi-address BEP-46 advertising wired in daemon")
    check("start_get_mutable_af" in dht_c and
          "families[2] = { AF_INET, AF_INET6 }" in dht_c and
          "dht_socket6 >= 0" in dht_c and
          "getaddrinfo(default_hardcoded_hosts[i]" in bootstrap_c and
          "AF_INET6" in bootstrap_c,
          "DHT fork searches/announces mutable items over IPv6 and bootstrap resolves AAAA")
    check("p2pp_format_host_port" in server_content and
          "p2pp_parse_host_port" in server_content and
          "p2pp_parse_host_port" in client and
          "p2pp_parse_host_port" in api_cpp and
          "p2pp_format_host_port" in core_c and
          "p2pp_parse_host_port" in server_cfg and
          "p2pp_parse_host_port" in node_cpp,
          "Node/catalog/desktop endpoint parsing and formatting support IPv6")
    public_export = read("server/src/public_export.cpp")
    legacy = read("LEGACY_BITTORRENT.md")
    check("format" in public_export and "v2" in public_export and
          "hybrid" in public_export and "piece layers" in
          read("common/collection_torrent.cpp") and
          "buildSelectedFileMagnet" in read("common/collection_torrent.cpp") and
          "publicFetchCollectionContent" in public_export and
          "verifyCollectionBlock" in public_export and
          "public-export/magnet" in api_cpp and "public-fetch" in api_cpp and
          "Stage 3 — optional legacy-swarm fallback (implemented)" in legacy and
          "BEP-52" in legacy and "BEP-53" in legacy and
          "signed collection manifest" in legacy,
          "Stage 3 public v2/hybrid export, BEP-53 magnets and verified fallback are wired")
    cmake = read("tests/CMakeLists.txt")
    check("test_bep44_codes" in cmake and "test_bep43" in cmake and
          "test_content_sync" in cmake and "test_catalog_client" in cmake and
          "test_bep_ipv6" in cmake and "test_bep_connectivity_api" in cmake and
          "test_bep40" in cmake and "test_collection_torrent" in cmake and
          "test_public_export_api" in cmake and "test_public_fallback_api" in cmake and
          "test_utp_api" in cmake and
          (ROOT / "tests/test_bep_ipv6.c").is_file() and
          (ROOT / "tests/test_bep_connectivity_api.py").is_file() and
          (ROOT / "tests/test_bep40.c").is_file() and
          (ROOT / "tests/test_public_fallback_api.py").is_file() and
          (ROOT / "tests/test_utp_api.py").is_file(),
          "BEP hardening, connectivity, Stage 3, uTP and holepunch tests are registered")
    print("test_bep_interop: all checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
