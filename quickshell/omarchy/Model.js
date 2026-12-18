// What the Universal Dongle bar widget shows, worked out from the lines
// `universal-dongle battery --watch --json` prints (schema version 1, see
// docs/battery.md). Kept Qt-free, like Omarchy's own *Model.js files, so it can
// be unit tested under node (quickshell/tests/model.test.mjs).

var SCHEMA_VERSION = 1

var DEFAULTS = {
  lowThreshold: 20,
  criticalThreshold: 10,
  showDisconnected: false,
  compact: false
}

// Nerd Font Material Design glyphs.
var GLYPH_KEYBOARD = 0xF030C        // nf-md-keyboard
var GLYPH_KEYBOARD_OFF = 0xF0310    // nf-md-keyboard_off
var GLYPH_BATTERY_ALERT = 0xF0083   // nf-md-battery_alert
var GLYPH_BATTERY_UNKNOWN = 0xF0091 // nf-md-battery_unknown
// nf-md-battery_10 ... nf-md-battery_90, then nf-md-battery (full)
var GLYPH_BATTERY = [0xF007A, 0xF007B, 0xF007C, 0xF007D, 0xF007E, 0xF007F, 0xF0080, 0xF0081, 0xF0082, 0xF0079]

var MESSAGES = {
  "starting": "Starting the battery monitor…",
  "no-dongle": "No Universal Dongle with battery telemetry found.",
  "permission-denied": "No permission to read the dongle: install its udev rule.",
  "incompatible-firmware": "The dongle's firmware has no compatible battery telemetry.",
  "error": "The dongle could not be read.",
  "cli-missing": "The universal-dongle command was not found: reinstall the plugin.",
  "monitor-failed": "The battery monitor stopped; restarting it.",
  "invalid-output": "The battery monitor printed something unexpected.",
  "unsupported-output": "The universal-dongle command is newer than this plugin: update the plugin."
}

function number(value, fallback, min, max) {
  var n = Number(value)
  if (value === null || value === undefined || value === "" || isNaN(n)) return fallback
  return Math.min(max, Math.max(min, n))
}

function bool(value, fallback) {
  if (value === true || value === "true") return true
  if (value === false || value === "false") return false
  return fallback
}

// Widget settings from shell.json, with defaults; critical never above low.
function settingsFrom(raw) {
  raw = raw || {}
  var low = number(raw.lowThreshold, DEFAULTS.lowThreshold, 0, 100)
  var critical = Math.min(low, number(raw.criticalThreshold, DEFAULTS.criticalThreshold, 0, 100))
  return {
    lowThreshold: low,
    criticalThreshold: critical,
    showDisconnected: bool(raw.showDisconnected, DEFAULTS.showDisconnected),
    compact: bool(raw.compact, DEFAULTS.compact)
  }
}

// One output line: {doc} or {error}.
function parseLine(line) {
  var doc
  try {
    doc = JSON.parse(String(line))
  } catch (e) {
    return { error: "invalid-output" }
  }
  if (!doc || typeof doc !== "object" || typeof doc.schema_version !== "number") return { error: "invalid-output" }
  if (doc.schema_version !== SCHEMA_VERSION) return { error: "unsupported-output" }
  if (typeof doc.status !== "string" || !Array.isArray(doc.devices)) return { error: "invalid-output" }
  var validDevices = doc.devices.every(function (device) {
    return device && typeof device.connected === "boolean" && Array.isArray(device.sources)
      && device.sources.every(function (source) {
        return source && typeof source.state === "string"
          && (source.level === null || (Number.isInteger(source.level) && source.level >= 0 && source.level <= 100))
      })
  })
  if (!validDevices) return { error: "invalid-output" }
  return { doc: doc }
}

// What a monitor exit means: sh reports 127 for a command it cannot find.
function exitStatus(code) {
  return code === 127 || code === 126 ? "cli-missing" : "monitor-failed"
}

// Milliseconds before starting the monitor again after `failures` exits in
// a row: 2 s, doubling, at most a minute.
function restartDelay(failures) {
  if (failures <= 0) return 0
  return Math.min(60000, 2000 * Math.pow(2, failures - 1))
}

