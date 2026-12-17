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

The tested setup uses the same headless SuperMini form factor as the Dilemma
dongle in the [keyboards repository](https://github.com/rafaelromao/keyboards).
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

### Integration with Rafael's keyboards repository

The [keyboards repository](https://github.com/rafaelromao/keyboards) consumes
this project as the pinned Git submodule
`modules/rafaelromao/universal-dongle`, separate from its ZMK modules.
Inside the keyboards checkout:

```sh
./init.sh
# In the existing build container:
b u
# Equivalent:
b universal-dongle
```

The wrapper initializes the pinned submodule if needed and delegates to
`build.sh`. It keeps the original `build/universal-dongle/` cache and
`build/artifacts/universal-dongle.uf2` output in the keyboards checkout.
No second container engine, duplicated firmware sources, or changes to the
ZMK/QMK toolchains are needed. Existing keyboard build targets are unaffected.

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
and copies the [pairing policy](https://github.com/rafaelromao/universal-dongle/blob/main/firmware/pairing_window.h).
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

For Dilemma in the keyboards repository, `b dilemma` / `b dilemma -c`
provide standalone central-left and peripheral-right builds. Follow the
[Dilemma role-change instructions](https://github.com/rafaelromao/keyboards/blob/main/zmk/keyboards/bastardkb/dilemma/boards/shields/dilemma/README.md)
to flash compatible roles, reset their affected settings and re-pair the
halves. Other split keyboards likewise need standalone central and matching
peripheral firmware. A keyboard already using standalone roles requires no
reflash to use Universal Dongle.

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
| Proprietary service or battery status missing | Only standard HID bridging is in scope |

## Scope and validation

- The maintainer has successfully tested operation with **four ZMK keyboards**
  on physical hardware. Upstream supports up to eight concurrent connections
  and 32 saved bonds; the full capacity and all device combinations have not
  been hardware-validated here.
- Standard keyboard, mouse, media keys, buttons and scrolling are in scope.
  The receiver uses HID-over-GATT with passthrough; it does not proxy the ZMK
  split protocol. Standalone central battery use remains typical BLE central
  power consumption.
- USB CDC-ACM (ZMK Layer HUD), proprietary BLE services, host-to-keyboard
  feature/output reports, battery telemetry, ZMK Studio, lock indicators and
  host OS detection are not guaranteed to be forwarded. Bluetooth Classic
  and boot-protocol keyboard mode are unsupported.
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
