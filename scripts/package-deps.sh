# Shared Debian package dependency helpers for Peeria .deb packaging scripts.
# Source this file after declaring DEPS="" and SEEN_DEPS=(...).

# Add comma-separated runtime package dependencies derived from the binary's
# direct ELF NEEDED libraries. Using direct NEEDED entries avoids recording
# transitive libraries from the build host (e.g. libicu74/libflac12t64), and
# emitting t64/non-t64 alternatives keeps a baseline Ubuntu 24.04 build
# installable on newer Ubuntu releases whose Qt package names dropped the t64
# suffix (while the SONAMEs remain compatible).
peeria_add_elf_depends() {
    local bin="$1"
    local soname path real pkg alt1 alt2 spec
    if ! command -v readelf >/dev/null 2>&1; then
        echo "Error: readelf (binutils) is required to compute .deb dependencies." >&2
        return 1
    fi
    if command -v ldd >/dev/null 2>&1; then
        local ldd_out
        ldd_out="$(ldd "$bin" 2>/dev/null || true)"
        if printf '%s\n' "$ldd_out" | grep 'not found' >/dev/null; then
            echo "Error: $bin has unresolved shared libraries:" >&2
            printf '%s\n' "$ldd_out" | grep 'not found' >&2
            return 1
        fi
    fi
    while IFS= read -r soname; do
        [ -n "$soname" ] || continue
        # awk exits after the first match, so tolerate the resulting SIGPIPE
        # in the producer under `set -o pipefail`.
        path="$(ldconfig -p 2>/dev/null | awk -v s="$soname" '$1 == s { print $NF; exit }' || true)"
        if [ -z "$path" ] && [ -n "${ldd_out:-}" ]; then
            path="$(printf '%s\n' "$ldd_out" | awk -v s="$soname" '$1 == s { for (i = 1; i <= NF; i++) if ($i ~ /^\//) { print $i; exit } }' || true)"
        fi
        [ -n "$path" ] || continue
        # Resolve merged-/usr symlinks (/lib -> /usr/lib) before dpkg -S.
        real="$(readlink -f "$path" 2>/dev/null || printf '%s' "$path")"
        pkg="$(dpkg -S "$real" 2>/dev/null | grep -E '^[A-Za-z0-9+.-]+(:[A-Za-z0-9]+)?: /' | head -1 | cut -d: -f1 || true)"
        [ -n "$pkg" ] || continue
        case "$pkg" in
            *t64) alt1="$pkg"; alt2="${pkg%t64}" ;;
            *)    alt1="$pkg"; alt2="${pkg}t64" ;;
        esac
        [ -n "${SEEN_DEPS[$alt1]:-}" ] && continue
        SEEN_DEPS[$alt1]=1
        if [ "$alt1" = "$alt2" ]; then
            spec="$alt1"
        else
            spec="$alt1 | $alt2"
        fi
        DEPS="${DEPS:+$DEPS, }$spec"
    done < <(readelf -d "$bin" 2>/dev/null | awk '/\(NEEDED\)/ { gsub(/\[|\]/, "", $5); print $5 }')
}
