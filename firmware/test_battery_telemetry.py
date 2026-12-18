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


def build_and_run(source, sanitizer, *args):
    with tempfile.TemporaryDirectory() as tmp:
        binary = Path(tmp) / Path(source).stem
        subprocess.run(
            ["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread", "-g",
             *SANITIZERS[sanitizer], str(HERE / source), "-o", str(binary)],
            check=True,
        )
        subprocess.run([str(binary), *args], check=True, env=dict(os.environ))


class BatteryTelemetryTest(unittest.TestCase):
    def test_with_address_sanitizer(self):
        build_and_run("test_battery_telemetry.cc", "address", str(GOLDEN))

    def test_with_thread_sanitizer(self):
        build_and_run("test_battery_telemetry.cc", "thread", str(GOLDEN))


class BatteryDiscoveryTest(unittest.TestCase):
    def test_discovery_sequencer(self):
        build_and_run("test_battery_discovery.cc", "address")


if __name__ == "__main__":
    unittest.main()
