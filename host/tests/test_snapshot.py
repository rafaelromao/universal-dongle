import unittest

from universal_dongle import protocol
from universal_dongle.snapshot import Client, read_info, read_snapshot
from tests.fakes import FakeDongle, device_payload, golden_dongle, info_payload, response, source_payload


class SnapshotTest(unittest.TestCase):
    def test_reads_every_device_and_source(self):
        snap = read_snapshot(Client(golden_dongle()))
        self.assertEqual(snap.boot_id, 0xA1B2C3D4)
        self.assertEqual([d.record.name for d in snap.devices], ["Example Split", "Example Board", "Mouse"])
        split = snap.devices[0]
        self.assertEqual([s.level for s in split.sources], [85, 62])
        self.assertEqual(snap.devices[2].sources, [])

    def test_rereads_when_the_registry_changes_during_the_read(self):
        state = {"generation": 1}

        def info():
            return response(protocol.COMMAND_INFO, 0, generation=state["generation"], payload=info_payload([0]))

        def device():
            # The keyboard reports a new level while we read it.
            state["generation"] += 1 if state["generation"] < 3 else 0
            return response(protocol.COMMAND_DEVICE, 0, generation=state["generation"],
                            payload=device_payload(0, 7, "Kbd", 1))

        fake = FakeDongle({
            (protocol.COMMAND_INFO, 0, 0): info,
            (protocol.COMMAND_DEVICE, 0, 0): device,
            (protocol.COMMAND_SOURCE, 0, 0): source_payload(0, 0, level=50),
        })
        snap = read_snapshot(Client(fake))
        self.assertEqual(snap.generation, 3)
        self.assertTrue(snap.consistent)
        self.assertEqual(fake.requests.count((protocol.COMMAND_INFO, 0, 0)), 4)

    def test_gives_up_on_a_registry_that_never_settles(self):
        state = {"generation": 1}

        def info():
            state["generation"] += 1
            return response(protocol.COMMAND_INFO, 0, generation=state["generation"], payload=info_payload([]))

        snap = read_snapshot(Client(FakeDongle({(protocol.COMMAND_INFO, 0, 0): info})), attempts=3)
        self.assertFalse(snap.consistent)
        self.assertEqual(snap.devices, [])

    def test_a_device_gone_between_info_and_its_record_is_skipped(self):
        fake = FakeDongle({(protocol.COMMAND_INFO, 0, 0): info_payload([0, 1]),
                           (protocol.COMMAND_DEVICE, 1, 0): device_payload(1, 9, "Still here", 0)})
        snap = read_snapshot(Client(fake))
        self.assertEqual([d.record.name for d in snap.devices], ["Still here"])

    def test_retries_a_response_meant_for_another_program(self):
        fake = golden_dongle()
        fake.mismatch_next = 2
        info = read_info(Client(fake))
        self.assertEqual(info.boot_id, 0xA1B2C3D4)

    def test_gives_up_on_persistent_mismatches(self):
        fake = golden_dongle()
        fake.mismatch_next = 100
        with self.assertRaises(protocol.ProtocolError):
            read_info(Client(fake))

    def test_same_sequence_for_another_slot_is_retried(self):
        records = iter([device_payload(1, 8, "Other", 0), device_payload(0, 7, "Correct", 0)])
        fake = FakeDongle({
            (protocol.COMMAND_INFO, 0, 0): info_payload([0]),
            (protocol.COMMAND_DEVICE, 0, 0): lambda: next(records),
        })
        self.assertEqual(read_snapshot(Client(fake)).devices[0].record.name, "Correct")

    def test_incompatible_firmware(self):
        fake = FakeDongle({(protocol.COMMAND_INFO, 0, 0): response(protocol.COMMAND_INFO, 0, version=2)})
        with self.assertRaises(protocol.IncompatibleFirmware):
            read_snapshot(Client(fake))

    def test_error_status_is_reported(self):
        fake = FakeDongle({(protocol.COMMAND_INFO, 0, 0): response(protocol.COMMAND_INFO, 0,
                                                                   status=protocol.STATUS_UNKNOWN_COMMAND)})
        with self.assertRaises(protocol.ProtocolError):
            read_info(Client(fake))

    def test_sequence_numbers_advance(self):
        fake = golden_dongle()
        client = Client(fake)
        read_info(client)
        read_info(client)
        self.assertEqual(len(fake.requests), 2)


if __name__ == "__main__":
    unittest.main()
