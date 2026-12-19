"""Compile and run the actual C++ OS signal rules on the host."""

from pathlib import Path
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent


class OsSignalTest(unittest.TestCase):
    def test_mapping_retry_and_connection_state_machine(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "os-signal-test"
            subprocess.run(
                ["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 str(HERE / "test_os_signal.cc"), "-o", str(binary)],
                check=True,
            )
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