function severityOf(level, settings) {
  if (level === null || level === undefined) return "unknown"
  if (level <= settings.criticalThreshold) return "critical"
  if (level <= settings.lowThreshold) return "low"
  return "normal"
}

function batteryGlyph(level) {
  if (level === null || level === undefined) return GLYPH_BATTERY_UNKNOWN
  var i = Math.max(0, Math.min(9, Math.ceil(level / 10) - 1))
  return GLYPH_BATTERY[i]
}

function formatAge(seconds) {
  seconds = Math.max(0, Math.floor(seconds))
  if (seconds < 60) return seconds + "s"
  var minutes = Math.floor(seconds / 60)
  if (minutes < 60) return minutes + "m"
  var hours = Math.floor(minutes / 60)
  if (hours < 24) return hours + "h " + (minutes % 60) + "m"
  return Math.floor(hours / 24) + "d " + (hours % 24) + "h"
}

function rowOf(source, settings, elapsed) {
  var level = typeof source.level === "number" ? source.level : null
  var note = ""
  if (source.state === "stale") {
    note = "stale"
    if (typeof source.age_s === "number") note += " · " + formatAge(source.age_s + elapsed) + " ago"
  } else if (source.state === "unknown" || level === null) {
    note = "unknown"
  }
  return {
    label: String(source.label || "Battery"),
    level: level,
    text: level === null ? "—" : level + "%",
    severity: source.state === "valid" ? severityOf(level, settings) : "unknown",
    glyph: batteryGlyph(level),
    note: note
  }
}

// The widget's view of the latest document. `nowSeconds` ages the readings
// past the document's own time.
function view(doc, settings, nowSeconds) {
  settings = settingsFrom(settings)
  var elapsed = Math.max(0, (nowSeconds || doc.time || 0) - (doc.time || 0))
  if (doc.status !== "ok") return failureView(doc.status, doc.message)

  var devices = []
  var hidden = 0
  var lowest = null
  var lowestWhere = ""
  doc.devices.forEach(function (d) {
    if (!d.connected && !settings.showDisconnected) {
      hidden++
      return
    }
    var rows = (d.sources || []).map(function (s) { return rowOf(s, settings, elapsed) })
    if (d.connected) {
      rows.forEach(function (r, i) {
        var s = d.sources[i]
        if (s.state === "valid" && r.level !== null && (lowest === null || r.level < lowest)) {
          lowest = r.level
          lowestWhere = d.name + (rows.length > 1 ? " · " + r.label : "")
        }
      })
    }
    devices.push({
      name: String(d.name || "Unnamed device"),
      connected: !!d.connected,
      note: !d.connected ? "disconnected" : rows.length ? "" : (d.discovered ? "no battery telemetry" : "reading…"),
      rows: rows
    })
  })

  var severity = severityOf(lowest, settings)
  var alert = severity === "low" || severity === "critical"
  var connected = doc.devices.filter(function (d) { return d.connected }).length
  var tooltip
  if (lowest !== null) tooltip = "Lowest battery: " + lowestWhere + " " + lowest + "%"
  else if (connected) tooltip = "No battery readings yet"
  else tooltip = "No keyboards connected"

  return {
    status: "ok",
    message: "",
    level: lowest,
    severity: severity,
    alert: alert,
    dimmed: lowest === null,
    glyph: settings.compact || severity === "critical" ? (severity === "critical" ? GLYPH_BATTERY_ALERT : batteryGlyph(lowest)) : GLYPH_KEYBOARD,
    barText: settings.compact || lowest === null ? "" : lowest + "%",
    tooltip: tooltip,
    devices: devices,
    hidden: hidden
  }
}

// The view when there is no usable document: a CLI status other than ok, or
// a monitor problem.
function failureView(status, message) {
  return {
    status: status,
    message: message || MESSAGES[status] || MESSAGES["error"],
    level: null,
    severity: "error",
    alert: false,
    dimmed: true,
    glyph: GLYPH_KEYBOARD_OFF,
    barText: "",
    tooltip: "Universal Dongle: " + (message || MESSAGES[status] || MESSAGES["error"]),
    devices: [],
    hidden: 0
  }
}
