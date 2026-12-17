"""Static regression guard for the battery telemetry patch.

The patch may only add hooks into HID Remapper's main.cc and CMakeLists.txt.
It must leave the HID input path, the configuration protocol, USB suspend
handling and the pairing policy exactly as the pairing patch leaves them; the
real firmware build (./build.sh, CI) proves it applies and compiles.
"""

from pathlib import Path
import re
import unittest

HERE = Path(__file__).resolve().parent
PATCH = HERE / "patches" / "0002-battery-telemetry.patch"

# Every line the patch removes, each replaced by an equivalent that only
# routes the new report or the extended descriptor.
REMOVED = {
    "if ((dev == hid_dev0) && set_report0_synchronous(id)) {",
    "!CHK(hid_device_register(hid_dev1, config_report_descriptor, config_report_descriptor_length, &ops1))) {",
}

# Functions whose code the patch may touch (git's hunk context names the
# function a hunk starts in).
HOOKED = {
    "target_include_directories", "clear_bonds_work_fn", "disconnected", "hogp_ready_work_fn",
    "set_report_cb", "usb_init", "main",
}

# Nothing on the latency-sensitive input path, the upstream configuration
# protocol, suspend/resume or enrollment may appear in an added line.
FORBIDDEN = [
    "hogp_notify_cb", "report_q", "handle_received_report", "process_mapping", "send_report",
    "REPORT_ID_CONFIG", "REPORT_ID_MONITOR", "CONFIG_VERSION", "ConfigCommand", "handle_set_report1",
    "handle_get_report1", "suspend", "resume", "with_pairing", "PairingWindow", "pair_new_device",
    "bt_conn_set_security", "bt_scan", "k_sleep",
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


class TelemetryPatchTest(unittest.TestCase):
    def setUp(self):
        self.files, self.hunks, self.added, self.removed = parse(PATCH.read_text())

    def test_touches_only_the_application_and_its_build(self):
        self.assertEqual(self.files, {"firmware-bluetooth/src/main.cc", "firmware-bluetooth/CMakeLists.txt"})

    def test_removes_only_the_lines_it_reroutes(self):
        self.assertEqual(set(self.removed), REMOVED)
        self.assertEqual(len(self.removed), len(REMOVED))

    def test_hooks_only_known_functions(self):
        for hunk in self.hunks:
            context = hunk.split("@@")[2].strip()
            if not context:
                continue  # the include block at the top of the file
            name = re.search(r"(\w+)\(", context)
            self.assertIsNotNone(name, hunk)
            self.assertIn(name.group(1), HOOKED, hunk)

    def test_added_code_stays_off_the_input_path_and_config_protocol(self):
        for line in self.added:
            for token in FORBIDDEN:
                self.assertNotIn(token, line, f"{token!r} in added line {line!r}")

    def test_added_code_only_calls_the_battery_hooks(self):
        calls = set()
        for line in self.added:
            if line.startswith("//") or line.startswith("#include"):
                continue
            calls.update(re.findall(r"\b([a-z_][a-z0-9_]*)\(", line))
        # The rerouted lines keep calling what they called before.
        allowed = {"CHK", "hid_device_register", "set_report0_synchronous", "if", "bt_hogp_conn"}
        battery = {c for c in calls if c.startswith("battery_gatt_")}
        self.assertEqual(calls - battery - allowed, set())
        self.assertTrue({"battery_gatt_init", "battery_gatt_start", "battery_gatt_disconnected",
                         "battery_gatt_bonds_cleared", "battery_gatt_is_report", "battery_gatt_set_report",
                         "battery_gatt_get_report", "battery_gatt_config_descriptor"} <= battery)

    def test_telemetry_report_is_routed_only_on_the_configuration_interface(self):
        routed = [line for line in self.added if "battery_gatt_is_report" in line]
        self.assertEqual(len(routed), 2)
        for line in routed:
            self.assertIn("dev == hid_dev1", line)


if __name__ == "__main__":
    unittest.main()
