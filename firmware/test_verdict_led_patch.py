"""Static regression guard for the host OS flash code patch (0006).

The patch may only hook the flash code into the status LED's own work and
main() in HID Remapper's main.cc, and add the new source to CMakeLists.txt.
Both of the status LED's behaviours (the connection blink and the steady
enrollment light) stay exactly as patches 0001 to 0005 leave them whenever the
flash code is not playing. That the flash code is linked in and registered with
the observer is proven on the linked image in CI (the `universal-dongle-debug`
artifact), not here.
"""

from pathlib import Path
import re
import unittest

HERE = Path(__file__).resolve().parent
PATCH = HERE / "patches" / "0006-os-verdict-led.patch"
GLUE = HERE / "verdict_led.cc"
PATTERN = HERE / "verdict_led_pattern.h"

# git's hunk context names the last function header above a hunk.
HOOKED = {"target_include_directories", "target_sources", "led_work_fn", "set_led_mode", "main"}

# Nothing on the input path, the configuration protocol, suspend/resume,
# enrollment or the activity LED may appear in an added line.
FORBIDDEN = [
    "hogp_notify_cb", "report_q", "handle_received_report", "process_mapping", "send_report",
    "REPORT_ID_CONFIG", "ConfigCommand", "handle_set_report", "handle_get_report", "suspend", "resume",
    "with_pairing", "PairingWindow", "pair_new_device", "bt_conn_set_security", "bt_scan", "k_sleep",
    "bt_gatt", "bt_hogp", "bt_unpair", "led0", "activity_led", "set_led_mode(", "atomic_set", "gpio_",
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


def function_body(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}\n", start)]


class VerdictLedPatchTest(unittest.TestCase):
    def setUp(self):
        self.text = PATCH.read_text()
        self.files, self.hunks, self.added, self.removed = parse(self.text)

    def test_touches_only_the_application_and_its_build(self):
        self.assertEqual(self.files, {"firmware-bluetooth/src/main.cc", "firmware-bluetooth/CMakeLists.txt"})

    def test_removes_nothing(self):
        # The status LED's own code, including its connection blink and its
        # steady enrollment light, is only ever added to, never edited.
        self.assertEqual(self.removed, [])

    def test_hooks_only_known_functions(self):
        for hunk in self.hunks:
            context = hunk.split("@@")[2].strip()
            if not context:
                continue  # the include block at the top of a file
            name = re.search(r"(\w+)\(", context)
            self.assertIsNotNone(name, hunk)
            self.assertIn(name.group(1), HOOKED, hunk)

    def test_added_code_stays_off_the_input_path_and_the_leds_own_modes(self):
        for line in self.added:
            for token in FORBIDDEN:
                self.assertNotIn(token, line, f"{token!r} in added line {line!r}")

    def test_added_code_only_calls_the_flash_code_and_reschedules_the_led_work(self):
        calls = set()
        for line in self.added:
            if line.startswith("#") or line.startswith("//"):
                continue
            calls.update(re.findall(r"\b([a-z_][a-z0-9_]*)\(", line))
        self.assertEqual(calls, {"verdict_led_busy", "verdict_led_init", "status_led_restore", "k_work_reschedule"})

    def test_the_flash_code_is_compiled_and_included(self):
        self.assertIn("src/verdict_led.cc", self.added)
        self.assertIn('#include "verdict_led.h"', self.added)

    def test_the_led_work_yields_first_and_only_by_returning(self):
        # The existing work gains one early return and nothing else: when the
        # flash code is not playing, every path through it is as before.
        self.assertIn(
            " static void led_work_fn(struct k_work* work) {\n"
            "+    // The host OS flash code has the LED; it hands it back and reschedules this.\n"
            "+    if (verdict_led_busy()) {\n"
            "+        return;\n"
            "+    }\n"
            "     LedMode my_led_mode = (LedMode) atomic_get(&led_mode);\n",
            self.text,
        )

    def test_the_restore_reschedules_the_led_work_and_nothing_else(self):
        self.assertIn(
            "+static void status_led_restore() {\n"
            "+    k_work_reschedule(&led_work, K_NO_WAIT);\n"
            "+}\n",
            self.text,
        )

    def test_it_is_started_after_the_pins_are_configured(self):
        self.assertIn("led_forward_init(hogps, CONFIG_BT_MAX_CONN);\n+    verdict_led_init(&led1, status_led_restore);",
                      self.text)


class VerdictLedSourceTest(unittest.TestCase):
    def setUp(self):
        self.glue = GLUE.read_text()
        self.pattern = PATTERN.read_text()

    def test_it_follows_the_verdict_through_the_observer(self):
        self.assertIn("usb_host_os_set_callback(on_verdict);", self.glue)
        self.assertIn("on_verdict(usb_host_os_get());", self.glue)
        # Registered before the first read, so no change falls between them.
        self.assertLess(self.glue.index("usb_host_os_set_callback(on_verdict);"),
                        self.glue.index("on_verdict(usb_host_os_get());"))

    def test_without_a_usable_led_nothing_is_registered(self):
        body = function_body(self.glue, "void verdict_led_init(")
        self.assertLess(body.index("device_is_ready(status_led->port)"), body.index("usb_host_os_set_callback"))
        self.assertIn("!status_led", body)
        self.assertNotIn("LOG_", body)  # silently

    def test_the_verdict_callback_never_touches_the_pin_or_blocks(self):
        body = function_body(self.glue, "void on_verdict(")
        self.assertNotIn("gpio_", body)
        self.assertNotIn("k_sleep", body)
        self.assertNotIn("K_FOREVER", body)
        self.assertIn("k_work_reschedule(&step_work, K_NO_WAIT)", body)
        self.assertNotIn("k_sleep", self.glue)
        self.assertNotIn("K_FOREVER", self.glue)
        self.assertNotIn("k_busy_wait", self.glue)

    def test_the_pin_is_only_written_by_the_step_work(self):
        self.assertEqual(self.glue.count("gpio_pin_set_dt("), 1)
        body = function_body(self.glue, "void step_fn(struct k_work*) {")
        self.assertIn("gpio_pin_set_dt(led, step.on ? 1 : 0)", body)

    def test_the_led_is_handed_back_when_the_code_is_over(self):
        body = function_body(self.glue, "void step_fn(struct k_work*) {")
        self.assertIn("atomic_set(&busy, 0);", body)
        self.assertLess(body.index("atomic_set(&busy, 0);"), body.index("restore_led();"))

    def test_the_codes_are_the_documented_ones(self):
        # The exact steps are pinned by test_verdict_led.cc.
        self.assertIn("Linux    2 flashes", self.pattern)
        self.assertIn("macOS    3 flashes", self.pattern)
        self.assertIn("unknown  1 long flash", self.pattern)


if __name__ == "__main__":
    unittest.main()
