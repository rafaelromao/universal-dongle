"""Static regression guard for the OS signal writer patch (0004).

The patch may only hook the writer into HID Remapper's main.cc and
CMakeLists.txt, and leave everything else as patches 0001 to 0003 leave it.
That the writer is linked in, and registered for verdict changes, is proven on
the linked image in CI (the `universal-dongle-debug` artifact), not here.
"""

from pathlib import Path
import re
import unittest

HERE = Path(__file__).resolve().parent
PATCH = HERE / "patches" / "0004-os-signal-writer.patch"
GLUE = HERE / "os_signal_gatt.cc"
RULES = HERE / "os_signal.h"

# git's hunk context names the last function header above a hunk.
HOOKED = {"target_include_directories", "disconnected", "hogp_ready_work_fn", "main"}

# Nothing on the latency-sensitive input path, the configuration protocol,
# suspend/resume or enrollment may appear in an added line.
FORBIDDEN = [
    "hogp_notify_cb", "report_q", "handle_received_report", "process_mapping", "send_report",
    "REPORT_ID_CONFIG", "ConfigCommand", "handle_set_report", "handle_get_report", "suspend", "resume",
    "with_pairing", "PairingWindow", "pair_new_device", "bt_conn_set_security", "bt_scan", "k_sleep",
    "bt_gatt", "bt_unpair", "bt_hogp_rep",
]


def parse(text):
    files, hunks, added, removed = set(), [], [], []
    for line in text.splitlines():
        if line.startswith("+++ b/"):
            files.add(line[6:])
        elif line.startswith("@@"):
            hunks.append(line)
        elif line.startswith("+") and not line.startswith("+++"):
            added.append(line[1:].strip())
        elif line.startswith("-") and not line.startswith("---"):
            removed.append(line[1:].strip())
    return files, hunks, added, removed


class OsSignalPatchTest(unittest.TestCase):
    def setUp(self):
        self.text = PATCH.read_text()
        self.files, self.hunks, self.added, self.removed = parse(self.text)

    def test_touches_only_the_application_and_its_build(self):
        self.assertEqual(self.files, {"firmware-bluetooth/src/main.cc", "firmware-bluetooth/CMakeLists.txt"})

    def test_removes_nothing(self):
        self.assertEqual(self.removed, [])

    def test_hooks_only_known_functions(self):
        for hunk in self.hunks:
            context = hunk.split("@@")[2].strip()
            if not context:
                continue  # the include block at the top of a file
            name = re.search(r"(\w+)\(", context)
            self.assertIsNotNone(name, hunk)
            self.assertIn(name.group(1), HOOKED, hunk)

    def test_added_code_stays_off_the_input_path_and_config_protocol(self):
        for line in self.added:
            for token in FORBIDDEN:
                self.assertNotIn(token, line, f"{token!r} in added line {line!r}")

    def test_added_code_only_calls_the_writer(self):
        calls = set()
        for line in self.added:
            if line.startswith("#") or line.startswith("//"):
                continue
            calls.update(re.findall(r"\b([a-z_][a-z0-9_]*)\(", line))
        self.assertEqual(calls, {"os_signal_init", "os_signal_start", "os_signal_disconnected", "bt_hogp_conn"})

    def test_the_writer_is_compiled_and_included(self):
        self.assertIn("src/os_signal_gatt.cc", self.added)
        self.assertIn('#include "os_signal_gatt.h"', self.added)

    def test_the_hooks_sit_where_the_stack_hands_over(self):
        # After HID-over-GATT is ready (next to the battery telemetry's own
        # start), and on disconnection (next to its release).
        start = self.text.index("os_signal_start(bt_hogp_conn(item.hogp))")
        self.assertIn("battery_gatt_start(bt_hogp_conn(item.hogp));", self.text[:start])
        self.assertIn("hogp_ready_work_fn", self.text[:start])
        self.assertIn("battery_gatt_disconnected(conn);\n+    os_signal_disconnected(conn);", self.text)
        self.assertIn("battery_gatt_init();\n+    os_signal_init();", self.text)


class OsSignalSourcesTest(unittest.TestCase):
    def setUp(self):
        self.glue = GLUE.read_text()
        self.rules = RULES.read_text()

    def test_it_follows_the_verdict_through_the_observer(self):
        self.assertIn("usb_host_os_set_callback(on_verdict);", self.glue)
        self.assertIn("apply(usb_host_os_get());", self.glue)
        # Registered before the first read, so no change falls between them.
        self.assertLess(self.glue.index("usb_host_os_set_callback(on_verdict);"),
                        self.glue.index("apply(usb_host_os_get());"))

    def test_only_the_mapped_value_goes_on_the_wire(self):
        self.assertIn("wire_value(os)", self.glue)
        self.assertNotIn("static_cast<uint8_t>(os)", self.glue)
        self.assertNotIn("(uint8_t)os", self.glue)

    def test_the_protocol_uuids_are_the_ones_the_keyboard_exposes(self):
        # The bytes are pinned by test_os_signal.cc; here, that the glue uses them.
        self.assertIn("BT_UUID_INIT_128(OS_SIGNAL_SERVICE_UUID_BYTES)", self.glue)
        self.assertIn("BT_UUID_INIT_128(OS_SIGNAL_CHARACTERISTIC_UUID_BYTES)", self.glue)
        self.assertIn("a559f391-f76f-470c-a6de-210f097cec9e", self.rules)
        self.assertIn("7a6c1df8-25a8-484a-b459-8fde245f5868", self.rules)

    def test_it_writes_with_response_and_never_holds_the_discovery_manager(self):
        self.assertIn("bt_gatt_write(s.conn, &s.write)", self.glue)
        self.assertNotIn("bt_gatt_write_without_response", self.glue)
        self.assertNotIn("bt_gatt_dm", self.glue)
        self.assertNotIn("bt_hogp", self.glue)
        self.assertIn("s.write.length = 1;", self.glue)

    def test_every_attempt_and_result_is_logged(self):
        self.assertIn('LOG_INF("conn %d: OS signal %u: writing to handle', self.glue)
        self.assertIn('LOG_INF("conn %d: OS signal %u written"', self.glue)
        self.assertIn('LOG_INF("conn %d: OS signal %u refused (ATT error 0x%02x)"', self.glue)

    def test_it_never_blocks_on_the_stack(self):
        # The only wait is the mutex that serializes the links.
        self.assertEqual(self.glue.count("K_FOREVER"), 1)
        self.assertNotIn("k_sleep", self.glue)
        self.assertNotIn("k_work_cancel_delayable_sync", self.glue)


if __name__ == "__main__":
    unittest.main()
