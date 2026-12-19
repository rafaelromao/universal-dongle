# Experimental ZMK Layer HUD relay

This opt-in build is for a **single wireless Rommana** with its own ZMK central
(left half). Keep the standard UF2 for rollback. Do not clear pairings, install a
new bootloader, or flash the Rommana's other half for this experiment.

1. Confirm the Rommana uses the current ZMK Layer HUD firmware: layer and
   position frames on the selected BLE profile and a 2-second heartbeat. Keep
   the matching drawing/config in the desktop HUD.
2. Run `./build.sh --hud-relay`. The result is
   `build/artifacts/universal-dongle-hud-relay.uf2`, separate from the normal
   receiver artifact. The firmware workflow also builds the variant on pull requests
   and manual runs. Apply it using the normal application-only UF2 procedure.
3. Select the existing receiver profile on the Rommana. Leave other
   HUD-capable keyboards off the receiver during the pilot. Ordinary keyboards
   without the Layer HUD GATT service still type.
4. Identify the new serial interface by comparing USB devices before and
   after plugging in the receiver. On Omarchy use the matching
   `/dev/serial/by-id/` path or `/dev/ttyACM*`; on macOS use the matching
   `/dev/cu.usbmodem*` port. Grant the desktop user access to that serial
   device only if needed; don't relax permissions for unrelated HID or tty
   devices. Set `serial.port` to it in the HUD config.
5. Check the signal independently of desktop output with
   `zmk-layer-hud feed --serial PORT --no-ble --no-hid-keys --no-ws --no-sessions --stdout`
   (use harmless test keys). Run the existing HUD with that serial port and
   the matching Rommana drawing. The receiver's typed-text reports and
   per-keyboard statistics are not part of this pilot.

Check layer changes, positions on both halves, combos, restarting the HUD
while paired, and switching the Rommana away from the receiver's profile
and back. Disconnect mid-press and confirm the UI clears held positions.
A silent source expires after 6.5 seconds; input resumes at a layer frame.
If a second eligible HUD source appears, neither source is displayed until
only one remains and a new layer frame arrives. Only supported layer/position
frames cross the interface: no key snapshots, battery protocol changes, or
Bluetooth identity metadata. Roll back with the original receiver UF2 if
ordinary typing or other receiver features regress.

This procedure is a hardware validation checklist, not a claim that USB
enumeration or the BLE relay has already passed on either operating system.
