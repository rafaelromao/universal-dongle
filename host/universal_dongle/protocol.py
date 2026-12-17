"""Universal Dongle battery telemetry protocol, version 1 (docs/telemetry-protocol.md).

Pure encoding and decoding of the 63-byte feature report 102 on the dongle's
configuration interface. Mirrors firmware/battery_telemetry.h; both sides are
tested against firmware/testdata/telemetry-golden.txt.
"""

from dataclasses import dataclass
import struct
from typing import List, Optional

REPORT_ID = 102
REPORT_SIZE = 63  # without the report ID byte
HEADER_SIZE = 10
MAGIC = b"UD"
VERSION = 1  # major: a different one is incompatible

COMMAND_INFO = 1
COMMAND_DEVICE = 2
COMMAND_SOURCE = 3

STATUS_OK = 0
STATUS_NO_REQUEST = 1
STATUS_BAD_REQUEST = 2
STATUS_UNSUPPORTED_VERSION = 3
STATUS_UNKNOWN_COMMAND = 4
STATUS_NOT_FOUND = 5

DEVICE_CONNECTED = 1 << 0
DEVICE_DISCOVERED = 1 << 1

SOURCE_VALID = 1 << 0
SOURCE_STALE = 1 << 1
SOURCE_NOTIFYING = 1 << 2
SOURCE_POLLED = 1 << 3

UNKNOWN_LEVEL = 0xFF
UNKNOWN_AGE = 0xFFFFFFFF

KINDS = {0: "unspecified", 1: "central", 2: "peripheral", 3: "left", 4: "right"}

# The telemetry collection the firmware appends to the configuration
# interface's report descriptor: how a compatible dongle is recognized.
TELEMETRY_DESCRIPTOR = bytes([0x06, 0x00, 0xFF, 0x09, 0x22, 0xA1, 0x01, 0x09, 0x22, 0x85, REPORT_ID,
                              0x75, 0x08, 0x95, REPORT_SIZE, 0xB1, 0x02, 0xC0])
# HID Remapper's own configuration collection (report 100): a dongle whose
# firmware predates telemetry.
CONFIG_DESCRIPTOR = bytes([0x09, 0x20, 0xA1, 0x01, 0x09, 0x20, 0x85, 100])


class ProtocolError(Exception):
    """A response that does not follow the protocol."""


class IncompatibleFirmware(ProtocolError):
    """The dongle speaks another major protocol version."""

    def __init__(self, version):
        super().__init__(f"firmware speaks telemetry protocol {version}, this tool speaks {VERSION}")
        self.version = version


@dataclass
class Response:
    version: int
    command: int
    sequence: int
    status: int
    generation: int
    payload: bytes


@dataclass
class Info:
    max_devices: int
    max_sources: int
    slots: List[int]
    boot_id: int
    minor: int
    generation: int = 0  # from the response header


@dataclass
class DeviceRecord:
    slot: int
    connected: bool
    discovered: bool
    id: int
    source_count: int
    since_s: int
    name: str


@dataclass
class SourceRecord:
    slot: int
    index: int
    kind: str
    level: Optional[int]
    valid: bool
    stale: bool
    notifying: bool
    polled: bool
    handle: int
    cpf_namespace: int
    cpf_description: int
    age_s: Optional[int]
    label: str


def encode_request(command, sequence, a0=0, a1=0):
    """The 63 bytes of a request, without the report ID."""
    request = bytearray(REPORT_SIZE)
    request[0:2] = MAGIC
    request[2] = VERSION
    request[3] = command
    request[4] = sequence & 0xFF
    request[5] = a0
    request[6] = a1
    return bytes(request)


def decode_response(data):
    """A response's header; raises ProtocolError or IncompatibleFirmware."""
    data = bytes(data)
    if len(data) != REPORT_SIZE or data[0:2] != MAGIC:
        raise ProtocolError("not a Universal Dongle telemetry response")
    if data[2] != VERSION:
        raise IncompatibleFirmware(data[2])
    generation = struct.unpack_from("<I", data, 6)[0]
    return Response(data[2], data[3], data[4], data[5], generation, data[HEADER_SIZE:])


def _text(raw, length, limit):
    return raw[:min(length, limit)].decode("utf-8", errors="replace")


def decode_info(payload):
    max_devices, max_sources, mask, boot_id, minor = struct.unpack_from("<BBHIB", payload, 0)
    slots = [i for i in range(min(max_devices, 16)) if mask & (1 << i)]
    return Info(max_devices, max_sources, slots, boot_id, minor)


def decode_device(payload):
    slot, flags, device_id, source_count, since_s, name_len = struct.unpack_from("<BBIBxIB", payload, 0)
    name = _text(payload[13:], name_len, len(payload) - 13)
    return DeviceRecord(slot, bool(flags & DEVICE_CONNECTED), bool(flags & DEVICE_DISCOVERED), device_id,
                        source_count, since_s, name)


def decode_source(payload):
    slot, index, kind, level, flags, handle, namespace, description, age, label_len = struct.unpack_from(
        "<BBBBBHBHIB", payload, 0)
    valid = bool(flags & SOURCE_VALID) and level != UNKNOWN_LEVEL
    return SourceRecord(
        slot=slot,
        index=index,
        kind=KINDS.get(kind, "unspecified"),
        level=level if valid else None,
        valid=valid,
        stale=bool(flags & SOURCE_STALE),
        notifying=bool(flags & SOURCE_NOTIFYING),
        polled=bool(flags & SOURCE_POLLED),
        handle=handle,
        cpf_namespace=namespace,
        cpf_description=description,
        age_s=None if age == UNKNOWN_AGE or not valid else age,
        label=_text(payload[15:], label_len, len(payload) - 15),
    )


def descriptor_kind(descriptor):
    """'telemetry' for a compatible dongle, 'legacy' for HID Remapper's
    configuration interface without telemetry, else None."""
    descriptor = bytes(descriptor)
    if TELEMETRY_DESCRIPTOR in descriptor:
        return "telemetry"
    if CONFIG_DESCRIPTOR in descriptor:
        return "legacy"
    return None
