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
Usage: ./build.sh [-p] [-v] [--source] [--hud-relay]
Build the patched nRF52840 SuperMini receiver from pinned upstream source.
Run on Linux with the documented build dependencies (or in the build container).
  -p, -v          Accepted for consistency; upstream always builds pristine and verbose.
  --source        Alias for the default source build.
  --hud-relay     Experimental single-source ZMK Layer HUD via USB CDC.
  -h, --help      Show this help.
Default output: build/artifacts/universal-dongle.uf2
Set UNIVERSAL_DONGLE_BUILD_DIR and UNIVERSAL_DONGLE_ARTIFACT_DIR to override
the cache and artifact directories.
HELP
}

hud_relay=false
while (( $# > 0 )); do
    case "$1" in
        --source|-p|-v) ;;
        --hud-relay) hud_relay=true ;;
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
app_src="$src/firmware-bluetooth/src"
# Applied in order on top of the pinned upstream, and reverted in reverse order.
patches=("$firmware"/patches/*.patch)
# Our own sources, copied next to upstream's main.cc for the build only.
sources=(pairing_window.h battery_telemetry.h battery_discovery.h battery_gatt.h battery_gatt.cc
    usb_host_os_classify.h usb_host_os_callbacks.h usb_host_os.h usb_host_os.cc
    os_signal.h os_signal_gatt.h os_signal_gatt.cc
    led_forward.h led_forward_gatt.h led_forward_gatt.cc)
optional_patch="$firmware/optional/hud-relay.patch"
all_sources=("${sources[@]}" hud_relay.h hud_relay_zephyr.h hud_relay_zephyr.cc)
all_patches=("${patches[@]}" "$optional_patch")
if [[ "$hud_relay" == true ]]; then
    artifact="$artifact_dir/universal-dongle-hud-relay.uf2"
    sources=("${all_sources[@]}")
    patches=("${all_patches[@]}")
fi
tmp="$(mktemp "$artifact_dir/.universal-dongle.XXXXXXXX")"
applied=()
copied=false

remove_sources() {
    local file
    for file in "${sources[@]}"; do
        rm -f "$app_src/$file"
    done
}

revert_patches() {
    local i
    for (( i = ${#applied[@]} - 1; i >= 0; i-- )); do
        git -C "$src" apply --reverse "${applied[i]}"
    done
    applied=()
}

cleanup() {
    rm -f "$tmp"
    if [[ "$copied" == true ]]; then
        remove_sources
    fi
    revert_patches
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
# Recover our own interrupted build, but never reset unrelated tracked edits:
# revert whichever of our patches are still applied, last first.
interrupted=false
for (( i = ${#all_patches[@]} - 1; i >= 0; i-- )); do
    if git -C "$src" apply --reverse --check "${all_patches[i]}" >/dev/null 2>&1; then
        git -C "$src" apply --reverse "${all_patches[i]}"
        interrupted=true
    fi
done
for file in "${all_sources[@]}"; do
    if [[ -e "$app_src/$file" || -L "$app_src/$file" ]]; then
        if [[ "$interrupted" == true && ! -L "$app_src/$file" ]] &&
            [[ -z "$(git -C "$src" ls-files "firmware-bluetooth/src/$file")" ]] &&
            cmp -s "$firmware/$file" "$app_src/$file"; then
            rm -f "$app_src/$file"
        else
            echo "Unexpected source file: $app_src/$file" >&2
            exit 1
        fi
    fi
done
if [[ -n "$(git -C "$src" status --porcelain --untracked-files=no)" ]]; then
    echo "Unexpected changes in $src; remove the cache and retry." >&2
    exit 1
fi
for patch in "${patches[@]}"; do
    git -C "$src" apply --check "$patch"
    git -C "$src" apply "$patch"
    applied+=("$patch")
done
copied=true
for file in "${sources[@]}"; do
    cp "$firmware/$file" "$app_src/$file"
done

built="$src/firmware-bluetooth/artifacts/$UPSTREAM_ASSET"
rm -f "$built"
"$root/scripts/universal-dongle-build.sh" "$src/firmware-bluetooth" "$cache_dir"
cp "$built" "$tmp"
python3 "$firmware/verify_uf2.py" "$tmp"

# Publish only validated, custom-compiled images. Never substitute stock UF2.
chmod 644 "$tmp"
mv -f "$tmp" "$artifact"
printf 'Firmware ready: %s\n' "$artifact"
