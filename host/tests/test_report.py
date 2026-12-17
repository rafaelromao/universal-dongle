import json
from pathlib import Path
import unittest

from universal_dongle import protocol
from universal_dongle.config import Config
from universal_dongle.report import DongleResult, build, render_text
from universal_dongle.snapshot import Client, Device, Snapshot, read_snapshot
from tests.fakes import golden_dongle

GOLDEN_JSON = Path(__file__).resolve().parent / "testdata" / "battery-golden.json"


def golden_result():
    return DongleResult("/dev/hidraw7", snapshot=read_snapshot(Client(golden_dongle())))


def source(kind="unspecified", level=50, label="", handle=0x10, stale=False):
    return protocol.SourceRecord(0, 0, kind, level, level is not None, stale, True, False, handle, 0, 0,
                                 None if level is None else 1, label)


def device(name, sources, device_id=0x11, connected=True):
    record = protocol.DeviceRecord(0, connected, True, device_id, len(sources), 3, name)
    return Device(record, sources)


def result_of(*devices):
    return DongleResult("/dev/hidraw1", snapshot=Snapshot(1, 1, list(devices)))


class JsonTest(unittest.TestCase):
    def test_source_keys_do_not_collide_with_numbered_labels(self):
        d = device("Split", [source(handle=0x12), source(handle=0x13, label="Battery 1"),
                             source(handle=0x14)])
        sources = build([result_of(d)], Config(), now=0)["devices"][0]["sources"]
        self.assertEqual([s["key"] for s in sources], ["battery-2", "battery-1", "battery-3"])

    def test_schema_is_pinned(self):
        out = build([golden_result()], Config(), now=1_800_000_000)
        expected = json.loads(GOLDEN_JSON.read_text())
        self.assertEqual(out, expected)
        self.assertEqual(out["schema_version"], 1)

    def test_states(self):
        out = build([golden_result()], Config(), now=0)
        split, board, mouse = out["devices"]
        self.assertEqual([s["state"] for s in split["sources"]], ["valid", "valid"])
        self.assertEqual(board["state"], "disconnected")
        self.assertEqual(board["sources"][0]["state"], "stale")
        self.assertEqual(mouse["sources"], [])
        unknown = build([result_of(device("K", [source(level=None)]))], Config(), now=0)
        s = unknown["devices"][0]["sources"][0]
        self.assertEqual((s["state"], s["level"], s["age_s"]), ("unknown", None, None))

    def test_source_keys_labels_and_sides(self):
        d = device("Split", [source("central", 80, handle=0x12),
                             source("peripheral", 70, "Peripheral 0", 0x31),
                             source("peripheral", 60, "Peripheral 1", 0x35)])
        lr = device("Sided", [source("left", 10, handle=0x20), source("right", 20, handle=0x24)], 0x22)
        plain = device("Board", [source(handle=0x30)], 0x33)
        twin = device("Twin", [source(handle=0x40), source(handle=0x44, label="Case"), source(handle=0x48)], 0x44)
        out = build([result_of(d, lr, plain, twin)], Config(), now=0)
        keys = [[(s["key"], s["label"], s["side"]) for s in dev["sources"]] for dev in out["devices"]]
        self.assertEqual(keys[0], [("central", "Central", None), ("peripheral-0", "Peripheral 0", None),
                                   ("peripheral-1", "Peripheral 1", None)])
        self.assertEqual(keys[1], [("left", "Left", "left"), ("right", "Right", "right")])
        self.assertEqual(keys[2], [("battery", "Battery", None)])
        self.assertEqual(keys[3], [("battery-1", "Battery 1", None), ("case", "Case", None),
                                   ("battery-2", "Battery 2", None)])

    def test_aliases_and_side_mappings_by_id_or_name(self):
        config = Config.from_dict({"devices": {
            "00000011": {"name": "My Split", "sources": {"central": "Right", "peripheral-0": {"label": "Left"}}},
            "Board": {"name": "Desk board", "sources": {"battery": {"label": "Main", "side": "left"}}},
        }})
        d = device("Example Split", [source("central", 80), source("peripheral", 70, "Peripheral 0", 0x31)])
        b = device("Board", [source()], 0x99)
        out = build([result_of(d, b)], config, now=0)
        split, board = out["devices"]
        self.assertEqual((split["name"], split["reported_name"]), ("My Split", "Example Split"))
        self.assertEqual([(s["label"], s["side"], s["kind"]) for s in split["sources"]],
                         [("Right", "right", "central"), ("Left", "left", "peripheral")])
        self.assertEqual(board["name"], "Desk board")
        self.assertEqual((board["sources"][0]["label"], board["sources"][0]["side"]), ("Main", "left"))

    def test_mapping_survives_a_reconnect(self):
        config = Config.from_dict({"devices": {"00000011": {"sources": {"peripheral-0": "Left"}}}})
        first = device("Split", [source("central", 80, handle=0x12), source("peripheral", 70, "Peripheral 0", 0x31)])
        # After a reconnect the keyboard lists the same sources; the proxied
        # half was not heard from yet.
        again = device("Split", [source("central", 79, handle=0x12),
                                 source("peripheral", None, "Peripheral 0", 0x31)])
        for d in (first, again):
            out = build([result_of(d)], config, now=0)
            self.assertEqual(out["devices"][0]["sources"][1]["label"], "Left")

    def test_unnamed_device(self):
        out = build([result_of(device("", [source()], 0xABCDEF01))], Config(), now=0)
        self.assertEqual(out["devices"][0]["name"], "Unnamed device abcdef01")
        self.assertIsNone(out["devices"][0]["reported_name"])

    def test_dongle_errors_and_several_dongles(self):
        ok = golden_result()
        missing = DongleResult("/dev/hidraw9", status="permission-denied", message="no access")
        out = build([missing, ok], Config(), now=0)
        self.assertEqual(out["status"], "ok")
        self.assertEqual([d["status"] for d in out["dongles"]], ["permission-denied", "ok"])
        self.assertTrue(all(d["dongle"] == 1 for d in out["devices"]))
        out = build([missing], Config(), now=0)
        self.assertEqual((out["status"], out["message"]), ("permission-denied", "no access"))
        out = build([], Config(), now=0)
        self.assertEqual(out["status"], "no-dongle")


class TextTest(unittest.TestCase):
    def test_human_output(self):
        text = render_text(build([golden_result()], Config(), now=0))
        lines = text.splitlines()
        self.assertEqual(lines[0], "Example Split")
        self.assertRegex(lines[1], r"^  Central\s+85%$")
        self.assertRegex(lines[2], r"^  Peripheral 0\s+62%$")
        self.assertEqual(lines[3], "Example Board (disconnected)")
        self.assertRegex(lines[4], r"^  Battery\s+40%  \(stale, 1m 28s old\)$")
        self.assertEqual(lines[5], "Mouse")
        self.assertEqual(lines[6], "  no battery telemetry")

    def test_unknown_and_errors(self):
        text = render_text(build([result_of(device("K", [source(level=None)]))], Config(), now=0))
        self.assertRegex(text.splitlines()[1], r"^  Battery\s+—  \(unknown\)$")
        text = render_text(build([DongleResult("/dev/x", status="permission-denied", message="No access")],
                                 Config(), now=0))
        self.assertEqual(text.strip(), "No access")
        text = render_text(build([result_of()], Config(), now=0))
        self.assertEqual(text.strip(), "No keyboards connected.")


if __name__ == "__main__":
    unittest.main()
