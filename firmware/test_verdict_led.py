"""Compile and run the actual C++ status LED flash code on the host."""

from pathlib import Path
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent


class VerdictLedTest(unittest.TestCase):
    def test_patterns_and_player(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "verdict-led-test"
            subprocess.run(
                ["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 str(HERE / "test_verdict_led.cc"), "-o", str(binary)],
                check=True,
            )
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
