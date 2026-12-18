# Universal Dongle battery widget (Omarchy)

An optional bar widget for [Omarchy](https://omarchy.org)'s Quickshell-based
menubar. It shows the lowest battery level among the keyboards connected to a
Universal Dongle and lists every keyboard and battery source in a popup.
Other Quickshell configurations are not supported.

The widget does not talk to the dongle itself. It runs the
[host CLI](../host/README.md) as `universal-dongle battery --watch --json` and
displays what it prints, so the CLI requirements apply:

- a dongle running firmware with battery telemetry;
- Linux hidraw access to the dongle, via `host/udev/70-universal-dongle.rules`
  (see [docs/battery.md](../docs/battery.md#install-the-linux-cli));
- Python 3.8+ for the CLI.

## Install

From a checkout you intend to keep (the widget runs the CLI from it):

```sh
bash quickshell/install.sh
omarchy-shell shell rescanPlugins
omarchy-plugin-enable rafaelromao.universal-dongle --section right
```

`install.sh` copies the plugin to
`~/.config/omarchy/plugins/rafaelromao.universal-dongle`, writes the absolute
path of `host/bin/universal-dongle` into it, and validates it with
`omarchy-plugin-validate` when available. It does not change your bar layout;
enabling the widget is the separate step above. If the plugin is already
installed, the installer stops: remove it first to reinstall.

## Use and settings

The bar shows a keyboard glyph and the lowest current level, in the theme's
urgent colour when it is low. Click it for every keyboard and source; stale
readings show their age.

Settings go in the widget's layout entry in `~/.config/omarchy/shell.json`:

```json
{
  "id": "rafaelromao.universal-dongle",
  "lowThreshold": 20,
  "criticalThreshold": 10,
  "showDisconnected": false,
  "compact": false
}
```

| Setting | Default | Meaning |
| --- | --- | --- |
| `lowThreshold` | `20` | Level (%) at or below which the bar turns urgent |
| `criticalThreshold` | `10` | Level (%) at or below which an alert glyph shows; never above `lowThreshold` |
| `showDisconnected` | `false` | List recently disconnected keyboards in the popup |
| `compact` | `false` | Show only the icon in the bar |
| `command` | installed launcher | Absolute path of another `universal-dongle` executable |

Device aliases and left/right labels come from the CLI's configuration file,
not from the widget: see
[Aliases and physical mapping](../docs/battery.md#aliases-and-physical-mapping).
Restart the shell after editing that file.

All widgets with the same `command` share one CLI process across screens. If
the CLI exits, the widget restarts it after 2 s, doubling up to one minute.

## Troubleshooting

| Widget says | Check |
| --- | --- |
| No Universal Dongle found | USB connection; `universal-dongle battery` from a terminal |
| No permission | Install the udev rule and replug the dongle |
| Incompatible firmware | Flash a receiver build with battery telemetry |
| Command not found | The original checkout still exists, or set `command` |
| No battery telemetry | The keyboard exposes no standard Battery Service |

## Remove

```sh
omarchy-plugin-remove rafaelromao.universal-dongle
```

The CLI and its configuration are independent of the plugin.

## Files and tests

- `omarchy/manifest.json`, `qmldir`: plugin manifest and module
- `omarchy/BarWidget.qml`: the bar widget and popup
- `omarchy/BatteryMonitors.qml`: the shared CLI monitor
- `omarchy/Model.js`: Qt-free view logic
- `install.sh`: the installer

```sh
node --test quickshell/tests/*.test.mjs
```
