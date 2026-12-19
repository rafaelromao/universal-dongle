"""Static regression guard for the USB host OS observer patch.

The patch may only hook the observer into HID Remapper's main.cc and
CMakeLists.txt, and leave everything else as patches 0001 and 0002 leave it.
Whether the wrap really intercepts the call is proven on the linked image in
CI (the `universal-dongle-debug` artifact), not here.
"""

from pathlib import Path
import re
import unittest

HERE = Path(__file__).resolve().parent
PATCH = HERE / "patches" / "0003-usb-host-os-observer.patch"
OBSERVER = HERE / "usb_host_os.cc"

# Functions whose code the patch may touch (git's hunk context names the last
# function header above a hunk, so the hunk that adds a line to usbd_msg_cb
# reports enable_usb, which precedes it).
HOOKED = {"enable_usb", "target_include_directories", "target_sources", "usbd_msg_cb"}

# Nothing on the latency-sensitive input path, the configuration protocol,
# suspend/resume or enrollment may appear in an added line.
FORBIDDEN = [
    "hogp_notify_cb", "report_q", "handle_received_report", "process_mapping", "send_report",
    "REPORT_ID_CONFIG", "ConfigCommand", "handle_set_report", "handle_get_report", "suspend", "resume",
    "with_pairing", "PairingWindow", "pair_new_device", "bt_conn_set_security", "bt_scan", "k_sleep",
    "bt_hogp", "bt_gatt",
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


class UsbHostOsPatchTest(unittest.TestCase):
    def setUp(self):
        self.files, self.hunks, self.added, self.removed = parse(PATCH.read_text())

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

    def test_added_code_only_calls_the_observer_and_sets_the_link_option(self):
        calls = set()
        for line in self.added:
            if line.startswith("#") or line.startswith("//"):
                continue
            calls.update(re.findall(r"\b([a-z_][a-z0-9_]*)\(", line))
        self.assertEqual(calls, {"usb_host_os_usbd_msg", "zephyr_ld_options"})

    def test_cmake_wraps_the_function_the_observer_wraps(self):
        self.assertIn("zephyr_ld_options(-Wl,--wrap=usbd_get_descriptor)", self.added)
        self.assertIn("src/usb_host_os.cc", self.added)
        source = OBSERVER.read_text()
        self.assertIn("__wrap_usbd_get_descriptor(struct usbd_context* const", source)
        self.assertIn("return __real_usbd_get_descriptor(", source)

    def test_the_wrapper_never_changes_the_answer(self):
        source = OBSERVER.read_text()
        wrapper = source[source.index("struct usbd_desc_node* __wrap_usbd_get_descriptor"):]
        wrapper = wrapper[:wrapper.index("\n}\n")]
        # Its only effect on the stack is calling the real function and
        # returning what that returns.
        self.assertEqual(wrapper.count("return"), 1)
        self.assertTrue(wrapper.rstrip().endswith("return __real_usbd_get_descriptor(uds_ctx, type, idx);"))


if __name__ == "__main__":
    unittest.main()
