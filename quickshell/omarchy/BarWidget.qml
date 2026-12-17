import QtQuick
import Quickshell
import Quickshell.Io
import qs.Commons
import qs.Commons as Commons
import qs.Ui
import "Model.js" as Model

// Universal Dongle battery levels in Omarchy's bar: a keyboard glyph and the
// lowest level among connected keyboards, in the theme's urgent colour when it
// is low. A click opens every keyboard and battery source in a popup.
//
// Data comes from one long-lived `universal-dongle battery --watch --json`,
// which prints a JSON line only when something changes. If it exits it is
// started again with a backoff (Model.restartDelay). Everything it shows is
// worked out in Model.js.
//
// Settings, in this widget's shell.json layout entry: command, lowThreshold
// (20), criticalThreshold (10), showDisconnected (false), compact (false).
// Device aliases and source labels come from the CLI's own config file.
BarWidget {
  id: root
  moduleName: "rafaelromao.universal-dongle"

  // The installer writes the CLI's absolute path here: the shell does not run
  // commands through a login shell, so PATH cannot be counted on.
  readonly property string installedCommand: "__UNIVERSAL_DONGLE_COMMAND__"
  readonly property string command: root.setting("command",
    installedCommand.charAt(0) === "/" ? installedCommand : "universal-dongle")
  readonly property var config: Model.settingsFrom({
    lowThreshold: root.setting("lowThreshold", undefined),
    criticalThreshold: root.setting("criticalThreshold", undefined),
    showDisconnected: root.setting("showDisconnected", undefined),
    compact: root.setting("compact", undefined)
  })

  property var doc: null
  property string failure: "starting"
  property string failureDetail: ""
  property int failures: 0
  property real clock: Date.now() / 1000
  property bool popupOpen: false

  readonly property var model: root.doc
    ? Model.view(root.doc, root.config, root.clock)
    : Model.failureView(root.failure, root.failureDetail)
  readonly property color popupText: Commons.Color.popups.text
  readonly property color dimText: Qt.darker(root.popupText, 1.5)
  readonly property string fontName: root.bar ? root.bar.fontFamily : Style.font.family

  function take(line) {
    const parsed = Model.parseLine(line)
    if (parsed.doc) {
      root.doc = parsed.doc
      root.failure = ""
      root.failureDetail = ""
      root.failures = 0
      root.clock = Date.now() / 1000
    } else {
      root.doc = null
      root.failure = parsed.error
    }
  }

  function monitorExited(code) {
    root.doc = null
    root.failure = Model.exitStatus(code)
    root.failures += 1
    restart.interval = Model.restartDelay(root.failures)
    restart.restart()
  }

  function close() { root.popupOpen = false }
  function closeForPopoutSwitch() { root.popupOpen = false }

  // sh reports a missing command as exit status 127.
  Process {
    id: monitor
    command: ["sh", "-c", "exec \"$0\" battery --watch --json", root.command]
    running: true
    stdout: SplitParser { onRead: line => root.take(line) }
    stderr: SplitParser { onRead: line => { if (line.length) root.failureDetail = line } }
    onExited: (code, status) => root.monitorExited(code)
  }

  Timer {
    id: restart
    repeat: false
    onTriggered: monitor.running = true
  }

  // Ages of stale readings move on while the popup is open.
  Timer {
    interval: 30000
    running: root.popupOpen
    repeat: true
    triggeredOnStart: true
    onTriggered: root.clock = Date.now() / 1000
  }

  readonly property string glyph: String.fromCodePoint(root.model.glyph)

  implicitWidth: content.width + 16
  implicitHeight: button.implicitHeight

  WidgetButton {
    id: button
    anchors.fill: parent
    bar: root.bar
    pressable: true
    labelVisible: false
    text: root.glyph  // not drawn (the row below is); keeps the button from taking itself for empty
    dimmed: root.model.dimmed
    tooltipText: root.popupOpen ? "" : root.model.tooltip
    onPressed: (mouseButton) => root.popupOpen = !root.popupOpen
  }

  Row {
    id: content
    anchors.centerIn: parent
    spacing: 4
    opacity: root.model.dimmed ? 0.5 : 1

    Text {
      anchors.verticalCenter: parent.verticalCenter
      text: root.glyph
      color: root.model.alert ? Commons.Color.urgent : (root.bar ? root.bar.barForeground : Commons.Color.foreground)
      font.family: root.fontName
      font.pixelSize: 14
    }

    Text {
      anchors.verticalCenter: parent.verticalCenter
      visible: root.model.barText.length > 0
      text: root.model.barText
      color: root.model.alert ? Commons.Color.urgent : (root.bar ? root.bar.barForeground : Commons.Color.foreground)
      font.family: root.fontName
      font.pixelSize: 12
      font.bold: root.model.severity === "critical"
    }
  }

  PopupCard {
    id: popup
    anchorItem: root
    bar: root.bar
    owner: root
    open: root.popupOpen
    padding: Style.space(10)
    borderColor: Qt.rgba(root.popupText.r, root.popupText.g, root.popupText.b, 0.45)
    contentWidth: popup.fittedContentWidth(Style.space(260))
    contentHeight: popup.fittedContentHeight(column.implicitHeight, Style.space(520))

    Flickable {
      anchors.fill: parent
      clip: true
      contentHeight: column.implicitHeight
      contentWidth: width
      boundsBehavior: Flickable.StopAtBounds

    Column {
      id: column
      width: parent.width
      spacing: Style.space(6)

      Text {
        textFormat: Text.PlainText
        text: "Universal Dongle"
        color: root.popupText
        font.family: root.fontName
        font.pixelSize: Style.font.subtitle
        font.bold: true
      }

      Text {
        visible: root.model.status !== "ok"
        width: parent.width
        wrapMode: Text.Wrap
        textFormat: Text.PlainText
        text: root.model.message
        color: root.dimText
        font.family: root.fontName
        font.pixelSize: Style.font.bodySmall
      }

      Text {
        visible: root.model.status === "ok" && root.model.devices.length === 0
        textFormat: Text.PlainText
        text: "No keyboards connected"
        color: root.dimText
        font.family: root.fontName
        font.pixelSize: Style.font.bodySmall
      }

      Repeater {
        model: root.model.devices

        delegate: Column {
          id: deviceBlock
          required property var modelData
          width: column.width
          spacing: Style.space(2)
          opacity: modelData.connected ? 1 : 0.6

          PanelSeparator { foreground: root.popupText }

          Item {
            width: parent.width
            implicitHeight: deviceName.implicitHeight

            Text {
              id: deviceName
              anchors.left: parent.left
              anchors.right: deviceNote.left
              anchors.rightMargin: Style.space(8)
              elide: Text.ElideRight
              textFormat: Text.PlainText
              text: deviceBlock.modelData.name
              color: root.popupText
              font.family: root.fontName
              font.pixelSize: Style.font.bodySmall
              font.bold: true
            }

            Text {
              id: deviceNote
              anchors.right: parent.right
              anchors.baseline: deviceName.baseline
              textFormat: Text.PlainText
              text: deviceBlock.modelData.note
              color: root.dimText
              font.family: root.fontName
              font.pixelSize: Style.font.caption
            }
          }

          Repeater {
            model: deviceBlock.modelData.rows

            delegate: Item {
              id: sourceRow
              required property var modelData
              readonly property color tone: modelData.severity === "low" || modelData.severity === "critical"
                ? Commons.Color.urgent : root.popupText
              width: deviceBlock.width
              implicitHeight: Math.max(level.implicitHeight, Style.space(22))

              Text {
                id: icon
                anchors.left: parent.left
                anchors.leftMargin: Style.space(8)
                anchors.verticalCenter: parent.verticalCenter
                text: String.fromCodePoint(sourceRow.modelData.glyph)
                color: sourceRow.tone
                font.family: root.fontName
                font.pixelSize: 14
              }

              Text {
                anchors.left: icon.right
                anchors.leftMargin: Style.space(8)
                anchors.right: note.left
                anchors.rightMargin: Style.space(8)
                anchors.verticalCenter: parent.verticalCenter
                elide: Text.ElideRight
                textFormat: Text.PlainText
                text: sourceRow.modelData.label
                color: root.popupText
                font.family: root.fontName
                font.pixelSize: Style.font.bodySmall
              }

              Text {
                id: note
                anchors.right: level.left
                anchors.rightMargin: Style.space(8)
                anchors.verticalCenter: parent.verticalCenter
                textFormat: Text.PlainText
                text: sourceRow.modelData.note
                color: root.dimText
                font.family: root.fontName
                font.pixelSize: Style.font.caption
              }

              Text {
                id: level
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                textFormat: Text.PlainText
                text: sourceRow.modelData.text
                color: sourceRow.tone
                font.family: root.fontName
                font.pixelSize: Style.font.bodySmall
                font.bold: sourceRow.modelData.severity === "critical"
              }
            }
          }
        }
      }

      Text {
        visible: root.model.hidden > 0
        textFormat: Text.PlainText
        text: root.model.hidden === 1 ? "1 disconnected keyboard hidden" : root.model.hidden + " disconnected keyboards hidden"
        color: root.dimText
        font.family: root.fontName
        font.pixelSize: Style.font.caption
      }
    }
    }
  }
}
