# Universal Dongle

One USB receiver for multiple Bluetooth Low Energy (BLE) keyboards.

**Hardware-tested with four ZMK keyboards on a headless nRF52840 SuperMini.**
No display, battery, extra button, desktop application or browser required for
normal pairing and typing.

[Documentation website](https://rafaelromao.github.io/universal-dongle/) ·
[Download firmware (Actions)](https://github.com/rafaelromao/universal-dongle/actions/workflows/firmware.yml) ·
[Report an issue](https://github.com/rafaelromao/universal-dongle/issues)

## Why a universal dongle?

A native ZMK split dongle is the central controller of a particular keyboard:
it receives split-specific events and typically owns that keyboard's keymap.
Universal Dongle is different. It is a **BLE HID host and USB HID device**,
based on [HID Remapper](https://github.com/jfedor2/hid-remapper) with a small
reset-button pairing patch. Each keyboard remains its own ZMK central,
retaining its keymap, layers, macros, and Bluetooth profiles.

```text
  Keyboard A (ZMK central) ── BLE ──┐
  Keyboard B (ZMK central) ── BLE ──┤
  Keyboard C (ZMK central) ── BLE ──┼── Universal Dongle ── USB HID ── Computer
  Keyboard D (ZMK central) ── BLE ──┘
```

All connected devices can send input; there is no selector switch. Each
keyboard can still connect directly to another computer using a different
Bluetooth profile, or use USB if its own firmware supports it.

| | Universal Dongle | Native ZMK split dongle |
| --- | --- | --- |
| Keyboard-specific keymap on dongle | No | Typically yes |
| One receiver for several independent keyboards | Yes | Not normally |
| Keyboard works independently of receiver | Yes | Depends on topology |
| Host sees | USB HID | USB HID and any enabled ZMK services |
| Keyboard battery use | Normal standalone BLE central | Usually lower on peripherals |
| Firmware on dongle | HID Remapper + pairing patch | ZMK |

## Quick start

1. Use a nice!nano v2-compatible nRF52840 SuperMini with its original UF2
   bootloader. Obtain the patched **universal-dongle.uf2** from the latest
   successful [firmware workflow](https://github.com/rafaelromao/universal-dongle/actions/workflows/firmware.yml)
   (open a successful run, then download the `universal-dongle` artifact),
   or [build it yourself](#build-from-source).
2. If the MCU was used as a native ZMK dongle, first flash the matching
   nice!nano ZMK settings-reset image, let it run, and keep the original
   firmware for rollback. This intentionally clears existing bonds.
3. Double-press the physical reset button quickly. Copy
   `universal-dongle.uf2` to the mounted UF2 volume. Do not flash a
   bootloader, SoftDevice or full-chip image.
4. On the keyboard's standalone ZMK central, choose an unused Bluetooth host
   profile (`&bt BT_SEL n`). If it has an outdated bond, clear **only that
   selected profile** with `&bt BT_CLR`. Select BLE output if needed.
5. Press the dongle's reset button **once**. The firmware reboots and allows
   one new BLE HID device to pair within 60 seconds. Keep unrelated unpaired
   devices out of enrollment range.
6. Type to confirm; repeat steps 4–5 for each additional keyboard.

After enrollment, leave the dongle plugged in. Known bonds reconnect when the
keyboard is awake and its dongle profile is selected. The computer does not
need its own Bluetooth radio or BLE pairing for these keyboards.

## Hardware and compatibility

| Component | Requirement |
| --- | --- |
| MCU | nRF52840 SuperMini, compatible with nice!nano v2 |
| Bootloader | Existing nice!nano-compatible UF2 bootloader |
| Connection | USB (typically USB-C) to a host supporting standard USB HID |
| Inputs | Host-facing BLE HID keyboard, mouse or consumer control |
| Controls | Built-in reset button; optional onboard status LED |
| Extra components | None required |

Not every board branded “SuperMini” has the same bootloader or flash layout:
verify nice!nano compatibility before flashing. The build validates an
application-only UF2 starting at address `0x26000` and excludes the settings
and bootloader regions. It does not replace the bootloader.

A split ZMK keyboard needs its normal standalone central and matching split
peripherals. Only the central is paired with Universal Dongle; the halves
continue communicating with their own central. A pure ZMK split peripheral
cannot pair directly as a host-facing BLE keyboard.

## Reset button and enrollment

| Action | Result |
| --- | --- |
| Connect USB power normally | Reconnect known bonded devices only, even with no saved bonds |
| Press reset once | Reboot, reconnect known devices, and open a 60-second enrollment window |
| Pair one new device | Close enrollment automatically; preserve existing bonds |
| No new pairing within 60 seconds | Close enrollment; keep reconnecting existing bonds |
| Press reset twice quickly (bootloader interval, typically ~500 ms) | Enter UF2 bootloader |

An SMP exchange explicitly authorized before expiry may finish afterward.
Other new pairing requests are denied until another window is opened.
A failed attempt releases its candidate after disconnection, permitting
another attempt while the window is open. Existing bonded reconnects do not
consume enrollment. A full bond table does not silently evict old bonds.
No reset gesture erases bonds.

The physical reset temporarily disconnects all active devices while the MCU
reboots. The firmware reads and clears the nRF52840 reset-reason register
using Zephyr's hardware-info API. Normal USB power-on does not authorize
unknown devices; double reset remains handled by the original bootloader.
Bootloaders that clear the reset reason before launching the firmware may
prevent single-reset enrollment. Use the optional WebHID control in that case.

The upstream status LED, if present, is steady during enrollment and otherwise
blinks according to connections. A visible LED is not required.

### Optional web configurator

The original [HID Remapper WebHID configurator](https://www.remapper.org/config/)
is an advanced tool, not a requirement for everyday use. It can explicitly
**Pair new device** (the same bounded window), or **Forget all devices**
(remove every receiver bond and close enrollment). Open a fresh window to
re-enroll. Linux may require hidraw permissions for WebHID; normal USB typing
does not. Do not clear all bonds just to add another keyboard.

## Build from source

For keyboard battery levels, see the [optional Linux CLI and Omarchy
plugin](docs/battery.md) and the [USB telemetry protocol](docs/telemetry-protocol.md).

### Standalone Linux build

Clone this repository. On Debian/Ubuntu, install the common build prerequisites:

```sh
sudo apt-get update
sudo apt-get install git ca-certificates wget python3 python3-pip python3-dev \
  python3-setuptools python3-wheel cmake ninja-build gperf ccache \
  device-tree-compiler xz-utils file make gcc g++
git clone https://github.com/rafaelromao/universal-dongle.git
cd universal-dongle
./build.sh
```

Use Linux x86-64 or AArch64 with Python 3.10+ available for bootstrapping and
network access on the first build. Alternatively, if Podman or Docker is
installed, run `./init.sh` from the checkout. It builds a dedicated Linux
container on first use and invokes the same `./build.sh` within it. On macOS,
use the container route. Docker may produce root-owned build cache files.

Output: **`build/artifacts/universal-dongle.uf2`**. The first build may take
several minutes and consume several gigabytes; SDK projects and tools are
cached. Subsequent builds reuse them while always rebuilding the application
pristine. `-p`, `-v` and `--source` are accepted for build-script compatibility.

### Build internals

| Dependency | Pin |
| --- | --- |
| HID Remapper | `r2026-11-26` / `ccc5e06ff14c9414b3eea2c32b799a0e25717dd3` |
| nRF Connect SDK (NCS) | `v3.4.2` |
| Zephyr SDK (ARM) | `1.0.1` |
| Isolated Python | `3.12.12` |
| uv / CMake / west | `0.9.26` / `3.28.3` / `1.5.0` |

The build fetches the pinned upstream source, applies the
[reset-button patch](https://github.com/rafaelromao/universal-dongle/blob/main/firmware/patches/0001-reset-button-pairing.patch),
then the battery-telemetry patch, the [host OS observer, signal and flash code](#host-os-observer-and-signal-experimental)
patches and the [keyboard LED forwarding](#keyboard-leds-experimental) patch in order
(`firmware/patches/`), and copies the
[pairing policy](https://github.com/rafaelromao/universal-dongle/blob/main/firmware/pairing_window.h)
and the other firmware sources next to upstream's `main.cc`.
It compiles the upstream `nice_nano` target using an isolated toolchain,
validates UF2 blocks and application flash addresses, then restores the
upstream checkout. The last good artifact is only replaced after validation.
Builds are source-revision pinned, not guaranteed byte-identical.

- Source and NCS/build cache: `build/universal-dongle/source`
- Isolated toolchain: `build/universal-dongle/toolchain`
- For embedding, set `UNIVERSAL_DONGLE_BUILD_DIR` and
  `UNIVERSAL_DONGLE_ARTIFACT_DIR` to the consumer's cache and output directories.

Use the patched image; stock upstream firmware does not provide this reset
pairing policy. The stock WebHID interface remains compatible.

## Switching from a native dongle

If a keyboard currently uses a native ZMK split dongle, build and flash its
standalone central and matching peripheral roles according to the keyboard's
own firmware documentation. Reset only the affected settings and re-pair the
split peripherals with their central. A keyboard already using standalone roles
requires no reflash to use Universal Dongle.

To roll back, reflash your original native central-dongle and matching
peripheral images and reset/re-pair the affected roles as documented for that
keyboard. Do not reset unrelated keyboards or Bluetooth profiles.

## Troubleshooting

| Symptom | What to check |
| --- | --- |
| Keyboard is not discovered | Use a host-facing BLE central, correct advertised profile, and fresh single-reset enrollment window |
| Previously paired keyboard will not reconnect | Wake it and select its dongle profile; clear a stale selected profile only if re-enrollment is necessary |
| Reset opens the UF2 volume instead of pairing | Press once, not twice; let the firmware reboot |
| USB power-on does not pair a new keyboard | Expected: press reset once to explicitly enroll |
| No new pairing after a minute | Expected: open a new window with reset |
| Single reset does not open enrollment | Check bootloader reset-reason behavior; use optional WebHID pairing |
| Build finds an incomplete checkout or moved cache | Remove the indicated corrupted cache directory and rerun; preserve the good output UF2 |
| Battery status missing | Check that the keyboard exposes standard BLE Battery Levels; see the battery guide above |

## Host OS observer and signal (experimental)

The dongle sits between the keyboards and one computer, so it is the only
place that can tell which operating system that computer runs. A keyboard
cannot: over Bluetooth it only sees the dongle, which looks the same whichever
computer is plugged in. So the firmware does three things:

1. **Observes** the USB host: it watches how the host reads the dongle's
   string descriptors while it enumerates the dongle, and logs a guess. The
   rule is the USB one of the `zmk-os-detection` ZMK module (whose signatures
   follow [cormoran/zmk-feature-os-detection](https://github.com/cormoran/zmk-feature-os-detection)):
   macOS reads a string with a 2-byte probe and then re-reads it at the
   advertised length; Linux reads straight into a 255-byte buffer. Windows is
   not told apart from Linux. What the host is told never changes. The code is
   in `firmware/usb_host_os.cc`, hooked in by
   `firmware/patches/0003-usb-host-os-observer.patch`; the rule itself is
   `firmware/usb_host_os_classify.h`, which the compiled C++ tests run.
2. **Signals** the verdict to the keyboards, the part added by
   `firmware/patches/0004-os-signal-writer.patch`.
3. **Flashes** the verdict on the dongle's onboard LED, for anyone without a
   serial adapter: [the flash code](#host-os-flash-code), added by
   `firmware/patches/0006-os-verdict-led.patch`.

The observer keeps up to four verdict listeners, so the signal writer and the
flash code each get every change.

### The signal

**What is sent.** One byte, the host OS, written with response to a vendor
GATT characteristic: `0` unknown, `1` macOS, `2` Linux. These are the values
of the keyboard module's `enum zmk_os`; the dongle's own enum is numbered
differently, so one small function (`firmware/os_signal.h`, `wire_value`)
translates, and the compiled C++ tests pin every value both ways.

| | |
| --- | --- |
| Service UUID | `a559f391-f76f-470c-a6de-210f097cec9e` |
| Characteristic UUID | `7a6c1df8-25a8-484a-b459-8fde245f5868` |
| Value | exactly one byte: `0` unknown, `1` macOS, `2` Linux |

This is version 1 of the protocol that the
[`zmk-os-detection`](https://github.com/rafaelromao/zmk-os-detection) module
implements on the keyboard (see "Behind a receiver: the signal" in its README).

**To whom.** To every connected BLE keyboard whose GATT database has that
service. After HID setup, the dongle looks for the service by UUID with its own
GATT requests (not the discovery manager HID setup uses, so it cannot hold up
another keyboard). A keyboard without the service, a mouse, or any other
device is left alone, without a message above debug level.

**When.** On every connect, and whenever the verdict changes, *including to
unknown*; the dongle does not decide for the keyboard what unknown means.

**Refusals.** A keyboard refuses the write with ATT error `0x0E` (Unlikely
Error) until it has put the dongle in one of its profiles. The dongle then
retries up to 5 more times, after 0.5, 1, 2, 4 and 8 s, and then stops
until the verdict changes or the keyboard reconnects. A refusal that cannot
pass (invalid length, value, offset or permission) is not retried; the keyboard
then speaks another version of the protocol. A change of verdict while waiting
writes at once with a fresh set of attempts.

Not yet verified on hardware: that the fingerprint holds on Zephyr's new USB
device stack with real macOS and Linux hosts, what the monitor's switch does on
the bus, and that a keyboard accepts the write. Everything above is read from
source and covered by host-side tests of the rules, not by a keyboard.

### Host OS flash code

A diagnostic, for when you have no USB-serial adapter to read the log below
with: the onboard blue status LED of the nice!nano shows the verdict. It needs
no wiring and has no other use; the keyboards never see it.

| Verdict | The LED |
| --- | --- |
| Linux | 2 flashes |
| macOS | 3 flashes |
| unknown | 1 long flash |

The code is played **once** for each verdict: when the host is first recognised
or changes (the unknown of an unplugged or switching bus included), and once at
power-up (unknown, until a host has enumerated). Exact timings:

```text
dark 800 ms | flash(es) | dark 1000 ms | the usual indication returns
short flash: on 400 ms, then 300 ms dark before the next short flash
long flash:  on 1500 ms
```

so Linux takes 2.9 s, macOS 3.6 s and unknown 3.3 s. A new verdict while a code
is playing replaces it from its dark lead-in.

It cannot be mistaken for what the LED already does: the connection blink is
100 ms on and 100 ms off, once per connected device, repeating about once a
second; an enrollment window is steady on. These flashes are four to fifteen
times longer than a connection blink, never more than three, played once, and
always bracketed by darkness. While a code plays it takes over the LED; when it
is over, the LED shows its usual state again (the connection blink or the
steady light, whichever the dongle is in). A board without a usable status LED
silently shows nothing.

The LED is `led1` in upstream's devicetree overlay, the `blue_led` of the board
(`gpio0` pin 15, active high). The rules and timings are
`firmware/verdict_led_pattern.h`, covered by compiled C++ tests; that the LED
really flashes, and that the observer's verdict is right, are not verified on
hardware.

### The log

What the log contains, as the message text (the format, not a captured
session; Zephyr puts its own timestamp, level, module and function name in
front of each line):

```text
usb bus: Bus reset at 12345 ms (+37 ms since the last bus event)
usb bus: VBUS removed at 15480 ms (+3135 ms since the last bus event)
usb host os: probe=4 full=0 other=4 -> macos
usb host os: bus down -> unknown
host OS macos -> signal 1
host OS macos: flash code of 3 flash(es)
conn 0: OS signal 1 written
conn 1: OS signal 1 refused (ATT error 0x0e)
conn 1: OS signal retried in 500 ms
```

The bus lines show what a monitor's USB switch does when it changes computers:
a bus reset only, or the 5 V supply dropping too. A new host is recognised by
a pause of more than 500 ms between string requests; the guess is made 200 ms
after the last request.

To capture it, read the console UART of the nice!nano with a **3.3 V** USB-serial
adapter: adapter RX to the dongle's `TX0` pad (P0.06, the pin the board's
pinout calls D1), and the grounds joined. The speed is **921600 baud, 8N1**,
set by the pinned upstream's `firmware-bluetooth/boards/nice_nano.overlay`
(the board itself defaults to 115200, but the overlay overrides it). For
example `picocom -b 921600 /dev/ttyUSB0`. Do not connect a 5 V adapter or its
5 V line to the pad.

## Keyboard LEDs (experimental)

Upstream's nRF build received the host's keyboard-LED output report (Num,
Caps, Scroll, Compose, Kana) but threw it away: its output sink,
`queue_out_report`, was an empty `// TODO`. Patch
`firmware/patches/0005-keyboard-led-forwarding.patch` fills it, so the
lock indicators reach the keyboards, and with them anything a keymap derives
from them (for example a vim-mode indicator that a ZMK keymap decodes from
Scroll, Compose and Kana).

- **What is sent.** The LED output report as HID Remapper's engine produces it
  for each keyboard, written to the keyboard's HID Output Report
  characteristic with a write without response. The real host bits go
  through; this is a different channel from the OS signal above and cannot
  collide with it.
- **To whom.** Only to a keyboard whose parsed report descriptor has an output
  report with LED usages (HID usage page `0x08`). A gamepad's rumble report, or
  any other output report, is not forwarded. Feature reports are not forwarded
  at all.
- **When.** Whenever the report changes, and **once on every connect**: the
  engine only reports changes against an all-zero state, so a host with no LED
  lit would never tell a freshly connected keyboard to clear what it showed for
  its previous host. That first write is all zeros; if an LED is lit, the
  engine's report replaces it before it goes out.
- **Busy stack.** One write is in flight per report. A newer report replaces
  one that is still waiting (a burst of changes ends in the final state, never
  a stale one). A write the stack cannot take (`-EBUSY`, no buffer) is tried
  again after 20 ms, up to 50 times, and then dropped until the next change.
- **No acknowledgement.** A write without response is never confirmed by the
  keyboard. A ZMK keyboard ignores an LED write before it has assigned the
  dongle to a profile, so on the very first connection the initial state can
  be lost; the next change of an LED is delivered normally.

The queue rules are `firmware/led_forward.h` (compiled C++ tests in
`firmware/test_led_forward.cc`); the Zephyr side is `firmware/led_forward_gatt.cc`.
The log has one line per write and one per result:

```text
conn 0: LED report 1 (1 byte(s)): forwarding the host's LEDs
conn 0: LED report 1: writing 1 byte(s), first 0x02
conn 0: LED report 1 sent
```

Not verified on hardware: that the keyboards accept the writes and light their
indicators, how macOS and Linux write the LED report on this USB stack, and
what a keymap's LED-driven features do with them. Everything above is read
from source and covered by host-side tests of the rules.

## Consumer keys

The dongle does not forward a keyboard's reports as they are: it rebuilds them
from its own USB report descriptor. A key whose HID usage is not declared there
is dropped, with nothing logged, although the same key works from a keyboard
plugged straight into the computer.

Upstream declares next, previous, stop, play/pause, mute, volume up and down,
and phone mute. `firmware/patches/0007-consumer-keys.patch` adds these consumer
usages (ZMK's names in brackets):

| Group | Keys |
| --- | --- |
| Power | power (`C_POWER`), reset (`C_RESET`), sleep (`C_SLEEP`), sleep mode (`C_SLEEP_MODE`) |
| Display | brightness up and down (`C_BRI_UP`, `C_BRI_DN`) |
| Transport | play, pause, record, fast forward, rewind, eject |
| Launch | email, calculator, file browser, screen lock |
| Browser | search, home, back, forward, refresh |

Any other consumer usage is still dropped; add it to the same patch. The system
control codes (`SYS_SLEEP` and friends) are not consumer keys, and ZMK itself
does not send them, with or without the dongle.

Checked by decoding the descriptor in tests. Not yet tried on hardware.

## Scope and validation

- The maintainer has successfully tested operation with **four ZMK keyboards**
  on physical hardware. Upstream supports up to eight concurrent connections
  and 32 saved bonds; the full capacity and all device combinations have not
  been hardware-validated here.
- Standard keyboard, mouse, media keys, buttons and scrolling are in scope.
  The dongle rebuilds reports from its own descriptor, so a consumer key is
  passed on only if that descriptor declares it: see
  [Consumer keys](#consumer-keys).
  The receiver uses HID-over-GATT with passthrough; it does not proxy the ZMK
  split protocol. Standalone central battery use remains typical BLE central
  power consumption.
- USB CDC-ACM (ZMK Layer HUD), proprietary BLE services, host-to-keyboard
  feature reports and ZMK Studio are not forwarded. Two things are, from
  this firmware on: the host's lock indicators (the
  [keyboard LED output report](#keyboard-leds-experimental), to keyboards
  with LED output reports) and the host OS (the
  [OS signal](#the-signal), to keyboards that have its service). Neither has
  been tested on hardware. Bluetooth Classic and boot-protocol keyboard mode
  are unsupported.
- Explicit enrollment limits accidental bonding but is not proof of physical
  proximity or device identity. Keep unrelated advertising devices away
  during enrollment.
- Run the local packaging, UF2 and compiled C++ pairing-policy tests:

```sh
python3 -m unittest discover -s firmware -v
```

The [firmware workflow](https://github.com/rafaelromao/universal-dongle/actions/workflows/firmware.yml)
also compiles and verifies the real UF2. When testing a new board or firmware
version, check cold boot, single and double reset, enrollment timeout and
one-device limit, preservation of bonds, simultaneous input, reconnects,
overlapping modifiers, disconnect while held, USB suspend/resume, and pointer
input. Four-keyboard operation does not establish results for every one of
these scenarios.

## Credits and license

Universal Dongle is a thin, MIT-licensed integration by Rafael Romão of
[HID Remapper](https://github.com/jfedor2/hid-remapper), by Jacek Fedorynski.
See the [upstream BLE documentation](https://github.com/jfedor2/hid-remapper/blob/r2026-11-26/BLUETOOTH.md)
and the [upstream MIT license](https://github.com/rafaelromao/universal-dongle/blob/main/firmware/LICENSE.hid-remapper).
The local changes are under the repository's
[MIT license](https://github.com/rafaelromao/universal-dongle/blob/main/LICENSE);
SDK dependencies retain their own licenses. This is an independent project,
not an official ZMK or HID Remapper release.
