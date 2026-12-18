import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

from universal_dongle import __version__

HOST = Path(__file__).resolve().parents[1]
RULES = HOST / "udev" / "70-universal-dongle.rules"


class EntryPointsTest(unittest.TestCase):
    def run_ok(self, argv, **kw):
        result = subprocess.run(argv, capture_output=True, text=True, timeout=30, **kw)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout

    def test_launcher_from_checkout_and_through_a_link(self):
        out = self.run_ok([sys.executable, str(HOST / "bin" / "universal-dongle"), "--version"])
        self.assertIn(__version__, out)
        self.assertTrue(os.access(HOST / "bin" / "universal-dongle", os.X_OK))
        with tempfile.TemporaryDirectory() as tmp:
            link = Path(tmp) / "universal-dongle"
            link.symlink_to(HOST / "bin" / "universal-dongle")
            out = self.run_ok([sys.executable, str(link), "battery", "--help"], cwd=tmp)
            self.assertIn("--watch", out)

    def test_python_module(self):
        out = self.run_ok([sys.executable, "-m", "universal_dongle", "--version"], cwd=HOST)
        self.assertIn(__version__, out)

    def test_console_script_target_exists(self):
        text = (HOST / "pyproject.toml").read_text()
        target = re.search(r'^universal-dongle = "([\w.]+):(\w+)"$', text, re.M)
        self.assertIsNotNone(target)
        module, function = target.groups()
        self.assertEqual((module, function), ("universal_dongle.cli", "main"))
        self.assertIn('dependencies = []', text)


class UdevRuleTest(unittest.TestCase):
    def setUp(self):
        self.rules = [line for line in RULES.read_text().splitlines() if line and not line.startswith("#")]

    def test_grants_seat_access_to_the_configuration_interface_only(self):
        text = "\n".join(self.rules)
        self.assertNotIn("MODE", text)
        self.assertNotIn("GROUP", text)
        granting = [r for r in self.rules if "uaccess" in r]
        self.assertEqual(len(granting), 1)
        self.assertIn('ATTRS{bInterfaceNumber}=="01"', granting[0])
        self.assertIn('SUBSYSTEM=="hidraw"', granting[0])
        # Only devices with the dongle's USB IDs reach that rule.
        entry = self.rules[0]
        self.assertIn('ATTRS{idVendor}=="cafe"', entry)
        self.assertIn('ATTRS{idProduct}=="baf2"', entry)
        self.assertIn('GOTO="universal_dongle_interface"', entry)
        self.assertEqual(self.rules[1], 'GOTO="universal_dongle_end"')
        self.assertLess(self.rules.index('LABEL="universal_dongle_interface"'), self.rules.index(granting[0]))
        self.assertEqual(self.rules[-1], 'LABEL="universal_dongle_end"')

    def test_runs_before_uaccess_is_applied(self):
        # 73-seat-late.rules turns the uaccess tag into an ACL.
        self.assertLess(int(RULES.name.split("-")[0]), 73)

    def test_udevadm_accepts_it(self):
        udevadm = shutil.which("udevadm")
        if not udevadm:
            self.skipTest("udevadm not installed")
        result = subprocess.run([udevadm, "verify", "--no-style", str(RULES)], capture_output=True, text=True)
        if "Unknown command" in result.stderr or "unrecognized" in result.stderr:
            self.skipTest("udevadm has no verify command")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
