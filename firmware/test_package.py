"""Exercise the firmware entrypoint with an isolated Git repo and fake in-container compiler."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test_verify_uf2 import block

ROOT = Path(__file__).resolve().parents[1]
# Copied by build.sh next to upstream's main.cc for the build only.
SOURCES = ["pairing_window.h", "battery_telemetry.h", "battery_discovery.h", "battery_gatt.h", "battery_gatt.cc",
           "usb_host_os_classify.h", "usb_host_os_callbacks.h", "usb_host_os.h", "usb_host_os.cc",
           "os_signal.h", "os_signal_gatt.h", "os_signal_gatt.cc",
           "led_forward.h", "led_forward_gatt.h", "led_forward_gatt.cc"]
HUD_SOURCES = ["hud_relay.h", "hud_relay_zephyr.h", "hud_relay_zephyr.cc"]
PATCHES = ["0001-reset-button-pairing.patch", "0002-battery-telemetry.patch",
           "0003-usb-host-os-observer.patch", "0004-os-signal-writer.patch",
           "0005-keyboard-led-forwarding.patch", "0007-consumer-keys.patch"]


class PackageTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.firmware = self.root / "firmware"
        self.firmware.mkdir(parents=True)
        (self.firmware / "patches").mkdir()
        (self.firmware / "optional").mkdir()
        (self.root / "scripts").mkdir()
        shutil.copy2(ROOT / "build.sh", self.root / "build.sh")
        for file in ["verify_uf2.py", *SOURCES, *HUD_SOURCES]:
            shutil.copy2(ROOT / "firmware" / file, self.firmware)
        # Build a tiny upstream fixture. The real script must apply the real Git
        # patches in order and copy our sources before invoking the fake
        # in-container compiler.
        upstream = self.root / "upstream.git"
        upstream.mkdir()
        (upstream / "firmware-bluetooth/src").mkdir(parents=True)
        source = upstream / "firmware-bluetooth/src/main.cc"
        source.write_text("stock\n")
        self.git(upstream, "init", "-q")
        self.git(upstream, "add", ".")
        self.git(upstream, "-c", "user.name=Fixture", "-c", "user.email=fixture@example.invalid",
                 "commit", "-qm", "fixture")
        sha = self.git(upstream, "rev-parse", "HEAD").strip()
        # Each patch only applies on top of the ones before it.
        for patch, text in zip(PATCHES, ["patched\n", "patched\ntelemetry\n", "patched\ntelemetry\nobserver\n",
                                         "patched\ntelemetry\nobserver\nsignal\n",
                                         "patched\ntelemetry\nobserver\nsignal\nleds\n",
                                         "patched\ntelemetry\nobserver\nsignal\nleds\nkeys\n"]):
            source.write_text(text)
            self.git(upstream, "add", ".")
            diff = self.git(upstream, "diff", "--binary", "--cached")
            (self.firmware / "patches" / patch).write_text(diff)
            self.git(upstream, "-c", "user.name=Fixture", "-c", "user.email=fixture@example.invalid",
                     "commit", "-qm", patch)
        source.write_text(source.read_text() + "hud relay\n")
        self.git(upstream, "add", ".")
        (self.firmware / "optional/hud-relay.patch").write_text(self.git(upstream, "diff", "--cached"))
        self.git(upstream, "reset", "-q", "--hard", sha)
        (self.firmware / "upstream.env").write_text(
            f"UPSTREAM_REPO={self.root / 'upstream'}\n"
            f"UPSTREAM_COMMIT={sha}\n"
            "UPSTREAM_ASSET=remapper_nice_nano.uf2\n"
        )
        self.data = block()
        self.fixture = self.root / "fixture.uf2"
        self.fixture.write_bytes(self.data)
        # Stub only the expensive SDK compilation. A regression that tries
        # Docker or Podman from inside the container must fail the test.
        helper = self.root / "scripts/universal-dongle-build.sh"
        helper.write_text(
            '#!/bin/bash\nset -euo pipefail\n'
            'cd "$1"\n'
            'sed "/^hud relay$/d" src/main.cc | '
            'diff -u <(printf "patched\\ntelemetry\\nobserver\\nsignal\\nleds\\nkeys\\n") -\n'
            + "".join(f'test -f src/{file}\n' for file in SOURCES) +
            'if [[ "${EXPECT_HUD_RELAY:-}" == 1 ]]; then\n'
            '  grep -qx "hud relay" src/main.cc\n'
            + "".join(f'test -f src/{file}\n' for file in HUD_SOURCES) +
            'else\n'
            '  ! grep -qx "hud relay" src/main.cc\n'
            + "".join(f'test ! -e src/{file}\n' for file in HUD_SOURCES) +
            'fi\n'
            'mkdir -p artifacts\n'
            'cp "$UF2_FIXTURE" artifacts/remapper_nice_nano.uf2\n'
        )
        helper.chmod(0o755)
        bin_dir = self.root / "bin"
        bin_dir.mkdir()
        for name in ("docker", "podman"):
            engine = bin_dir / name
            engine.write_text('#!/bin/bash\necho "Nested container runtime called" >&2\nexit 99\n')
            engine.chmod(0o755)
        self.env = dict(os.environ, PATH=f"{bin_dir}:{os.environ['PATH']}",
                        UF2_FIXTURE=str(self.fixture))
        self.artifact = self.root / "build/artifacts/universal-dongle.uf2"
        self.source = self.root / "build/universal-dongle/source"

    @staticmethod
    def git(cwd, *args):
        return subprocess.run(
            ["git", "-C", str(cwd), *args], capture_output=True,
            check=True, text=True,
        ).stdout

    def run_target(self, *args, env=None):
        return subprocess.run(
            ["bash", str(self.root / "build.sh"), *args],
            cwd=self.root, env=self.env if env is None else env, capture_output=True, text=True,
        )

    def assert_clean_source(self):
        self.assertEqual(self.git(self.source, "status", "--porcelain", "--untracked-files=no"), "")
        for file in [*SOURCES, *HUD_SOURCES]:
            self.assertFalse((self.source / "firmware-bluetooth/src" / file).exists(), file)

    def test_build_entrypoint_publishes_patched_image_and_reuses_cache(self):
        for args in [(), ("-p", "-v"), ("--source",)]:
            result = self.run_target(*args)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(self.artifact.read_bytes(), self.data)
            self.assert_clean_source()

    def test_hud_variant_publishes_separately_and_reuses_normal_cache(self):
        result = self.run_target("--hud-relay", env=dict(self.env, EXPECT_HUD_RELAY="1"))
        self.assertEqual(result.returncode, 0, result.stderr)
        experimental = self.artifact.with_name("universal-dongle-hud-relay.uf2")
        self.assertEqual(experimental.read_bytes(), self.data)
        self.assertFalse(self.artifact.exists())
        self.assert_clean_source()
        for patch in [*(self.firmware / "patches" / p for p in PATCHES),
                      self.firmware / "optional/hud-relay.patch"]:
            self.git(self.source, "apply", str(patch))
        for file in [*SOURCES, *HUD_SOURCES]:
            shutil.copy2(self.firmware / file, self.source / "firmware-bluetooth/src" / file)
        result = self.run_target()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.artifact.read_bytes(), self.data)
        self.assertEqual(experimental.read_bytes(), self.data)
        self.assert_clean_source()

    def test_external_cache_and_artifact_paths(self):
        cache = self.root / "consumer build" / "universal-dongle"
        output = self.root / "consumer build" / "artifacts"
        env = dict(self.env, UNIVERSAL_DONGLE_BUILD_DIR=str(cache),
                   UNIVERSAL_DONGLE_ARTIFACT_DIR=str(output))
        result = self.run_target(env=env)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((output / "universal-dongle.uf2").read_bytes(), self.data)
        self.assertTrue((cache / "source/.git").exists())
        self.assertFalse(self.artifact.exists())
        self.assertFalse(self.source.exists())

    def test_bad_build_cannot_replace_good_firmware(self):
        self.assertEqual(self.run_target().returncode, 0)
        self.fixture.write_bytes(b"corrupt")
        result = self.run_target()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Invalid firmware", result.stderr)
        self.assertEqual(self.artifact.read_bytes(), self.data)
        self.assertEqual(list(self.artifact.parent.iterdir()), [self.artifact])
        self.assert_clean_source()

    def test_recovers_an_interrupted_build(self):
        self.assertEqual(self.run_target().returncode, 0)
        # Left behind with every patch applied, or only the first one.
        for count in (len(PATCHES), 2, 1):
            for patch in PATCHES[:count]:
                self.git(self.source, "apply", str(self.firmware / "patches" / patch))
            for file in SOURCES:
                shutil.copy2(self.firmware / file, self.source / "firmware-bluetooth/src" / file)
            result = self.run_target()
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assert_clean_source()

    def test_a_patch_that_does_not_apply_reverts_the_ones_before_it(self):
        self.assertEqual(self.run_target().returncode, 0)
        (self.firmware / "patches" / PATCHES[-1]).write_text("not a patch\n")
        result = self.run_target()
        self.assertNotEqual(result.returncode, 0)
        self.assert_clean_source()

    def test_refuses_unrelated_changes_in_the_cache(self):
        self.assertEqual(self.run_target().returncode, 0)
        (self.source / "firmware-bluetooth/src/main.cc").write_text("someone else's edit\n")
        result = self.run_target()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Unexpected changes", result.stderr)

    def test_preserves_unrelated_file_at_copy_destination(self):
        self.assertEqual(self.run_target().returncode, 0)
        path = self.source / "firmware-bluetooth/src/battery_gatt.cc"
        path.write_text("unrelated local work\n")
        result = self.run_target()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Unexpected source file", result.stderr)
        self.assertEqual(path.read_text(), "unrelated local work\n")

    def test_unknown_option_rejected(self):
        self.assertEqual(self.run_target("--invalid").returncode, 2)
        self.assertFalse(self.artifact.exists())


if __name__ == "__main__":
    unittest.main()
