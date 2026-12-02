#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
EXT="$ROOT/external"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

command -v curl >/dev/null 2>&1 || { echo "fetch-deps: curl is required" >&2; exit 1; }
command -v sha256sum >/dev/null 2>&1 || { echo "fetch-deps: sha256sum is required" >&2; exit 1; }
command -v tar >/dev/null 2>&1 || { echo "fetch-deps: tar is required" >&2; exit 1; }

mkdir -p "$EXT/src/mbedtls" "$EXT/src/stb"

# Official Mbed TLS 4.1.2 release archive (4.1 is the LTS branch).
MBEDTLS_URL="https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-4.1.2/mbedtls-4.1.2.tar.bz2"
MBEDTLS_SHA256="392215e5e4846df04e2f4c4516079303bd73edde837d8f3e68fb4d4d7ddf0126"
curl --proto '=https' --tlsv1.2 --fail --location --retry 3 \
    "$MBEDTLS_URL" -o "$TMP/mbedtls-4.1.2.tar.bz2"
printf '%s  %s\n' "$MBEDTLS_SHA256" "$TMP/mbedtls-4.1.2.tar.bz2" | sha256sum --check --status || {
    echo "fetch-deps: Mbed TLS archive SHA-256 mismatch; refusing to extract" >&2
    exit 1
}
tar -xjf "$TMP/mbedtls-4.1.2.tar.bz2" -C "$TMP"
MBEDTLS_DIR="$TMP/mbedtls-4.1.2"
[[ -f "$MBEDTLS_DIR/CMakeLists.txt" && -f "$MBEDTLS_DIR/LICENSE" ]] || {
    echo "fetch-deps: official Mbed TLS archive has an unexpected layout" >&2
    exit 1
}
rm -rf "$EXT/src/mbedtls/4.1.2"
mv "$MBEDTLS_DIR" "$EXT/src/mbedtls/4.1.2"

# The stb repo's upstream README lists v2.34 (2026-11-19). Verify the banner
# after download so a future incompatible revision is not silently accepted.
curl --proto '=https' --tlsv1.2 --fail --location --retry 3 \
    "https://raw.githubusercontent.com/nothings/stb/master/stb_image.h" \
    -o "$TMP/stb_image.h"
grep -q 'stb_image - v2.34' "$TMP/stb_image.h" || {
    echo "fetch-deps: expected stb_image v2.34; refusing an unreviewed version" >&2
    exit 1
}
install -m 0644 "$TMP/stb_image.h" "$EXT/src/stb/stb_image.h"

cat > "$EXT/SOURCES.txt" <<'MANIFEST'
Mbed TLS 4.1.2
  Source: https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-4.1.2
  Archive: mbedtls-4.1.2.tar.bz2
  SHA-256: 392215e5e4846df04e2f4c4516079303bd73edde837d8f3e68fb4d4d7ddf0126
  License: inspect upstream LICENSE before redistribution

stb_image 2.34
  Source: https://github.com/nothings/stb
  File: stb_image.h
  Version banner checked by fetch_optional_deps.sh
  License: dual public-domain / MIT (license text is in the header)
MANIFEST

echo "Optional sources downloaded and version-checked under external/src/."
echo "They are source inputs only; this script does not claim that IPSOS TLS or imgview is built."
