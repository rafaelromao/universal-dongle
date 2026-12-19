"""Static regression guard for the keyboard LED forwarding patch (0005).

The patch may only fill HID Remapper's empty `queue_out_report` stub and hook
the forwarder into main.cc and CMakeLists.txt; the feature-report stubs and
everything else stay as patches 0001 to 0004 leave them. That the forwarder is
linked in and that queue_out_report is no longer empty is proven on the linked
image in CI (the `universal-dongle-debug` artifact), not here.
"""

from pathlib import Path
import re
import unittest

HERE = Path(__file__).resolve().parent
PATCH = HERE / "patches" / "0005-keyboard-led-forwarding.patch"
GLUE = HERE / "led_forward_gatt.cc"

# git's hunk context names the last function header above a hunk (the stub's
# hunk reports interval_override_updated, which precedes queue_out_report).
HOOKED = {"target_include_directories", "disconnected", "interval_override_updated", "main"}

# Nothing on the latency-sensitive input path, the configuration protocol,
# suspend/resume or enrollment may appear in an added line.
FORBIDDEN = [
    "hogp_notify_cb", "report_q", "handle_received_report", "process_mapping", "send_report",
    "REPORT_ID_CONFIG", "ConfigCommand", "handle_set_report", "handle_get_report", "suspend", "resume",
    "with_pairing", "PairingWindow", "pair_new_device", "bt_conn_set_security", "bt_scan", "k_sleep",
    "bt_gatt", "bt_unpair", "bt_hogp_rep", "feature",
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


class LedForwardPatchTest(unittest.TestCase):
    def setUp(self):
        self.text = PATCH.read_text()
        self.files, self.hunks, self.added, self.removed = parse(self.text)

    def test_touches_only_the_application_and_its_build(self):
        self.assertEqual(self.files, {"firmware-bluetooth/src/main.cc", "firmware-bluetooth/CMakeLists.txt"})

    def test_removes_only_the_stubs_todo(self):
        self.assertEqual(self.removed, ["// TODO"])
        self.assertIn(
            " void queue_out_report(uint16_t interface, uint8_t report_id, const uint8_t* buffer, uint8_t len) {\n"
            "-    // TODO\n"
            "+    led_forward_queue(interface, report_id, buffer, len);\n"
            " }\n",
            self.text,
        )

    def test_feature_report_stubs_stay_empty(self):
        # Not implemented, and not part of this patch.
        self.assertNotIn("queue_set_feature_report", "\n".join(self.added))
        self.assertNotIn("queue_get_feature_report", "\n".join(self.added))
        for line in self.text.splitlines():
            if line.startswith(("+", "-")):
                self.assertNotIn("feature", line.lower(), line)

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

    def test_added_code_only_calls_the_forwarder(self):
        calls = set()
        for line in self.added:
            if line.startswith("#") or line.startswith("//"):
                continue
            calls.update(re.findall(r"\b([a-z_][a-z0-9_]*)\(", line))
        self.assertEqual(calls, {"led_forward_init", "led_forward_queue", "led_forward_descriptor_parsed",
                                 "led_forward_disconnected"})

    def test_the_forwarder_is_compiled_and_included(self):
        self.assertIn("src/led_forward_gatt.cc", self.added)
        self.assertIn('#include "led_forward_gatt.h"', self.added)

    def test_the_hooks_sit_where_the_stack_hands_over(self):
        # Right after a keyboard's descriptor is parsed, on the same thread
        # and before the engine next runs; and on disconnection.
        self.assertIn(
            "incoming_descriptor.conn_idx << 8, 0);\n+            led_forward_descriptor_parsed(incoming_descriptor.conn_idx);",
            self.text,
        )
        self.assertIn("os_signal_disconnected(conn);\n+    led_forward_disconnected(conn_idx);", self.text)
        self.assertIn("os_signal_init();\n+    led_forward_init(hogps, CONFIG_BT_MAX_CONN);", self.text)


class LedForwardSourceTest(unittest.TestCase):
    def setUp(self):
        self.glue = GLUE.read_text()

    def test_it_writes_output_reports_without_response_and_nothing_else(self):
        self.assertIn("bt_hogp_rep_write_wo_rsp(hogp, rep, w.data, w.len, on_written)", self.glue)
        self.assertIn("BT_HIDS_REPORT_TYPE_OUTPUT", self.glue)
        self.assertNotIn("BT_HIDS_REPORT_TYPE_FEATURE", self.glue)
        self.assertNotIn("bt_hogp_rep_write(", self.glue)
        self.assertNotIn("bt_hogp_rep_read", self.glue)
        self.assertNotIn("bt_gatt_write", self.glue)

    def test_only_reports_with_leds_are_tracked(self):
        body = function_body(self.glue, "void led_forward_descriptor_parsed(")
        self.assertIn("report_has_leds(report.second)", body)
        self.assertIn("queue.accept(", body.replace("led_queue", "queue"))

    def test_the_engine_tables_are_read_under_their_lock_and_released_before_the_queue(self):
        body = function_body(self.glue, "void led_forward_descriptor_parsed(")
        self.assertEqual(body.count("my_mutex_enter(MutexId::THEIR_USAGES)"), 1)
        self.assertEqual(body.count("my_mutex_exit(MutexId::THEIR_USAGES)"), 1)
        self.assertLess(body.index("my_mutex_exit(MutexId::THEIR_USAGES)"), body.index("k_spin_lock"))

    def test_no_bluetooth_call_is_made_under_the_queue_lock(self):
        submit = function_body(self.glue, "void submit(")
        self.assertNotIn("k_spin_lock", submit)
        pump = function_body(self.glue, "void pump_fn(struct k_work*) {")
        # The write is made between the two lock sections, never inside one.
        self.assertLess(pump.index("k_spin_unlock"), pump.index("submit(w)"))

    def test_the_main_thread_never_blocks(self):
        body = function_body(self.glue, "void led_forward_queue(")
        for token in ("k_mutex_lock", "k_sleep", "K_FOREVER", "bt_hogp", "k_work_flush", "k_sem_take"):
            self.assertNotIn(token, body)
        self.assertNotIn("K_FOREVER", self.glue)

    def test_every_attempt_and_result_is_logged(self):
        self.assertIn('LOG_INF("conn %u: LED report %u: writing', self.glue)
        self.assertIn('LOG_INF("conn %d: LED report %u sent"', self.glue)
        self.assertIn('LOG_INF("conn %u: LED report %u: write returned', self.glue)


if __name__ == "__main__":
    unittest.main()
