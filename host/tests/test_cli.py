import io
import json
import os
from pathlib import Path
import signal
import tempfile
import unittest

from universal_dongle import __version__, cli, protocol
from tests.fakes import FakeDongle, device_payload, golden_dongle, info_payload, response, source_payload


class Candidate:
    def __init__(self, path, kind="telemetry", dongle=None, error=None):
        self.path, self.kind, self.dongle, self.error = path, kind, dongle, error
        self.opened = 0

    def open(self):
        self.opened += 1
        if self.error:
            raise self.error
        return self.dongle


def run(argv, candidates=(), config=None):
    out, err = io.StringIO(), io.StringIO()
    env = {}
    if config is not None:
        tmp = tempfile.NamedTemporaryFile("w", suffix=".json", delete=False)
        tmp.write(json.dumps(config))
        tmp.close()
        argv = list(argv) + ["--config", tmp.name]
    code = cli.main(argv, finder=lambda: list(candidates), stdout=out, stderr=err, now=lambda: 1_800_000_000)
    return code, out.getvalue(), err.getvalue()


class OneShotTest(unittest.TestCase):
    def test_json(self):
        code, out, _ = run(["battery", "--json"], [Candidate("/dev/hidraw7", dongle=golden_dongle())])
        self.assertEqual(code, 0)
        doc = json.loads(out)
        golden = json.loads((Path(__file__).parent / "testdata" / "battery-golden.json").read_text())
        self.assertEqual(doc, golden)

    def test_text(self):
        code, out, _ = run(["battery"], [Candidate("/dev/hidraw7", dongle=golden_dongle())])
        self.assertEqual(code, 0)
        self.assertTrue(out.startswith("Example Split\n"))

    def test_transport_is_closed(self):
        fake = golden_dongle()
        run(["battery"], [Candidate("/dev/hidraw7", dongle=fake)])
        self.assertTrue(fake.closed)

    def test_no_dongle(self):
        code, out, _ = run(["battery", "--json"])
        self.assertEqual(code, cli.EXIT_NO_DONGLE)
        self.assertEqual(json.loads(out)["status"], "no-dongle")
        code, out, _ = run(["battery"])
        self.assertIn("No Universal Dongle", out)

    def test_permission_denied_names_the_udev_rule(self):
        c = Candidate("/dev/hidraw7", error=PermissionError(13, "Permission denied"))
        code, out, _ = run(["battery", "--json"], [c])
        self.assertEqual(code, cli.EXIT_PERMISSION)
        doc = json.loads(out)
        self.assertEqual(doc["status"], "permission-denied")
        self.assertIn("/dev/hidraw7", doc["message"])
        self.assertIn("70-universal-dongle.rules", doc["message"])

    def test_firmware_without_telemetry(self):
        code, out, _ = run(["battery", "--json"], [Candidate("/dev/hidraw7", kind="legacy")])
        self.assertEqual(code, cli.EXIT_INCOMPATIBLE)
        self.assertEqual(json.loads(out)["status"], "incompatible-firmware")

    def test_other_protocol_version(self):
        fake = FakeDongle({(protocol.COMMAND_INFO, 0, 0): response(protocol.COMMAND_INFO, 0, version=2)})
        code, out, _ = run(["battery", "--json"], [Candidate("/dev/hidraw7", dongle=fake)])
        self.assertEqual(code, cli.EXIT_INCOMPATIBLE)
        self.assertIn("protocol 2", json.loads(out)["message"])

    def test_dongle_unplugged_mid_read(self):
        fake = golden_dongle()
        fake.fail_with = OSError(19, "No such device")
        code, out, _ = run(["battery", "--json"], [Candidate("/dev/hidraw7", dongle=fake)])
        self.assertEqual(code, cli.EXIT_ERROR)
        self.assertEqual(json.loads(out)["status"], "error")
        self.assertTrue(fake.closed)

    def test_one_good_dongle_of_two_is_ok(self):
        bad = Candidate("/dev/hidraw3", error=PermissionError(13, "Permission denied"))
        code, out, _ = run(["battery"], [bad, Candidate("/dev/hidraw7", dongle=golden_dongle())])
        self.assertEqual(code, 0)
        self.assertIn("warning: /dev/hidraw3", out)

    def test_config_aliases(self):
        config = {"devices": {"Example Split": {"name": "Desk", "sources": {"peripheral-0": "Left"}}}}
        code, out, _ = run(["battery"], [Candidate("/dev/hidraw7", dongle=golden_dongle())], config)
        self.assertEqual(code, 0)
        self.assertTrue(out.startswith("Desk\n"))
        self.assertIn("  Left", out)

    def test_bad_config(self):
        code, _, err = run(["battery"], [], {"devices": []})
        self.assertEqual(code, cli.EXIT_USAGE)
        self.assertIn("config", err)

    def test_version_and_help(self):
        out = io.StringIO()
        with self.assertRaises(SystemExit) as caught:
            cli.main(["--version"], stdout=out)
        self.assertEqual(caught.exception.code, 0)
        with self.assertRaises(SystemExit):
            cli.main(["battery", "--interval", "0"], stdout=out, stderr=io.StringIO())


