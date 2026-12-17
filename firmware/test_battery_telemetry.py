"""Compile and run the battery registry and telemetry protocol tests on the host.

The same source is built twice: with AddressSanitizer/UBSan, and with
ThreadSanitizer for the concurrent update/read test. It compares its protocol
responses with testdata/telemetry-golden.txt, which the host CLI tests decode;
run with UPDATE_GOLDEN=1 to rewrite that file after an intended change.
"""

from pathlib import Path
import os
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
GOLDEN = HERE / "testdata" / "telemetry-golden.txt"
SANITIZERS = {
    "address": ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"],
    "thread": ["-fsanitize=thread"],
}


class BatteryTelemetryTest(unittest.TestCase):
    def build_and_run(self, sanitizer):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "battery-telemetry-test"
            subprocess.run(
                ["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread", "-g",
                 *SANITIZERS[sanitizer], str(HERE / "test_battery_telemetry.cc"), "-o", str(binary)],
                check=True,
            )
            subprocess.run([str(binary), str(GOLDEN)], check=True, env=dict(os.environ))

    def test_with_address_sanitizer(self):
        self.build_and_run("address")

    def test_with_thread_sanitizer(self):
        self.build_and_run("thread")


if __name__ == "__main__":
    unittest.main()
