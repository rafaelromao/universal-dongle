import assert from "node:assert/strict"
import { execFileSync } from "node:child_process"
import { lstatSync, mkdtempSync, readFileSync, rmSync } from "node:fs"
import { tmpdir } from "node:os"
import { join } from "node:path"
import { test } from "node:test"
import { fileURLToPath } from "node:url"

test("installs an Omarchy bar widget without changing the layout", (t) => {
  const home = mkdtempSync(join(tmpdir(), "universal-dongle-plugin-"))
  t.after(() => rmSync(home, { recursive: true }))
  const installer = fileURLToPath(new URL("../install.sh", import.meta.url))
  execFileSync("bash", [installer], { env: { ...process.env, HOME: home } })

  const omarchy = join(home, ".config", "omarchy")
  const plugin = join(omarchy, "plugins", "rafaelromao.universal-dongle")
  const manifest = JSON.parse(readFileSync(join(plugin, "manifest.json"), "utf8"))
  assert.equal(manifest.schemaVersion, 1)
  assert.equal(manifest.id, "rafaelromao.universal-dongle")
  assert.deepEqual(manifest.kinds, ["bar-widget"])
  for (const file of ["manifest.json", manifest.entryPoints.barWidget, "Model.js", "BatteryMonitors.qml", "qmldir"]) {
    assert.ok(lstatSync(join(plugin, file)).isFile())
  }
  const widget = readFileSync(join(plugin, manifest.entryPoints.barWidget), "utf8")
  assert.match(widget, /host\/bin\/universal-dongle"/)
  assert.doesNotMatch(widget, /#[0-9a-f]{6}\b/i)
  assert.throws(() => lstatSync(join(omarchy, "shell.json")), { code: "ENOENT" })
})
