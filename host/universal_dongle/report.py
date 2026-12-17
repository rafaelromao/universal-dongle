"""The `battery` output: a JSON document (schema version 1) and its text form.

The JSON schema is documented in docs/battery.md and pinned by
host/tests/testdata/battery-golden.json.
"""

from collections import Counter
from dataclasses import dataclass
import re
import time
from typing import Optional

from universal_dongle import protocol
from universal_dongle.snapshot import Snapshot

SCHEMA_VERSION = 1

MESSAGES = {
    "no-dongle": "No Universal Dongle with battery telemetry found.",
}


@dataclass
class DongleResult:
    path: str
    snapshot: Optional[Snapshot] = None
    status: str = "ok"  # ok, permission-denied, incompatible-firmware, error
    message: Optional[str] = None


def _slug(text):
    return re.sub(r"[^a-z0-9]+", "-", text.lower()).strip("-")


def _source_keys(sources):
    """Stable keys for host mappings: the role when the firmware knows it,
    else the slug of the source's user description, else "battery"
    ("peripheral" for an unnamed proxied one); repeated keys are numbered in
    discovery (attribute handle) order."""
    bases = []
    for s in sources:
        if s.kind in ("central", "left", "right"):
            bases.append(s.kind)
        elif s.label and _slug(s.label):
            bases.append(_slug(s.label))
        else:
            bases.append("peripheral" if s.kind == "peripheral" else "battery")
    counts, seen, keys = Counter(bases), Counter(), []
    reserved = set(bases)
    taken = set()
    for base in bases:
        seen[base] += 1
        key = base
        if counts[base] > 1:
            key = f"{base}-{seen[base]}"
            while key in reserved or key in taken:
                seen[base] += 1
                key = f"{base}-{seen[base]}"
        taken.add(key)
        keys.append(key)
    return keys


def _default_label(source, key, base_counts):
    if source.kind in ("central", "left", "right"):
        return source.kind.capitalize()
    if source.label:
        return source.label
    word = "Peripheral" if source.kind == "peripheral" else "Battery"
    number = key.rsplit("-", 1)[1] if "-" in key else None
    return f"{word} {number}" if number else word


def _source_doc(source, key, mapping):
    label = mapping.get("label") or _default_label(source, key, None)
    side = mapping.get("side") or (source.kind if source.kind in ("left", "right") else None)
    if source.level is None:
        state = "unknown"
    elif source.stale:
        state = "stale"
    else:
        state = "valid"
    return {
        "key": key,
        "kind": source.kind,
        "label": label,
        "side": side,
        "level": source.level,
        "state": state,
        "age_s": source.age_s,
        "notifying": source.notifying,
        "polled": source.polled,
        "description": source.label or None,
    }


def _device_doc(index, device, config):
    record = device.record
    device_id = f"{record.id:08x}"
    entry = config.device(device_id, record.name)
    keys = _source_keys(device.sources)
    sources = [_source_doc(s, k, entry["sources"].get(k, {})) for s, k in zip(device.sources, keys)]
    return {
        "dongle": index,
        "slot": record.slot,
        "id": device_id,
        "name": entry.get("name") or record.name or f"Unnamed device {device_id}",
        "reported_name": record.name or None,
        "connected": record.connected,
        "state": "connected" if record.connected else "disconnected",
        "discovered": record.discovered,
        "since_s": record.since_s,
        "sources": sources,
    }


def build(results, config, now=None):
    """The JSON document for the results of every dongle found."""
    dongles, devices = [], []
    for index, result in enumerate(results):
        snap = result.snapshot
        dongles.append({
            "path": result.path,
            "status": result.status,
            "message": result.message,
            "protocol_version": protocol.VERSION if snap else None,
            "boot_id": f"{snap.boot_id:08x}" if snap else None,
            "generation": snap.generation if snap else None,
            "consistent": snap.consistent if snap else None,
        })
        if snap:
            devices.extend(_device_doc(index, d, config) for d in snap.devices)
    ok = [d for d in dongles if d["status"] == "ok"]
    if ok:
        status, message = "ok", None
    elif dongles:
        status, message = dongles[0]["status"], dongles[0]["message"]
    else:
        status, message = "no-dongle", MESSAGES["no-dongle"]
    return {
        "schema_version": SCHEMA_VERSION,
        "status": status,
        "message": message,
        "time": int(time.time() if now is None else now),
        "dongles": dongles,
        "devices": devices,
    }


def format_age(seconds):
    if seconds < 60:
        return f"{seconds}s"
    minutes, seconds = divmod(seconds, 60)
    if minutes < 60:
        return f"{minutes}m {seconds}s"
    hours, minutes = divmod(minutes, 60)
    if hours < 24:
        return f"{hours}h {minutes}m"
    days, hours = divmod(hours, 24)
    return f"{days}d {hours}h"


def render_text(doc):
    if doc["status"] != "ok":
        return (doc["message"] or doc["status"]) + "\n"
    lines = []
    several = sum(1 for d in doc["dongles"] if d["status"] == "ok") > 1
    for index, dongle in enumerate(doc["dongles"]):
        if dongle["status"] != "ok":
            lines.append(f"warning: {dongle['path']}: {dongle['message'] or dongle['status']}")
            continue
        if several:
            lines.append(f"Universal Dongle {dongle['path']}")
        for device in (d for d in doc["devices"] if d["dongle"] == index):
            lines.append(device["name"] + ("" if device["connected"] else " (disconnected)"))
            if not device["sources"]:
                lines.append("  no battery telemetry" if device["discovered"] else "  reading…")
                continue
            width = max(len(s["label"]) for s in device["sources"])
            for s in device["sources"]:
                level = "—" if s["level"] is None else f"{s['level']}%"
                line = f"  {s['label'].ljust(width)}  {level:>4}"
                if s["state"] == "unknown":
                    line += "  (unknown)"
                elif s["state"] == "stale":
                    age = f", {format_age(s['age_s'])} old" if s["age_s"] is not None else ""
                    line += f"  (stale{age})"
                lines.append(line)
    if not doc["devices"]:
        lines.append("No keyboards connected.")
    return "\n".join(lines) + "\n"
