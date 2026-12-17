"""Test doubles: dongles that answer like the firmware, without USB."""

from pathlib import Path
import struct

from universal_dongle import protocol

ROOT = Path(__file__).resolve().parents[2]
GOLDEN = ROOT / "firmware" / "testdata" / "telemetry-golden.txt"


def golden_responses():
    """The firmware's own responses for its golden scenario, by label."""
    responses = {}
    for line in GOLDEN.read_text().splitlines():
        label, hexdata = line.split()
        responses[label] = bytes.fromhex(hexdata)
    return responses


def response(command, sequence, status=protocol.STATUS_OK, generation=1, payload=b"", version=protocol.VERSION):
    data = bytearray(protocol.REPORT_SIZE)
    data[0:2] = protocol.MAGIC
    data[2] = version
    data[3] = command
    data[4] = sequence
    data[5] = status
    struct.pack_into("<I", data, 6, generation)
    data[protocol.HEADER_SIZE:protocol.HEADER_SIZE + len(payload)] = payload
    return bytes(data)


def info_payload(slots, boot_id=0x1234, max_devices=12, max_sources=4):
    mask = sum(1 << s for s in slots)
    return struct.pack("<BBHIB", max_devices, max_sources, mask, boot_id, 0)


def device_payload(slot, device_id, name, sources, connected=True, discovered=True, since=5):
    flags = (protocol.DEVICE_CONNECTED if connected else 0) | (protocol.DEVICE_DISCOVERED if discovered else 0)
    raw = name.encode()
    return struct.pack("<BBIBxIB", slot, flags, device_id, sources, since, len(raw)) + raw


def source_payload(slot, index, kind=0, level=None, flags=None, handle=0x10, namespace=0, description=0,
                   age=0, label=""):
    if flags is None:
        flags = protocol.SOURCE_NOTIFYING | (protocol.SOURCE_VALID if level is not None else 0)
    raw = label.encode()
    lvl = protocol.UNKNOWN_LEVEL if level is None else level
    age = protocol.UNKNOWN_AGE if level is None else age
    return struct.pack("<BBBBBHBHIB", slot, index, kind, lvl, flags, handle, namespace, description, age,
                       len(raw)) + raw


class FakeDongle:
    """Answers feature reports from a table of payloads keyed by request.

    `answers` maps (command, a0, a1) to a payload, or to a full 63-byte
    response, or to a callable returning one of those. Requests not in the
    table get STATUS_NOT_FOUND.
    """

    def __init__(self, answers, generation=1):
        self.answers = answers
        self.generation = generation
        self.requests = []
        self.pending = None
        self.closed = False
        self.fail_with = None
        self.mismatch_next = 0

    def set_feature(self, report_id, data):
        if self.fail_with:
            raise self.fail_with
        assert report_id == protocol.REPORT_ID
        assert len(data) == protocol.REPORT_SIZE
        self.requests.append((data[3], data[5], data[6]))
        self.pending = data

    def get_feature(self, report_id, length):
        if self.fail_with:
            raise self.fail_with
        assert report_id == protocol.REPORT_ID and length == protocol.REPORT_SIZE
        req = self.pending
        command, seq, a0, a1 = req[3], req[4], req[5], req[6]
        if self.mismatch_next:
            # Another program on the interface asked something in between.
            self.mismatch_next -= 1
            return response(command, (seq + 1) & 0xFF, generation=self.generation)
        answer = self.answers.get((command, a0, a1))
        if callable(answer):
            answer = answer()
        if answer is None:
            return response(command, seq, protocol.STATUS_NOT_FOUND, self.generation)
        if len(answer) == protocol.REPORT_SIZE and answer[0:2] == protocol.MAGIC:
            patched = bytearray(answer)
            patched[4] = seq
            return bytes(patched)
        return response(command, seq, payload=answer, generation=self.generation)

    def close(self):
        self.closed = True


def golden_dongle():
    """A fake that replays the firmware's golden responses."""
    g = golden_responses()
    answers = {(protocol.COMMAND_INFO, 0, 0): g["info"]}
    for slot in range(4):
        answers[(protocol.COMMAND_DEVICE, slot, 0)] = g[f"device-{slot}"]
    answers[(protocol.COMMAND_SOURCE, 0, 0)] = g["source-0-0"]
    answers[(protocol.COMMAND_SOURCE, 0, 1)] = g["source-0-1"]
    answers[(protocol.COMMAND_SOURCE, 1, 0)] = g["source-1-0"]
    return FakeDongle(answers)
