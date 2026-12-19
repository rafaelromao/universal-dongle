"""Compile and run the actual C++ LED forwarding queue on the host."""

from pathlib import Path
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent


class LedForwardTest(unittest.TestCase):
    def test_queue_rules(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "led-forward-test"
            subprocess.run(
                ["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 str(HERE / "test_led_forward.cc"), "-o", str(binary)],
                check=True,
            )
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
