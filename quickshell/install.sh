#!/usr/bin/env bash
# Copy the plugin for Omarchy's plugin registry. Enabling it is a separate step.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
plugin="$HOME/.config/omarchy/plugins/rafaelromao.universal-dongle"
if [[ -e "$plugin" || -L "$plugin" ]]; then
    printf 'Plugin already installed at %s. Remove it with omarchy-plugin-remove before reinstalling.\n' "$plugin" >&2
    exit 1
fi

command_path="$(cd "$root/../host/bin" && pwd)/universal-dongle"
mkdir -p "$plugin"
install -m 644 "$root"/omarchy/{manifest.json,Model.js,BarWidget.qml,BatteryMonitors.qml,qmldir} "$plugin/"
python3 - "$plugin/BarWidget.qml" "$command_path" <<'PY'
import json
from pathlib import Path
import sys

widget = Path(sys.argv[1])
widget.write_text(widget.read_text().replace(
    '"__UNIVERSAL_DONGLE_COMMAND__"', json.dumps(sys.argv[2], ensure_ascii=False)
))
PY
if command -v omarchy-plugin-validate >/dev/null; then
    omarchy-plugin-validate "$plugin"
fi
printf 'Installed to %s\n' "$plugin"
