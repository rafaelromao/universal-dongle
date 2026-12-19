"""Compile and run the actual C++ HUD relay policy on the host."""

from pathlib import Path
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent


class HudRelayTest(unittest.TestCase):
    def test_relay_policy(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "hud-relay-test"
            subprocess.run(
                ["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                 str(HERE / "test_hud_relay.cc"), "-o", str(binary)],
                check=True,
            )
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
