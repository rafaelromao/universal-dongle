import os
from pathlib import Path
import tempfile
import unittest

from universal_dongle import protocol, transport

KEYBOARD = bytes([0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0xC0])
UPSTREAM = bytes([0x06, 0x00, 0xFF, 0x09, 0x20, 0xA1, 0x01, 0x09, 0x20, 0x85, 100, 0x75, 0x08, 0x95, 32,
                  0xB1, 0x02, 0xC0])


class DiscoveryTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.sys = Path(self.tmp.name) / "sys"

    def hidraw(self, name, descriptor, hid_name="HID Remapper Bluetooth"):
        device = self.sys / name / "device"
        device.mkdir(parents=True)
        (device / "report_descriptor").write_bytes(descriptor)
        (device / "uevent").write_text(f"HID_ID=0003:0000CAFE:0000BAF2\nHID_NAME={hid_name}\n")

    def test_finds_configuration_interfaces_by_descriptor(self):
        self.hidraw("hidraw10", UPSTREAM + protocol.TELEMETRY_DESCRIPTOR)
        self.hidraw("hidraw2", KEYBOARD, "Some keyboard")
        self.hidraw("hidraw9", UPSTREAM)
        (self.sys / "hidraw3").mkdir()  # unreadable or vanished: skipped
        found = transport.find_dongles(str(self.sys), "/dev")
        self.assertEqual([(c.path, c.kind) for c in found],
                         [("/dev/hidraw9", "legacy"), ("/dev/hidraw10", "telemetry")])
        self.assertEqual(found[1].name, "HID Remapper Bluetooth")

    def test_no_hidraw_at_all(self):
        self.assertEqual(transport.find_dongles(str(self.sys / "missing")), [])


class IoctlTest(unittest.TestCase):
    def test_request_numbers_match_linux_hidraw_h(self):
        # _IOC(_IOC_WRITE|_IOC_READ, 'H', 0x06/0x07, len) from <linux/hidraw.h>
        self.assertEqual(transport.HIDIOCSFEATURE(64), 0xC0404806)
        self.assertEqual(transport.HIDIOCGFEATURE(64), 0xC0404807)

    def test_permission_error_surfaces_from_open(self):
        with tempfile.NamedTemporaryFile() as f:
            os.chmod(f.name, 0)
            if os.geteuid() == 0:
                self.skipTest("root ignores file permissions")
            with self.assertRaises(PermissionError):
                transport.HidrawTransport(f.name)


if __name__ == "__main__":
    unittest.main()
