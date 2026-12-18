import unittest

from universal_dongle import protocol
from tests.fakes import golden_responses


class GoldenBytesTest(unittest.TestCase):
    """Decodes the bytes the firmware's own tests produce."""

    def setUp(self):
        self.g = golden_responses()

    def test_info(self):
        r = protocol.decode_response(self.g["info"])
        self.assertEqual((r.command, r.status), (protocol.COMMAND_INFO, protocol.STATUS_OK))
        info = protocol.decode_info(r.payload)
        self.assertEqual(info.max_devices, 12)
        self.assertEqual(info.max_sources, 4)
        self.assertEqual(info.slots, [0, 1, 2])
        self.assertEqual(info.boot_id, 0xA1B2C3D4)
        self.assertEqual(info.minor, 0)

    def test_devices(self):
        split = protocol.decode_device(protocol.decode_response(self.g["device-0"]).payload)
        self.assertEqual((split.slot, split.connected, split.discovered), (0, True, True))
        self.assertEqual(split.name, "Example Split")
        self.assertEqual(split.source_count, 2)
        self.assertEqual(split.since_s, 90)
        board = protocol.decode_device(protocol.decode_response(self.g["device-1"]).payload)
        self.assertFalse(board.connected)
        self.assertEqual(board.since_s, 60)
        mouse = protocol.decode_device(protocol.decode_response(self.g["device-2"]).payload)
        self.assertEqual((mouse.name, mouse.source_count), ("Mouse", 0))
        self.assertNotEqual(split.id, board.id)
        missing = protocol.decode_response(self.g["device-3"])
        self.assertEqual(missing.status, protocol.STATUS_NOT_FOUND)

    def test_sources(self):
        main = protocol.decode_source(protocol.decode_response(self.g["source-0-0"]).payload)
        self.assertEqual((main.kind, main.level, main.valid, main.stale), ("central", 85, True, False))
        self.assertTrue(main.notifying)
        self.assertEqual(main.age_s, 80)
        self.assertEqual((main.cpf_namespace, main.cpf_description), (1, 0x0106))
        half = protocol.decode_source(protocol.decode_response(self.g["source-0-1"]).payload)
        self.assertEqual((half.kind, half.level, half.label), ("peripheral", 62, "Peripheral 0"))
        self.assertEqual(half.handle, 0x31)
        old = protocol.decode_source(protocol.decode_response(self.g["source-1-0"]).payload)
        # Disconnected: its last level is kept as stale, and nothing polls it.
        self.assertEqual((old.kind, old.level, old.stale, old.polled), ("unspecified", 40, True, False))
        self.assertEqual(old.age_s, 88)


class EncodingTest(unittest.TestCase):
    def test_request_layout(self):
        r = protocol.encode_request(protocol.COMMAND_SOURCE, 0x1FF, 3, 2)
        self.assertEqual(len(r), protocol.REPORT_SIZE)
        self.assertEqual(r[:7], b"UD\x01\x03\xff\x03\x02")
        self.assertEqual(set(r[7:]), {0})

    def test_rejects_foreign_or_short_reports(self):
        with self.assertRaises(protocol.ProtocolError):
            protocol.decode_response(b"UD" + bytes(10))
        with self.assertRaises(protocol.ProtocolError):
            protocol.decode_response(bytes(protocol.REPORT_SIZE))

    def test_other_major_version_is_incompatible(self):
        data = bytearray(self.golden_info())
        data[2] = 2
        with self.assertRaises(protocol.IncompatibleFirmware) as caught:
            protocol.decode_response(bytes(data))
        self.assertEqual(caught.exception.version, 2)

    def golden_info(self):
        return golden_responses()["info"]

    def test_unknown_level_is_none_never_zero(self):
        from tests.fakes import source_payload
        s = protocol.decode_source(source_payload(0, 0, level=None))
        self.assertIsNone(s.level)
        self.assertIsNone(s.age_s)
        self.assertFalse(s.valid)

    def test_truncated_utf8_is_decoded_safely(self):
        from tests.fakes import device_payload
        payload = bytearray(device_payload(0, 1, "abc", 0))
        payload[13:16] = b"a\xc3\x28"
        d = protocol.decode_device(bytes(payload))
        self.assertTrue(d.name.startswith("a"))


class DescriptorTest(unittest.TestCase):
    def test_recognizes_telemetry_and_legacy_firmware(self):
        upstream = bytes([0x06, 0x00, 0xFF, 0x09, 0x20, 0xA1, 0x01, 0x09, 0x20, 0x85, 100, 0x75, 0x08,
                          0x95, 32, 0xB1, 0x02, 0xC0])
        self.assertEqual(protocol.descriptor_kind(upstream + protocol.TELEMETRY_DESCRIPTOR), "telemetry")
        self.assertEqual(protocol.descriptor_kind(upstream), "legacy")
        self.assertIsNone(protocol.descriptor_kind(bytes([0x05, 0x01, 0x09, 0x06])))


if __name__ == "__main__":
    unittest.main()
