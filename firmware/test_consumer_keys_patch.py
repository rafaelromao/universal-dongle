"""Which consumer keys the dongle can pass on to the computer.

HID Remapper does not forward a keyboard's reports: it rebuilds them from its
own USB report descriptor, and a key whose usage the descriptor does not
declare is dropped without a word. That is how `C_SLEEP` worked from a keyboard
plugged into the computer and did nothing through the dongle.

This decodes the consumer collection as patch 0007 leaves it, from the patch
itself (its context covers each whole collection), for both of the descriptors
that carry one.
"""

from pathlib import Path
import re
import unittest

PATCH = Path(__file__).resolve().parent / "patches" / "0007-consumer-keys.patch"

CONSUMER, TELEPHONY = 0x0C, 0x0B
CONSUMER_REPORT_ID = 3  # REPORT_ID_CONSUMER in our_descriptor.cc

# Bits 0-7 are what upstream declares. A saved mapping or a host that has
# already seen them must find them where they were.
UPSTREAM = [(CONSUMER, u) for u in (0xB5, 0xB6, 0xB7, 0xCD, 0xE2, 0xE9, 0xEA)] + [(TELEPHONY, 0x2F)]

ADDED = {
    "Power": 0x30, "Reset": 0x31, "Sleep": 0x32, "Sleep Mode": 0x34,
    "Brightness Up": 0x6F, "Brightness Down": 0x70,
    "Play": 0xB0, "Pause": 0xB1, "Record": 0xB2, "Fast Forward": 0xB3, "Rewind": 0xB4,
    "Eject": 0xB8,
    "Email": 0x18A, "Calculator": 0x192, "File Browser": 0x194, "Screen Lock": 0x19E,
    "Search": 0x221, "Home": 0x223, "Back": 0x224, "Forward": 0x225, "Refresh": 0x227,
}


def descriptor_bytes(lines):
    """The bytes written in these C source lines, comments dropped."""
    out = []
    for line in lines:
        code = line.split("//")[0].replace("REPORT_ID_CONSUMER", str(CONSUMER_REPORT_ID))
        out += [int(tok, 0) for tok in re.findall(r"\b(0x[0-9A-Fa-f]+|\d+)\b", code)]
    return bytes(out)


def input_fields(data):
    """Decode one collection: ([(usage_page, usage) per data bit], total input bits)."""
    page = size = count = 0
    usages, bits, position = [], [], 0
    index = 0
    while index < len(data):
        prefix = data[index]
        length = {0: 0, 1: 1, 2: 2, 3: 4}[prefix & 3]
        value = int.from_bytes(data[index + 1:index + 1 + length], "little")
        index += 1 + length
        item = prefix & 0xFC
        if item == 0x04:
            page = value
        elif item == 0x08:
            usages.append((page, value))
        elif item == 0x74:
            size = value
        elif item == 0x94:
            count = value
        elif item == 0x80:  # Input
            if not value & 1:  # data, not constant padding
                assert size == 1, "consumer keys are one bit each"
                assert len(usages) == count, f"{count} fields but {len(usages)} usages"
                bits += usages
            position += size * count
            usages = []
        elif item == 0xA0:  # Collection: its usage is not a field
            usages = []
    return bits, position


def consumer_collections(patch):
    """The consumer collections of the patched file, one per descriptor."""
    new_side = [l[1:] for l in patch.splitlines()
                if (l.startswith(" ") or l.startswith("+")) and not l.startswith("+++")]
    found = []
    for start, line in enumerate(new_side):
        if "Usage (Consumer Control)" not in line:
            continue
        for end in range(start + 1, len(new_side)):
            if re.match(r"\s*0xC0,", new_side[end]):
                # The Usage Page line precedes the usage.
                found.append(descriptor_bytes(new_side[start - 1:end + 1]))
                break
    return found


class ConsumerKeysPatchTest(unittest.TestCase):
    def setUp(self):
        self.patch = PATCH.read_text()
        self.collections = consumer_collections(self.patch)

    def test_patches_both_descriptors_that_have_consumer_keys(self):
        self.assertEqual(len(self.collections), 2)

    def test_declares_every_added_key(self):
        for data in self.collections:
            bits, _ = input_fields(data)
            for name, usage in ADDED.items():
                with self.subTest(key=name):
                    self.assertIn((CONSUMER, usage), bits)

    def test_keeps_the_upstream_keys_where_they_were(self):
        for data in self.collections:
            bits, _ = input_fields(data)
            self.assertEqual(bits[:8], UPSTREAM)

    def test_declares_no_key_twice_and_nothing_unlisted(self):
        for data in self.collections:
            bits, _ = input_fields(data)
            self.assertEqual(len(bits), len(set(bits)))
            self.assertEqual(set(bits), set(UPSTREAM) | {(CONSUMER, u) for u in ADDED.values()})

    def test_report_ends_on_a_byte_boundary(self):
        for data in self.collections:
            _, size = input_fields(data)
            self.assertEqual(size % 8, 0)

    def test_touches_only_the_report_descriptor(self):
        files = {l[6:] for l in self.patch.splitlines() if l.startswith("+++ b/")}
        self.assertEqual(files, {"firmware/src/our_descriptor.cc"})
        removed = [l for l in self.patch.splitlines() if l.startswith("-") and not l.startswith("---")]
        self.assertEqual(removed, [])


if __name__ == "__main__":
    unittest.main()
