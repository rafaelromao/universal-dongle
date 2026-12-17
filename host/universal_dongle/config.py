"""Optional host-side names: device aliases and battery source labels/sides.

~/.config/universal-dongle/config.json (or $UNIVERSAL_DONGLE_CONFIG):

    {
      "devices": {
        "1288fc8d":      {"name": "Desk split", "sources": {"central": "Right", "peripheral-0": "Left"}},
        "Example Board": {"name": "Travel board"}
      }
    }

A device is matched by its id (as the CLI prints it) first, then by the name it
reports. A source is matched by its key; its value is a label, or an object
with "label" and/or "side" ("left" or "right"). A label of Left or Right also
sets the side.
"""

import json
import os
from pathlib import Path

SIDES = ("left", "right")


class ConfigError(Exception):
    pass


def default_path():
    if os.environ.get("UNIVERSAL_DONGLE_CONFIG"):
        return Path(os.environ["UNIVERSAL_DONGLE_CONFIG"])
    base = os.environ.get("XDG_CONFIG_HOME") or os.path.join(os.path.expanduser("~"), ".config")
    return Path(base) / "universal-dongle" / "config.json"


class Config:
    def __init__(self, devices=None):
        self.devices = devices or {}

    @classmethod
    def from_dict(cls, data):
        if not isinstance(data, dict) or not isinstance(data.get("devices", {}), dict):
            raise ConfigError('expected {"devices": {...}}')
        devices = {}
        for key, entry in data.get("devices", {}).items():
            if not isinstance(entry, dict):
                raise ConfigError(f"device {key!r}: expected an object")
            name = entry.get("name")
            if name is not None and not isinstance(name, str):
                raise ConfigError(f"device {key!r}: name must be a string")
            sources = {}
            source_entries = entry.get("sources", {})
            if not isinstance(source_entries, dict):
                raise ConfigError(f"device {key!r}: sources must be an object")
            for skey, value in source_entries.items():
                if isinstance(value, str):
                    value = {"label": value}
                if not isinstance(value, dict):
                    raise ConfigError(f"device {key!r}, source {skey!r}: expected a label or an object")
                label, side = value.get("label"), value.get("side")
                if label is not None and not isinstance(label, str):
                    raise ConfigError(f"device {key!r}, source {skey!r}: label must be a string")
                if side is None and isinstance(label, str) and label.lower() in SIDES:
                    side = label.lower()
                if side is not None and side not in SIDES:
                    raise ConfigError(f"device {key!r}, source {skey!r}: side must be left or right")
                sources[skey] = {"label": label, "side": side}
            devices[key] = {"name": name, "sources": sources}
        return cls(devices)

    @classmethod
    def load(cls, path=None):
        """The config at `path` (or the default location); empty if absent."""
        explicit = path is not None
        path = Path(path) if explicit else default_path()
        try:
            text = path.read_text(encoding="utf-8")
        except FileNotFoundError:
            if explicit:
                raise ConfigError(f"{path}: not found")
            return cls()
        except OSError as e:
            raise ConfigError(f"{path}: {e.strerror}")
        try:
            return cls.from_dict(json.loads(text))
        except ValueError as e:
            raise ConfigError(f"{path}: {e}")
        except ConfigError as e:
            raise ConfigError(f"{path}: {e}")

    def device(self, device_id, reported_name):
        """The entry for a device, by id first, then by reported name."""
        return self.devices.get(device_id) or (self.devices.get(reported_name) if reported_name else None) or {
            "name": None, "sources": {}}
