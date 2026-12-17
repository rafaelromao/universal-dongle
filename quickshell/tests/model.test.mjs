// node --test quickshell/tests
import { test } from "node:test"
import assert from "node:assert/strict"
import { readFileSync } from "node:fs"
import vm from "node:vm"
import { fileURLToPath } from "node:url"
import path from "node:path"

const here = path.dirname(fileURLToPath(import.meta.url))
const root = path.resolve(here, "../..")

// Load Model.js the way QML does: plain script, functions at top level.
const context = {}
vm.runInNewContext(readFileSync(path.join(root, "quickshell/omarchy/Model.js"), "utf8"), context)
// Objects made in the script's own realm compare by value once copied here.
const plain = (o) => (o === undefined ? o : JSON.parse(JSON.stringify(o)))
const Model = new Proxy(context, {
  get: (target, name) => (typeof target[name] === "function" ? (...args) => plain(target[name](...args)) : target[name]),
})

const golden = JSON.parse(readFileSync(path.join(root, "host/tests/testdata/battery-golden.json"), "utf8"))
const clone = (o) => JSON.parse(JSON.stringify(o))

function doc(devices, extra = {}) {
  return { schema_version: 1, status: "ok", message: null, time: 1000, dongles: [], devices, ...extra }
}

function source(label, level, extra = {}) {
  return { key: label.toLowerCase(), kind: "unspecified", label, side: null, level,
           state: level === null ? "unknown" : "valid", age_s: level === null ? null : 10, ...extra }
}

function device(name, sources, extra = {}) {
  return { id: "00000001", name, connected: true, discovered: true, sources, ...extra }
}

test("the CLI's own golden output: split and standalone keyboards", () => {
  const v = Model.view(golden, {}, golden.time)
  assert.equal(v.status, "ok")
  assert.equal(v.level, 62)
  assert.equal(v.barText, "62%")
  assert.equal(v.glyph, Model.GLYPH_KEYBOARD)
  assert.equal(v.severity, "normal")
  assert.equal(v.alert, false)
  assert.equal(v.tooltip, "Lowest battery: Example Split · Peripheral 0 62%")
  // The disconnected board is hidden by default; the mouse has no telemetry.
  assert.deepEqual(v.devices.map((d) => d.name), ["Example Split", "Mouse"])
  assert.equal(v.hidden, 1)
  assert.deepEqual(v.devices[0].rows.map((r) => [r.label, r.text]), [["Central", "85%"], ["Peripheral 0", "62%"]])
  assert.equal(v.devices[1].note, "no battery telemetry")
})

test("disconnected devices on request, with stale readings aged", () => {
  const v = Model.view(golden, { showDisconnected: true }, golden.time + 3600)
  const board = v.devices.find((d) => d.name === "Example Board")
  assert.equal(board.note, "disconnected")
  assert.equal(board.rows[0].text, "40%")
  assert.equal(board.rows[0].note, "stale · 1h 1m ago")
  assert.equal(board.rows[0].severity, "unknown")
  // A stale reading never counts as the lowest.
  assert.equal(v.level, 62)
})

test("low and critical thresholds, defaults 20 and 10", () => {
  let v = Model.view(doc([device("A", [source("Left", 21), source("Right", 20)])]), {}, 1000)
  assert.equal(v.severity, "low")
  assert.equal(v.alert, true)
  assert.equal(v.devices[0].rows[1].severity, "low")
  v = Model.view(doc([device("A", [source("Left", 10)])]), {}, 1000)
  assert.equal(v.severity, "critical")
  assert.equal(v.glyph, Model.GLYPH_BATTERY_ALERT)
  v = Model.view(doc([device("A", [source("Left", 30)])]), { lowThreshold: 35, criticalThreshold: 50 }, 1000)
  assert.equal(v.severity, "critical")  // critical is capped at low
  v = Model.view(doc([device("A", [source("Left", 30)])]), { lowThreshold: "25" }, 1000)
  assert.equal(v.severity, "normal")
})

