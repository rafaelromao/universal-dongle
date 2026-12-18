"""Reading a consistent snapshot of a dongle's battery registry."""

from dataclasses import dataclass, field
from secrets import randbelow
from typing import List

from universal_dongle import protocol


class Client:
    """Request/response over one transport, matching each response to its
    request by sequence number. Another program using the interface at the
    same time (the WebHID configurator, a second CLI) can take a response
    meant for us; such a request is simply asked again."""

    def __init__(self, transport, retries=4):
        self.transport = transport
        self.retries = retries
        self.sequence = randbelow(256)

    def request(self, command, a0=0, a1=0):
        for _ in range(self.retries + 1):
            self.sequence = (self.sequence + 1) & 0xFF
            self.transport.set_feature(protocol.REPORT_ID, protocol.encode_request(command, self.sequence, a0, a1))
            r = protocol.decode_response(self.transport.get_feature(protocol.REPORT_ID, protocol.REPORT_SIZE))
            if r.sequence != self.sequence or r.command != command or r.status == protocol.STATUS_NO_REQUEST:
                continue
            if r.status == protocol.STATUS_OK:
                if command == protocol.COMMAND_DEVICE and r.payload[0] != a0:
                    continue
                if command == protocol.COMMAND_SOURCE and (r.payload[0], r.payload[1]) != (a0, a1):
                    continue
            return r
        raise protocol.ProtocolError("the dongle kept answering other requests; is another program using it?")


@dataclass
class Device:
    record: protocol.DeviceRecord
    sources: List[protocol.SourceRecord] = field(default_factory=list)


@dataclass
class Snapshot:
    boot_id: int
    generation: int
    devices: List[Device]
    consistent: bool = True


def _ok(r, what):
    if r.status != protocol.STATUS_OK:
        raise protocol.ProtocolError(f"{what} failed with status {r.status}")
    return r


def read_info(client):
    r = _ok(client.request(protocol.COMMAND_INFO), "info")
    info = protocol.decode_info(r.payload)
    info.generation = r.generation
    return info


def read_snapshot(client, attempts=5):
    """Every device and source, read until the registry's generation is the
    same before and after (bounded by `attempts`; the last read is returned,
    marked inconsistent without any device records, if it never settles)."""
    snap = None
    info = read_info(client)
    for _ in range(attempts):
        devices = []
        for slot in info.slots:
            r = client.request(protocol.COMMAND_DEVICE, slot)
            if r.status == protocol.STATUS_NOT_FOUND:
                continue  # evicted or forgotten since INFO
            record = protocol.decode_device(_ok(r, "device").payload)
            device = Device(record)
            for index in range(record.source_count):
                r = client.request(protocol.COMMAND_SOURCE, slot, index)
                if r.status == protocol.STATUS_NOT_FOUND:
                    continue
                device.sources.append(protocol.decode_source(_ok(r, "source").payload))
            devices.append(device)
        after = read_info(client)
        snap = Snapshot(after.boot_id, after.generation, devices)
        if (after.boot_id, after.generation) == (info.boot_id, info.generation):
            return snap
        info = after
    return Snapshot(info.boot_id, info.generation, [], consistent=False)
