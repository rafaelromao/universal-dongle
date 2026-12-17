"""universal-dongle: command-line tools for a Universal Dongle.

    universal-dongle battery [--json] [--watch [--interval SECONDS]] [--config PATH]

One-shot exit codes: 0 when at least one dongle was read, 3 when none was
found, 4 when one was found but cannot be opened (USB permissions), 5 when
its firmware has no compatible telemetry, 1 for other errors, 2 for usage
errors. With --json the document is printed in every case.

--watch keeps running: it checks each dongle's registry generation every
--interval seconds (default 5) with one small feature-report exchange, and
prints a new document (one JSON line with --json) only when something
changed, a dongle came or went, or its state changed. It ends cleanly on
SIGINT, SIGTERM or a closed output.
"""

import argparse
import json
import signal
import sys
import time

from universal_dongle import __version__, protocol
from universal_dongle.config import Config, ConfigError
from universal_dongle.report import DongleResult, build, render_text
from universal_dongle.snapshot import Client, read_info, read_snapshot
from universal_dongle import transport

EXIT_OK = 0
EXIT_ERROR = 1
EXIT_USAGE = 2
EXIT_NO_DONGLE = 3
EXIT_PERMISSION = 4
EXIT_INCOMPATIBLE = 5

DEFAULT_INTERVAL = 5.0
REDISCOVER_TICKS = 12  # look for newly attached dongles about once a minute

EXIT_CODES = {
    "ok": EXIT_OK,
    "no-dongle": EXIT_NO_DONGLE,
    "permission-denied": EXIT_PERMISSION,
    "incompatible-firmware": EXIT_INCOMPATIBLE,
    "error": EXIT_ERROR,
}

UDEV_HINT = ("install the udev rule 70-universal-dongle.rules (see docs/battery.md) "
             "and plug the dongle in again")


class _Stop(Exception):
    pass


def _failure(path, error):
    """The result for a dongle that could not be read."""
    if isinstance(error, PermissionError):
        return DongleResult(path, status="permission-denied",
                            message=f"No permission to open {path}: {UDEV_HINT}.")
    if isinstance(error, protocol.IncompatibleFirmware):
        return DongleResult(path, status="incompatible-firmware",
                            message=f"{path}: {error}; update the dongle firmware or this tool.")
    if isinstance(error, OSError):
        return DongleResult(path, status="error", message=f"{path}: {error.strerror or error}")
    return DongleResult(path, status="error", message=f"{path}: {error}")


def _legacy(path):
    return DongleResult(path, status="incompatible-firmware",
                        message=f"{path}: this dongle's firmware has no battery telemetry; "
                                "flash a Universal Dongle firmware that includes it.")


class Link:
    """An open dongle, read again only when its registry changes."""

    def __init__(self, path, transport_):
        self.path = path
        self.transport = transport_
        self.client = Client(transport_)
        self.key = None
        self.result = None

    def close(self):
        try:
            self.transport.close()
        except OSError:
            pass


class Monitor:
    """Finds dongles, keeps them open and tells what changed."""

    def __init__(self, finder):
        self.finder = finder
        self.links = {}
        self.failures = {}
        self.ticks = 0

    def discover(self):
        seen = set()
        self.failures = {}
        for candidate in self.finder():
            seen.add(candidate.path)
            if candidate.kind != "telemetry":
                self.failures[candidate.path] = _legacy(candidate.path)
                continue
            if candidate.path in self.links:
                continue
            try:
                self.links[candidate.path] = Link(candidate.path, candidate.open())
            except OSError as e:
                self.failures[candidate.path] = _failure(candidate.path, e)
        for path in list(self.links):
            if path not in seen:
                self.links.pop(path).close()

    def refresh(self, force=False):
        """Reads every dongle whose registry changed (all of them when one
        did, so ages are current). Returns the results in path order."""
        changed = force
        for path, link in list(self.links.items()):
            try:
                info = read_info(link.client)
                if (info.boot_id, info.generation) != link.key:
                    changed = True
            except (OSError, protocol.ProtocolError) as e:
                self.links.pop(path).close()
                self.failures[path] = _failure(path, e)
                changed = True
        if changed:
            for path, link in list(self.links.items()):
                try:
                    snap = read_snapshot(link.client)
                    if snap.consistent:
                        link.key = (snap.boot_id, snap.generation)
                        link.result = DongleResult(path, snapshot=snap)
                    else:
                        link.key = None
                        link.result = DongleResult(path, status="error",
                                                   message=f"{path}: battery registry changed during the read; retrying.")
                except (OSError, protocol.ProtocolError) as e:
                    self.links.pop(path).close()
                    self.failures[path] = _failure(path, e)
        return changed

    def tick(self):
        lost = len(self.failures)
        if self.ticks % REDISCOVER_TICKS == 0 or not self.links or self.failures:
            self.discover()
        self.ticks += 1
        before = set(self.links)
        changed = self.refresh(force=self.ticks == 1)
        if set(self.links) != before:
            # A dongle failed while being read: look again at once, it may
            # have been unplugged or re-enumerated.
            self.discover()
            self.refresh(force=True)
            changed = True
        return changed or lost != len(self.failures)

    def results(self):
        merged = {path: link.result for path, link in self.links.items() if link.result}
        merged.update(self.failures)
        return [merged[p] for p in sorted(merged, key=transport._natural)]

    def close(self):
        for link in self.links.values():
            link.close()
        self.links = {}


