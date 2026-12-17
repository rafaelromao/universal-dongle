"""Linux hidraw transport and dongle discovery.

A dongle is recognized by the telemetry collection in its configuration
interface's HID report descriptor (sysfs), not by USB IDs, so a custom
VID/PID keeps working. Only Linux (hidraw) is supported for now.
"""

from dataclasses import dataclass
import fcntl
import os
import re
from typing import List, Optional

from universal_dongle import protocol

_IOC_WRITE, _IOC_READ = 1, 2


def _ioc(direction, kind, number, size):
    return (direction << 30) | (size << 16) | (ord(kind) << 8) | number


def HIDIOCSFEATURE(length):
    return _ioc(_IOC_WRITE | _IOC_READ, "H", 0x06, length)


def HIDIOCGFEATURE(length):
    return _ioc(_IOC_WRITE | _IOC_READ, "H", 0x07, length)


class HidrawTransport:
    def __init__(self, path):
        self.path = path
        self.fd = os.open(path, os.O_RDWR | os.O_CLOEXEC)

    def set_feature(self, report_id, data):
        buf = bytes([report_id]) + bytes(data)
        fcntl.ioctl(self.fd, HIDIOCSFEATURE(len(buf)), buf)

    def get_feature(self, report_id, length):
        buf = bytearray(length + 1)
        buf[0] = report_id
        n = fcntl.ioctl(self.fd, HIDIOCGFEATURE(len(buf)), buf, True)
        return bytes(buf[1:n])

    def close(self):
        if self.fd is not None:
            os.close(self.fd)
            self.fd = None


@dataclass
class Candidate:
    path: str
    kind: str  # "telemetry", or "legacy" for firmware without telemetry
    name: Optional[str] = None

    def open(self):
        return HidrawTransport(self.path)


def _natural(name):
    return [int(p) if p.isdigit() else p for p in re.split(r"(\d+)", name)]


def find_dongles(sys_root="/sys/class/hidraw", dev_root="/dev") -> List[Candidate]:
    """Configuration interfaces of HID Remapper based dongles, in hidraw order."""
    try:
        entries = sorted(os.listdir(sys_root), key=_natural)
    except OSError:
        return []
    found = []
    for entry in entries:
        device = os.path.join(sys_root, entry, "device")
        try:
            with open(os.path.join(device, "report_descriptor"), "rb") as f:
                kind = protocol.descriptor_kind(f.read())
        except OSError:
            continue
        if not kind:
            continue
        name = None
        try:
            with open(os.path.join(device, "uevent"), encoding="utf-8", errors="replace") as f:
                for line in f:
                    if line.startswith("HID_NAME="):
                        name = line.split("=", 1)[1].strip()
        except OSError:
            pass
        found.append(Candidate(os.path.join(dev_root, entry), kind, name))
    return found
