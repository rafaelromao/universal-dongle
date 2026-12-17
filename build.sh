#!/usr/bin/env bash
# Build the standalone BLE HID receiver independently of the ZMK workspace.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
firmware="$root/firmware"
# shellcheck source=firmware/upstream.env
source "$firmware/upstream.env"
cache_dir="${UNIVERSAL_DONGLE_BUILD_DIR:-$root/build/universal-dongle}"
artifact_dir="${UNIVERSAL_DONGLE_ARTIFACT_DIR:-$root/build/artifacts}"

usage() {
    cat <<'HELP'
Usage: ./build.sh [-p] [-v] [--source]
Build the patched nRF52840 SuperMini receiver from pinned upstream source.
Run on Linux with the documented build dependencies (or in the build container).
  -p, -v          Accepted for consistency; upstream always builds pristine and verbose.
  --source        Alias for the default source build.
  -h, --help      Show this help.
Default output: build/artifacts/universal-dongle.uf2
Set UNIVERSAL_DONGLE_BUILD_DIR and UNIVERSAL_DONGLE_ARTIFACT_DIR to override
the cache and artifact directories.
HELP
}

while (( $# > 0 )); do
    case "$1" in
        --source|-p|-v) ;;
        -h|--help) usage; exit 0 ;;
        *) usage >&2; exit 2 ;;
    esac
    shift
done

# Keep NCS and its Zephyr version isolated from the existing ZMK toolchain.
mkdir -p "$cache_dir" "$artifact_dir"
cache_dir="$(cd "$cache_dir" && pwd)"
artifact_dir="$(cd "$artifact_dir" && pwd)"
artifact="$artifact_dir/universal-dongle.uf2"
src="$cache_dir/source"
patch="$firmware/patches/0001-reset-button-pairing.patch"
header="$src/firmware-bluetooth/src/pairing_window.h"
tmp="$(mktemp "$artifact_dir/.universal-dongle.XXXXXXXX")"
patched=false
cleanup() {
    rm -f "$tmp"
    if [[ "$patched" == true ]]; then
        rm -f "$header"
        git -C "$src" apply --reverse "$patch"
    fi
}
trap cleanup EXIT

if [[ ! -d "$src/.git" ]]; then
    if [[ -e "$src" ]]; then
        echo "Incomplete source checkout: remove $src and retry." >&2
        exit 1
    fi
    mkdir -p "$(dirname "$src")"
    git init "$src"
    git -C "$src" remote add origin "$UPSTREAM_REPO.git"
    git -C "$src" fetch --depth=1 origin "$UPSTREAM_COMMIT"
    git -C "$src" checkout --detach FETCH_HEAD
fi
if [[ "$(git -C "$src" rev-parse HEAD)" != "$UPSTREAM_COMMIT" ]]; then
    echo "Unexpected source revision in $src; remove it and retry." >&2
    exit 1
fi
# Recover our own interrupted build, but never reset unrelated tracked edits.
if git -C "$src" apply --reverse --check "$patch" >/dev/null 2>&1; then
    git -C "$src" apply --reverse "$patch"
    rm -f "$header"
fi
if [[ -n "$(git -C "$src" status --porcelain --untracked-files=no)" || -e "$header" ]]; then
    echo "Unexpected changes in $src; remove the cache and retry." >&2
    exit 1
fi
git -C "$src" apply --check "$patch"
git -C "$src" apply "$patch"
patched=true
cp "$firmware/pairing_window.h" "$header"

built="$src/firmware-bluetooth/artifacts/$UPSTREAM_ASSET"
rm -f "$built"
"$root/scripts/universal-dongle-build.sh" "$src/firmware-bluetooth" "$cache_dir"
cp "$built" "$tmp"
python3 "$firmware/verify_uf2.py" "$tmp"

# Publish only validated, custom-compiled images. Never substitute stock UF2.
chmod 644 "$tmp"
mv -f "$tmp" "$artifact"
printf 'Firmware ready: %s\n' "$artifact"