def _emit(doc, args, stdout):
    if args.json:
        stdout.write(json.dumps(doc, ensure_ascii=False, separators=(",", ":") if args.watch else None,
                                indent=None if args.watch else 2) + "\n")
    else:
        if args.watch:
            stdout.write(time.strftime("— %H:%M:%S —", time.localtime(doc["time"])) + "\n")
        stdout.write(render_text(doc))
    stdout.flush()


def _signature(doc):
    """What a change is: everything but the time of the read."""
    return json.dumps({k: v for k, v in doc.items() if k != "time"}, sort_keys=True)


def battery(args, finder, stdout, sleep, now):
    try:
        config = Config.load(args.config)
    except ConfigError as e:
        raise SystemExit(f"universal-dongle: config: {e}") from None
    if sys.platform != "linux" and finder is transport.find_dongles:
        doc = build([DongleResult("-", status="error", message="Only Linux (hidraw) is supported for now.")],
                    config, now())
        _emit(doc, args, stdout)
        return EXIT_ERROR

    monitor = Monitor(finder)
    if not args.watch:
        try:
            monitor.tick()
            doc = build(monitor.results(), config, now())
        finally:
            monitor.close()
        _emit(doc, args, stdout)
        return EXIT_CODES.get(doc["status"], EXIT_ERROR)

    def stop(signum, frame):
        raise _Stop()

    previous = signal.signal(signal.SIGTERM, stop)
    last = None
    try:
        while True:
            monitor.tick()
            doc = build(monitor.results(), config, now())
            if _signature(doc) != last:
                last = _signature(doc)
                _emit(doc, args, stdout)
            sleep(args.interval)
    except (KeyboardInterrupt, _Stop, BrokenPipeError):
        return EXIT_OK
    finally:
        signal.signal(signal.SIGTERM, previous)
        monitor.close()


def _interval(text):
    value = float(text)
    if not 0.5 <= value <= 3600:
        raise argparse.ArgumentTypeError("must be between 0.5 and 3600 seconds")
    return value


def parser():
    p = argparse.ArgumentParser(prog="universal-dongle", description="Universal Dongle host tools.")
    p.add_argument("--version", action="version", version=f"%(prog)s {__version__}")
    sub = p.add_subparsers(dest="command", required=True)
    b = sub.add_parser("battery", help="battery levels of the keyboards connected to the dongle",
                       description="Battery levels of every keyboard connected to a Universal Dongle.")
    b.add_argument("--json", action="store_true", help="print the JSON document (schema version 1)")
    b.add_argument("--watch", action="store_true", help="keep running and print again on every change")
    b.add_argument("--interval", type=_interval, default=DEFAULT_INTERVAL, metavar="SECONDS",
                   help=f"how often --watch checks for changes (default {DEFAULT_INTERVAL:g})")
    b.add_argument("--config", metavar="PATH",
                   help="aliases and source labels (default ~/.config/universal-dongle/config.json)")
    return p


def main(argv=None, *, finder=transport.find_dongles, stdout=None, stderr=None, sleep=time.sleep, now=time.time):
    stdout = stdout or sys.stdout
    stderr = stderr or sys.stderr
    p = parser()
    try:
        old_out, old_err = sys.stdout, sys.stderr
        sys.stdout, sys.stderr = stdout, stderr
        try:
            args = p.parse_args(argv)
        finally:
            sys.stdout, sys.stderr = old_out, old_err
    except SystemExit:
        raise
    try:
        return battery(args, finder, stdout, sleep, now)
    except SystemExit as e:
        if isinstance(e.code, str):
            stderr.write(e.code + "\n")
            return EXIT_USAGE
        raise
    except BrokenPipeError:
        return EXIT_OK