class Clock:
    """Drives the watch loop: each sleep runs the next scripted step."""

    def __init__(self, steps):
        self.steps = list(steps)
        self.slept = []

    def sleep(self, seconds):
        self.slept.append(seconds)
        if not self.steps:
            raise KeyboardInterrupt
        self.steps.pop(0)()


class WatchTest(unittest.TestCase):
    def watch(self, candidates, steps, args=("--json",)):
        out = io.StringIO()
        clock = Clock(steps)
        code = cli.main(["battery", "--watch", *args], finder=lambda: list(candidates), stdout=out,
                        stderr=io.StringIO(), sleep=clock.sleep, now=lambda: 0)
        return code, [json.loads(line) for line in out.getvalue().splitlines()] if "--json" in args else out.getvalue(), clock

    def test_emits_only_on_change(self):
        state = {"generation": 1, "level": 50}

        def info():
            return response(protocol.COMMAND_INFO, 0, generation=state["generation"], payload=info_payload([0]))

        fake = FakeDongle({
            (protocol.COMMAND_INFO, 0, 0): info,
            (protocol.COMMAND_DEVICE, 0, 0): lambda: device_payload(0, 7, "Kbd", 1),
            (protocol.COMMAND_SOURCE, 0, 0): lambda: source_payload(0, 0, level=state["level"]),
        })

        def change():
            state["generation"] += 1
            state["level"] = 49

        steps = [lambda: None, lambda: None, change, lambda: None]
        code, lines, clock = self.watch([Candidate("/dev/hidraw7", dongle=fake)], steps)
        self.assertEqual(code, 0)
        self.assertEqual([d["devices"][0]["sources"][0]["level"] for d in lines], [50, 49])
        self.assertEqual(clock.slept, [cli.DEFAULT_INTERVAL] * 5)
        # Between changes only INFO is asked.
        self.assertLessEqual(fake.requests.count((protocol.COMMAND_DEVICE, 0, 0)), 4)

    def test_survives_unplug_and_replug(self):
        fake = golden_dongle()
        candidates = [Candidate("/dev/hidraw7", dongle=fake)]

        def unplug():
            fake.fail_with = OSError(19, "No such device")
            candidates.clear()

        def replug():
            fake.fail_with = None
            candidates.append(Candidate("/dev/hidraw8", dongle=fake))

        code, lines, _ = self.watch(candidates, [unplug, lambda: None, replug, lambda: None])
        self.assertEqual(code, 0)
        self.assertEqual([d["status"] for d in lines], ["ok", "no-dongle", "ok"])
        self.assertEqual(lines[2]["dongles"][0]["path"], "/dev/hidraw8")

    def test_restart_of_the_receiver_is_noticed(self):
        state = {"boot": 1}
        fake = FakeDongle({
            (protocol.COMMAND_INFO, 0, 0): lambda: info_payload([0], boot_id=state["boot"]),
            (protocol.COMMAND_DEVICE, 0, 0): device_payload(0, 7, "Kbd", 0),
        })

        def restart():
            state["boot"] = 2  # same generation (1) after the restart

        _, lines, _ = self.watch([Candidate("/dev/hidraw7", dongle=fake)], [restart])
        self.assertEqual([d["dongles"][0]["boot_id"] for d in lines], ["00000001", "00000002"])

    def test_permission_fixed_while_watching(self):
        c = Candidate("/dev/hidraw7", error=PermissionError(13, "Permission denied"))

        def fixed():
            c.error = None
            c.dongle = golden_dongle()

        _, lines, _ = self.watch([c], [fixed])
        self.assertEqual([d["status"] for d in lines], ["permission-denied", "ok"])

    def test_text_mode_and_interval(self):
        _, text, clock = self.watch([Candidate("/dev/hidraw7", dongle=golden_dongle())], [],
                                    args=("--interval", "2"))
        self.assertIn("Example Split", text)
        self.assertEqual(clock.slept, [2.0])

    def test_closed_stdout_ends_quietly(self):
        class Closed(io.StringIO):
            def write(self, s):
                raise BrokenPipeError

        code = cli.main(["battery", "--watch", "--json"], finder=lambda: [Candidate("/dev/x", dongle=golden_dongle())],
                        stdout=Closed(), stderr=io.StringIO(), sleep=lambda s: None, now=lambda: 0)
        self.assertEqual(code, 0)

    def test_sigterm_ends_the_loop(self):
        def terminate():
            os.kill(os.getpid(), signal.SIGTERM)

        code, lines, _ = self.watch([Candidate("/dev/hidraw7", dongle=golden_dongle())], [terminate, lambda: None])
        self.assertEqual(code, 0)
        self.assertEqual(len(lines), 1)


if __name__ == "__main__":
    unittest.main()
