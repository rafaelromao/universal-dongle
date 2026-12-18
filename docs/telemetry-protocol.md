# USB battery telemetry protocol 1.0

Feature report **102** on the existing configuration HID interface, in an
appended vendor collection (usage page `0xff00`, usage `0x22`). Reports 100
and 101 and the HID Remapper configuration protocol are unchanged. No
telemetry is sent through the keyboard interface. There is no CDC interface.

Each feature report is 64 bytes including its leading report ID. Offsets below
exclude that byte. Integers are unsigned little-endian, strings UTF-8 without
a terminator, unused bytes zero on transmit. Set the feature report and read
it back; retry on a mismatched response command or sequence (another client
may have requested telemetry in between).

| Offset | Request | Response |
|---|---|---|
| 0–1 | `UD` | `UD` |
| 2 | Major version, 1 | Firmware major version |
| 3 | Command | Echoed command |
| 4 | Sequence | Echoed sequence |
| 5 | Device slot, where used | Status |
| 6 | Source index, where used | Generation (`u32`, offsets 6–9) |
| 7–62 | Reserved | Payload at offsets 10–62 |

Status: 0 OK, 1 no request, 2 invalid length or magic, 3 unsupported version,
4 unknown command, 5 no record at that index. Malformed length or magic
does not echo command or sequence. An unsupported major requires a different
client/firmware; a newer minor may add fields to reserved space.

Payload offsets are relative to byte 10:

| Command | Payload |
|---|---|
| 1 INFO | 0 slot capacity, 1 maximum sources/device, 2 `u16` slot occupancy mask, 4 `u32` boot ID, 8 minor version |
| 2 DEVICE | 0 slot, 1 flags (bit 0 connected, bit 1 discovery finished), 2 `u32` opaque device ID, 6 source count, 8 `u32` seconds since last link transition, 12 name length, 13 name (max 32 bytes) |
| 3 SOURCE | 0 slot, 1 source index, 2 source kind, 3 level (0–100 or `0xff` unknown), 4 flags, 5 `u16` Battery Level handle, 7 CPF namespace, 8 `u16` CPF description, 10 `u32` reading age (seconds, `0xffffffff` unknown), 14 label length, 15 characteristic user description (max 32 bytes) |

Source kind: 0 unspecified, 1 central, 2 peripheral/auxiliary, 3 left, 4
right. Source flags: bit 0 known level, bit 1 stale, bit 2 notifying, bit 3
polled. The raw Battery Level handle may change after a keyboard firmware
update. No Bluetooth addresses or keys are sent.

To enumerate, read INFO, then DEVICE for each occupied slot and SOURCE for all
its indexes. Read INFO again. Discard and retry if the boot ID or generation
changed; ages naturally advance as records are read. For monitoring, check
INFO periodically and enumerate again on a generation or boot ID change.
The registry stays in RAM across USB suspend/resume while the receiver
remains powered. A receiver restart clears it.

Firmware supports eight concurrent BLE connections, up to 12 registry
entries including recent disconnects, and four Battery Levels per connected
device. It discovers multiple primary Battery Services and all Battery Levels
up to these bounds. Initial reads are followed by subscriptions where
available; otherwise reads recur about every 15 minutes. No Battery Service
means zero sources. Missing readings are distinct from a reported 0%.

The source labels come from GATT descriptors. In particular, ZMK proxies
split batteries using auxiliary formats and peripheral-slot descriptions.
Some versions use 0% for absent peripherals; that value is indistinguishable
from real 0% on the wire and is shown as reported.