test("missing and partial readings", () => {
  const v = Model.view(doc([device("Split", [source("Central", 70), source("Peripheral 0", null)])]), {}, 1000)
  assert.equal(v.level, 70)
  assert.deepEqual(v.devices[0].rows.map((r) => [r.text, r.note]), [["70%", ""], ["—", "unknown"]])
  assert.equal(v.devices[0].rows[1].glyph, Model.GLYPH_BATTERY_UNKNOWN)
  const none = Model.view(doc([device("Split", [source("Central", null)])]), {}, 1000)
  assert.equal(none.level, null)
  assert.equal(none.barText, "")
  assert.equal(none.dimmed, true)
  assert.equal(none.tooltip, "No battery readings yet")
})

test("empty device list", () => {
  const v = Model.view(doc([]), {}, 1000)
  assert.equal(v.status, "ok")
  assert.deepEqual(v.devices, [])
  assert.equal(v.tooltip, "No keyboards connected")
})

test("compact mode shows the battery glyph only", () => {
  const v = Model.view(doc([device("A", [source("Left", 55)])]), { compact: true }, 1000)
  assert.equal(v.barText, "")
  assert.equal(v.glyph, 0xF007F)  // nf-md-battery_60: levels round up to the next tenth
})

test("battery glyph per level", () => {
  assert.equal(Model.batteryGlyph(100), 0xF0079)
  assert.equal(Model.batteryGlyph(91), 0xF0079)
  assert.equal(Model.batteryGlyph(90), 0xF0082)
  assert.equal(Model.batteryGlyph(1), 0xF007A)
  assert.equal(Model.batteryGlyph(0), 0xF007A)
  assert.equal(Model.batteryGlyph(null), Model.GLYPH_BATTERY_UNKNOWN)
})

test("CLI states become messages without devices", () => {
  for (const status of ["no-dongle", "permission-denied", "incompatible-firmware", "error"]) {
    const v = Model.view(doc([], { status, message: `the ${status} message` }), {}, 1000)
    assert.equal(v.status, status)
    assert.equal(v.message, `the ${status} message`)
    assert.equal(v.glyph, Model.GLYPH_KEYBOARD_OFF)
    assert.equal(v.severity, "error")
    assert.equal(v.alert, false)
    assert.deepEqual(v.devices, [])
  }
  assert.equal(Model.view(doc([], { status: "no-dongle", message: null }), {}, 0).message,
               "No Universal Dongle with battery telemetry found.")
})

test("output lines: invalid JSON, other schema versions", () => {
  assert.deepEqual(Model.parseLine("not json"), { error: "invalid-output" })
  assert.deepEqual(Model.parseLine("[]"), { error: "invalid-output" })
  assert.deepEqual(Model.parseLine('{"schema_version": 2, "status": "ok", "devices": []}'), { error: "unsupported-output" })
  assert.deepEqual(Model.parseLine('{"schema_version": 1, "status": "ok"}'), { error: "invalid-output" })
  const parsed = Model.parseLine(JSON.stringify(golden))
  assert.deepEqual(Model.parseLine(JSON.stringify(doc([device("Broken", [null])]))), { error: "invalid-output" })
  assert.equal(parsed.doc.devices.length, 3)
  assert.equal(Model.failureView("invalid-output").message, "The battery monitor printed something unexpected.")
})

test("monitor failures and restart backoff", () => {
  assert.equal(Model.exitStatus(127), "cli-missing")
  assert.equal(Model.exitStatus(1), "monitor-failed")
  assert.equal(Model.exitStatus(-1), "monitor-failed")
  assert.equal(Model.failureView("cli-missing").glyph, Model.GLYPH_KEYBOARD_OFF)
  assert.deepEqual([0, 1, 2, 3, 6, 7, 20].map(Model.restartDelay), [0, 2000, 4000, 8000, 60000, 60000, 60000])
})

test("recovery after a dongle comes back", () => {
  const states = [doc([], { status: "no-dongle" }), clone(golden)].map((d) => Model.view(d, {}, d.time).status)
  assert.deepEqual(states, ["no-dongle", "ok"])
})

test("settings fall back to defaults", () => {
  assert.deepEqual(Model.settingsFrom({}), { lowThreshold: 20, criticalThreshold: 10, showDisconnected: false, compact: false })
  assert.deepEqual(Model.settingsFrom({ lowThreshold: "abc", compact: "true", showDisconnected: 1 }),
                   { lowThreshold: 20, criticalThreshold: 10, showDisconnected: false, compact: true })
  assert.equal(Model.formatAge(59), "59s")
  assert.equal(Model.formatAge(3 * 86400 + 7200), "3d 2h")
})
