pragma Singleton
import QtQuick
import Quickshell.Io
import "Model.js" as Model

QtObject {
  id: root
  property var monitors: new Map()

  function acquire(command) {
    let monitor = monitors.get(command)
    if (!monitor) {
      monitor = monitorComponent.createObject(root, { executable: command })
      monitors.set(command, monitor)
    }
    monitor.users += 1
    return monitor
  }

  function release(monitor) {
    monitor.users -= 1
    if (monitor.users === 0) {
      monitors.delete(monitor.executable)
      monitor.destroy()
    }
  }

  property Component monitorComponent: Component {
    QtObject {
      id: monitor
      required property string executable
      property int users: 0
      property var doc: null
      property string failure: "starting"
      property string failureDetail: ""
      property int failures: 0
      property real receivedAt: Date.now() / 1000

      property Process process: Process {
        // sh reports a missing command as exit status 127.
        command: ["sh", "-c", "exec \"$0\" battery --watch --json", monitor.executable]
        running: true
        stdout: SplitParser {
          onRead: line => {
            const parsed = Model.parseLine(line)
            monitor.doc = parsed.doc || null
            monitor.failure = parsed.error || ""
            if (parsed.doc) {
              monitor.failureDetail = ""
              monitor.failures = 0
              monitor.receivedAt = Date.now() / 1000
            }
          }
        }
        stderr: SplitParser { onRead: line => { if (line.length) monitor.failureDetail = line } }
        onExited: (code, status) => {
          monitor.doc = null
          monitor.failure = Model.exitStatus(code)
          monitor.failures += 1
          restart.interval = Model.restartDelay(monitor.failures)
          restart.restart()
        }
      }

      property Timer restartTimer: Timer {
        id: restart
        onTriggered: monitor.process.running = true
      }
    }
  }
}
