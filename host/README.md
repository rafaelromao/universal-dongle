# universal-dongle (host CLI)

Reads the battery levels of the keyboards connected to a Universal Dongle over
USB HID. Python 3.8+ standard library only; Linux (hidraw) only for now.

```sh
universal-dongle battery           # human-readable
universal-dongle battery --json    # JSON document, schema version 1
universal-dongle battery --watch --json   # one JSON line per change
```

Run it from a checkout with `host/bin/universal-dongle` (or link that file into
`~/.local/bin`), or install it with `pipx install ./host`. Install
`udev/70-universal-dongle.rules` so it works without root.

See [docs/battery.md](../docs/battery.md) for installation, the JSON schema,
aliases, and troubleshooting, and
[docs/telemetry-protocol.md](../docs/telemetry-protocol.md) for the USB protocol.

Tests: `python3 -m unittest discover -s host/tests -t host`
