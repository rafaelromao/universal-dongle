#!/usr/bin/env bash
# Optional standalone container launcher; never used by the keyboards submodule.
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if command -v podman >/dev/null 2>&1; then
    engine=podman
    mount="$root:/workdir:Z"
elif command -v docker >/dev/null 2>&1; then
    engine=docker
    mount="$root:/workdir"
else
    echo "Install Podman or Docker, or use ./build.sh with the documented Linux prerequisites." >&2
    exit 1
fi
image=localhost/universal-dongle:ubuntu22.04
if ! "$engine" image inspect "$image" >/dev/null 2>&1; then
    "$engine" build -t "$image" -f "$root/Containerfile" "$root"
fi
exec "$engine" run --rm -v "$mount" -w /workdir \
    -e GIT_CONFIG_COUNT=1 -e GIT_CONFIG_KEY_0=safe.directory -e 'GIT_CONFIG_VALUE_0=*' \
    "$image" ./build.sh "$@"
