# Battery telemetry

Battery telemetry is optional. Normal typing and pairing do not require a
host program. The receiver reads standard Battery Level characteristics from
host-facing BLE HID devices, including battery levels proxied by a split
keyboard's own central.

## Install the Linux CLI

From the checkout, run `host/bin/universal-dongle` directly, put a symlink to
that launcher in `~/.local/bin`, or run `pipx install ./host`. The CLI uses
Python 3.8+ and Linux hidraw, with no Python runtime dependencies.

Install the udev rule if the CLI reports permission denied:

```sh
sudo install -m 644 host/udev/70-universal-dongle.rules /etc/udev/rules.d/
sudo udevadm control --reload
```

Reconnect the receiver. The rule grants the active local user access to
interface 01 of `cafe:baf2`, also used by the WebHID configurator. If you
configured custom USB IDs, adjust the rule for those IDs. Run the CLI as
your ordinary user:

```sh
universal-dongle battery
universal-dongle battery --json
universal-dongle battery --watch --json
```

Watch checks each receiver every five seconds by default and only rereads
records when the registry changes. Use `--interval SECONDS` to change this.
All discovered receivers are enumerated independently.

### Aliases and physical mapping

Use `$XDG_CONFIG_HOME/universal-dongle/config.json` (default
`~/.config/universal-dongle/config.json`), `$UNIVERSAL_DONGLE_CONFIG`, or
`battery --config PATH`. Find device IDs and source keys in `--json`.

```json
{
  "devices": {
    "12c8fc8d": {
      "name": "Desk split",
      "sources": {
        "central": {"label": "Right", "side": "right"},
        "peripheral-0": {"label": "Left", "side": "left"}
      }
    }
  }
}
```

The device's reported name can also serve as a key; the ID takes precedence.
Source keys use a known role or a slug of the characteristic description,
then fall back to `battery` or `peripheral`. Duplicate keys are numbered
in discovery order. Verify physical sides before assigning them; a split
slot number does not identify a side.

## JSON schema, version 1

One-shot `--json` prints one document. With `--watch` it prints one complete
document per changed line. Consumers should ignore unknown keys.

- Top level: `schema_version` (integer), `status` (`ok`, `no-dongle`,
  `permission-denied`, `incompatible-firmware`, or `error`), `message`
  (string or null), `time` (Unix seconds), and `dongles` and `devices` arrays.
- Dongle: `path`, `status`, and `message`; `protocol_version`, `boot_id`
  (hex string), `generation`, and `consistent` are null on failure.
- Device: `dongle` indexes the dongle array; `slot` is its current registry
  slot. `id` is an opaque hex ID. `name` includes aliases; `reported_name`
  may be null. `connected`, `state` (`connected` or `disconnected`),
  `discovered`, and `since_s` describe the link and completed discovery.
  `sources` can be empty.
- Source: `key`, `kind` (`unspecified`, `central`, `peripheral`, `left`,
  `right`), display `label`, optional physical `side`, `level` (integer
  0–100 or null), `state` (`valid`, `stale`, `unknown`), `age_s` (integer
  or null), `notifying`, `polled`, and raw user `description` (string or null).

A one-shot exit status of 0 means at least one receiver was read; 3 means
absent, 4 permission denied, 5 incompatible firmware, 1 another error, and 2
invalid usage. Watch recovers after unplug and reconnect.

## Optional Omarchy menubar plugin

This optional plugin was developed for the Quickshell-based menubar used by
Omarchy. Other Quickshell configurations and Linux distributions are not
supported. Its manifest and QML were checked against the installed Omarchy
shell; live desktop and hardware testing is pending. See
[quickshell/README.md](https://github.com/rafaelromao/universal-dongle/blob/main/quickshell/README.md)
for a summary of its settings and files.

From a checkout you intend to keep, run:

```sh
bash quickshell/install.sh
omarchy-shell shell rescanPlugins
omarchy-plugin-enable rafaelromao.universal-dongle --section right
```

The widget uses the current Omarchy theme and runs the CLI in watch mode.
Click for details; scroll when there are more sources than fit. To configure,
edit its existing layout entry in `~/.config/omarchy/shell.json`:

```json
{
  "id": "rafaelromao.universal-dongle",
  "lowThreshold": 20,
  "criticalThreshold": 10,
  "showDisconnected": false,
  "compact": false
}
```

`compact` shows only the icon. Set `command` to an absolute CLI executable
path to override the installed launcher. Aliases and side mappings come
from the CLI configuration. Restart the shell after editing that file so
the CLI reloads its configuration.

If the widget reports no dongle, check USB and confirm the CLI can see it.
For incompatible firmware, use a receiver build with telemetry. For USB
permissions, install the rule above. If the command is missing, check that
the original checkout still exists or set `command`. A connected keyboard
may have no battery service or may report only its own battery.

Remove the widget with `omarchy-plugin-remove rafaelromao.universal-dongle`.
The CLI and its configuration are independent of the plugin.

## Manual validation pending

Build with `./init.sh` or download the PR firmware artifact. With approval,
double-press the receiver's reset and copy only `universal-dongle.uf2` to its
UF2 volume. Keep the previous image for rollback; no settings-reset image
is needed for a receiver already running Universal Dongle. Update keyboard
firmware only if its host-facing build lacks battery reporting.

Run `universal-dongle battery --watch --json`, wake all five keyboards, and
compare each available source against the keyboard's reported BLE readings.
Check notification propagation, sleep/wake, individual keyboard reconnect,
USB removal/reconnect, host suspend/resume, and bar restart. Confirm typing,
pairing, and WebHID configuration during monitoring; check latency and
resource use under simultaneous input. This checklist is pending.
