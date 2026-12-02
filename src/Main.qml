import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import Tinyview

ApplicationWindow {
    id: win

    width: 1200
    height: 700
    minimumWidth: 300
    minimumHeight: 280
    visible: true
    title: "Tinyview"
    color: theme.window

    // The font Tinyview carries (Theme::installFont), even where Roboto would
    // otherwise take over the controls.
    font.family: "Liberation Sans"
    Material.theme: Material.Dark
    Material.accent: theme.accent
    Material.roundedScale: theme.radius

    // The Save shortcut is Command-S on a Mac.
    readonly property bool mac: Qt.platform.os === "osx" || Qt.platform.os === "macos"
    property bool helpVisible: false
    property bool tableVisible: false
    property bool autoVisible: false
    property bool quitAsked: false
    property bool quitting: false
    readonly property bool saving: backend.autoSave.active
    onSavingChanged: if (!saving) quitAsked = false
    // The auto save panel stands beside the rest, or where there is no room
    // for both, in front of it.
    readonly property bool autoCovers: autoVisible && width < 900
    readonly property int mainWidth: autoVisible && !autoCovers ? width - autoPanel.width - 8 : width
    // One side panel at a time.
    onTableVisibleChanged: if (tableVisible) autoVisible = false
    onAutoVisibleChanged: {
        if (autoVisible) {
            tableVisible = false
            autoPanel.open()
        } else {
            rest()
        }
    }
    readonly property bool roomy: height >= 520
    // Short windows, such as a quarter of the screen, give the plot what room
    // there is: names move beside their boxes, and the power axis settings and
    // readings give way. Pointing still explains everything that is left.
    readonly property bool compact: height < 460 || slim
    // Narrow windows, such as a third column, also stack the title bar and
    // show only the readings people look for first.
    readonly property bool slim: width < 580
    // Key names on the buttons, where there is room for them, and short names
    // where there is not.
    readonly property bool hints: width >= 1040
    readonly property bool brief: width < 700

    function rest() {
        sink.forceActiveFocus()
    }
    function setRange() {
        if (backend.applyRange(startInput.number, startInput.unit, stopInput.number, stopInput.unit)) {
            startInput.edited = false
            stopInput.edited = false
            rest()
        }
    }

    function leave() {
        if (win.saving)
            win.quitAsked = true
        else
            Qt.quit()
    }
    // Closing the window asks first too, while files are being saved.
    onClosing: function (close) {
        if (win.saving && !win.quitting) {
            close.accepted = false
            win.quitAsked = true
        }
    }

    Shortcut { sequence: "F"; enabled: !win.quitAsked; context: Qt.ApplicationShortcut; onActivated: win.autoVisible = !win.autoVisible }
    Shortcut { sequence: "Space"; context: Qt.ApplicationShortcut; onActivated: backend.toggleHold() }
    Shortcut { sequence: "S"; context: Qt.ApplicationShortcut; onActivated: startInput.edit() }
    Shortcut { sequence: "E"; context: Qt.ApplicationShortcut; onActivated: stopInput.edit() }
    Shortcut { sequences: [StandardKey.Save]; context: Qt.ApplicationShortcut; onActivated: backend.saveCsv() }
    Shortcut { sequence: "R"; context: Qt.ApplicationShortcut; onActivated: rbwChoice.openList() }
    Shortcut { sequence: "A"; context: Qt.ApplicationShortcut; onActivated: backend.fitAxis() }
    Shortcut { sequence: "T"; context: Qt.ApplicationShortcut; onActivated: win.tableVisible = !win.tableVisible }
    Shortcut { sequence: "D"; context: Qt.ApplicationShortcut; onActivated: guide.enabled = !guide.enabled }
    Shortcut { sequences: ["?", "Shift+?"]; context: Qt.ApplicationShortcut; onActivated: win.helpVisible = !win.helpVisible }
    Shortcut { sequence: "Q"; context: Qt.ApplicationShortcut; onActivated: win.leave() }
    Shortcut { sequence: "Escape"; enabled: win.quitAsked; context: Qt.ApplicationShortcut; onActivated: win.quitAsked = false }
    Shortcut { sequence: "Escape"; enabled: win.helpVisible && !win.quitAsked; context: Qt.ApplicationShortcut; onActivated: win.helpVisible = false }

    Item {
        id: root
        property string def: "window"
        anchors.fill: parent
        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft
        LayoutMirroring.childrenInherit: true

        // Holds the keyboard when nothing is being typed, so the one-key
        // shortcuts work.
        Item {
            id: sink
            focus: true
        }
        TapHandler { onTapped: win.rest() }

        Item {
            id: header
            property string def: "header"
            readonly property int firstRow: win.slim ? 40 : win.compact ? 44 : 52
            width: parent.width
            height: win.slim ? firstRow + 42 : firstRow

            Text {
                id: deviceName
                property string def: "device"
                x: 16
                y: Math.round((header.firstRow - height) / 2)
                text: "tinySA Ultra"
                color: theme.ink
                font.pixelSize: 18
                font.weight: Font.DemiBold
            }
            Row {
                id: status
                property string def: "status"
                anchors.left: deviceName.right
                anchors.leftMargin: 18
                y: Math.round((header.firstRow - height) / 2)
                spacing: 8

                Rectangle {
                    property string def: "status"
                    width: 10
                    height: 10
                    radius: 5
                    anchors.verticalCenter: parent.verticalCenter
                    color: !backend.connected ? theme.error : backend.sweeping && !backend.held ? theme.good : theme.caution
                }
                Text {
                    objectName: "statusText"
                    property string def: "status"
                    text: backend.status
                    color: theme.ink
                    font.pixelSize: 15
                }
            }
            Rectangle {
                id: progressTrack
                property string def: "progress"
                readonly property bool fits: status.x + status.width + 14 + width + 12 <= (win.slim ? header.width : buttons.x)
                visible: backend.showProgress && fits
                anchors.left: status.right
                anchors.leftMargin: 14
                y: Math.round((header.firstRow - height) / 2)
                width: 90
                height: 14
                color: "transparent"

                Rectangle {
                    anchors.verticalCenter: parent.verticalCenter
                    width: parent.width
                    height: 4
                    color: theme.hairline
                }
                Rectangle {
                    anchors.verticalCenter: parent.verticalCenter
                    width: parent.width * backend.progress
                    height: 4
                    color: theme.trace
                }
            }

            // Where it has no room of its own, the progress runs along the
            // bottom of the title bar instead.
            Item {
                property string def: "progress"
                visible: backend.showProgress && !progressTrack.fits
                y: header.height - height
                width: parent.width
                height: 6

                Rectangle {
                    anchors.bottom: parent.bottom
                    width: parent.width * backend.progress
                    height: 3
                    color: theme.trace
                }
            }

            Row {
                id: buttons
                objectName: "buttons"
                anchors.right: parent.right
                anchors.rightMargin: 12
                y: win.slim ? header.firstRow : Math.round((header.height - height) / 2)
                spacing: win.width < 360 ? 4 : 8

                ViewButton {
                    objectName: "autoSaveButton"
                    def: "auto.button"
                    tight: win.width < 360
                    text: win.saving ? (win.brief ? qsTr("Stop") : qsTr("Stop saving")) : win.brief ? qsTr("Auto") : qsTr("Auto save")
                    keyHint: win.hints && !win.saving ? "F" : ""
                    primary: win.saving
                    onClicked: win.saving ? backend.stopAutoSave() : win.autoVisible = !win.autoVisible
                }
                ViewButton {
                    objectName: "definitionsButton"
                    def: "hint"
                    text: guide.enabled ? qsTr("Definitions on") : qsTr("Definitions off")
                    keyHint: win.hints ? "D" : ""
                    visible: win.width >= 900
                    onClicked: guide.enabled = !guide.enabled
                }
                ViewButton {
                    objectName: "tableButton"
                    tight: win.width < 360
                    def: "table.button"
                    text: qsTr("Table")
                    keyHint: win.hints ? "T" : ""
                    onClicked: win.tableVisible = !win.tableVisible
                }
                ViewButton {
                    objectName: "saveButton"
                    def: "save"
                    tight: win.width < 360
                    text: win.brief ? qsTr("Save") : qsTr("Save CSV")
                    keyHint: win.hints ? (win.mac ? "⌘ S" : "Ctrl S") : ""
                    enabled: backend.canSave
                    onClicked: backend.saveCsv()
                }
                ViewButton {
                    objectName: "pauseButton"
                    def: "pause"
                    tight: win.width < 360
                    enabled: !win.saving
                    text: backend.held ? qsTr("Resume") : qsTr("Pause")
                    keyHint: win.hints ? qsTr("Space") : ""
                    onClicked: backend.toggleHold()
                }
                ViewButton {
                    objectName: "helpButton"
                    tight: win.width < 360
                    def: "help.button"
                    text: "?"
                    onClicked: win.helpVisible = true
                }
            }
        }
        Rectangle {
            property string def: "header"
            y: header.height - 1
            width: parent.width
            height: 1
            color: theme.hairline
        }

        Item {
            id: settings
            property string def: "settings"
            visible: !win.autoCovers
            y: header.height
            width: win.mainWidth
            height: fields.height + (win.compact ? 12 : 20)

            Flow {
                id: fields
                x: 16
                y: win.compact ? 6 : 10
                width: parent.width - 32
                spacing: win.compact ? 10 : 18

                FrequencyInput {
                    id: startInput
                    objectName: "startInput"
                    compact: win.compact
                    enabled: !win.saving
                    label: win.compact ? qsTr("Start") : qsTr("Start frequency")
                    def: "start"
                    hz: backend.startHz
                    wrong: settings.problem.length > 0
                    onTouched: backend.clearMessage()
                    onSubmitted: win.setRange()
                    onGaveUp: win.rest()
                }
                FrequencyInput {
                    id: stopInput
                    objectName: "stopInput"
                    compact: win.compact
                    enabled: !win.saving
                    label: win.compact ? qsTr("Stop") : qsTr("Stop frequency")
                    def: "stop"
                    hz: backend.stopHz
                    wrong: settings.problem.length > 0
                    onTouched: backend.clearMessage()
                    onSubmitted: win.setRange()
                    onGaveUp: win.rest()
                }
                Column {
                    spacing: 4
                    // Lines the button up with the boxes beside it.
                    Text { property string def: "setrange"; text: " "; font.pixelSize: 13; visible: !win.compact }
                    ViewButton {
                        objectName: "setButton"
                        def: "setrange"
                        text: win.compact ? qsTr("Set") : qsTr("Set range")
                        primary: true
                        enabled: settings.edited && settings.problem.length === 0 && backend.connected && !win.saving
                        onClicked: win.setRange()
                    }
                }
                Grid {
                    columns: win.compact ? 2 : 1
                    columnSpacing: 6
                    rowSpacing: 4
                    verticalItemAlignment: Grid.AlignVCenter
                    Text {
                        property string def: "rbw"
                        text: win.compact ? qsTr("RBW") : qsTr("Resolution bandwidth (RBW)")
                        color: theme.muted
                        font.pixelSize: 13
                    }
                    ViewChoice {
                        id: rbwChoice
                        objectName: "rbwChoice"

                        // Estimates change with every sweep. The open list
                        // keeps the ones it opened with, so it does not move
                        // under the pointer.
                        property var options: []
                        function openList() {
                            if (!enabled)
                                return
                            forceActiveFocus()
                            popup.open()
                        }

                        def: "rbw"
                        width: win.compact ? 106 : 184
                        popupWidth: 250
                        enabled: backend.connected && !win.saving
                        model: options
                        textRole: "label"
                        displayText: backend.rbwLabel
                        rowDef: function (row) { return row === 0 ? "rbw.auto" : "rbw.option" }
                        rowArg: function (row) { return options[row] ? options[row].hz : 0 }
                        rowEnd: function (row) { return options[row] ? qsTr("sweep %1").arg(options[row].time) : "" }
                        endDef: "rbw.time"
                        popup.onAboutToShow: {
                            options = backend.rbwOptions()
                            currentIndex = backend.rbwIndex
                        }
                        popup.onClosed: win.rest()
                        onActivated: function (row) { backend.setRbw(options[row].hz) }
                        Component.onCompleted: options = backend.rbwOptions()
                    }
                }
                Column {
                    visible: !win.compact
                    spacing: 4
                    Text {
                        property string def: "axis"
                        text: qsTr("Power axis (dBm)")
                        color: theme.muted
                        font.pixelSize: 13
                    }
                    Row {
                        property string def: "axis"
                        spacing: 6

                        ViewButton {
                            objectName: "autoButton"
                            def: "axis.auto"
                            text: backend.axisAuto ? qsTr("Auto on") : qsTr("Auto off")
                            keyHint: "A"
                            onClicked: backend.axisAuto ? backend.setAxis(String(backend.axisTop), String(backend.axisBottom)) : backend.fitAxis()
                        }
                        Text {
                            property string def: "axis.bottom"
                            height: 36
                            verticalAlignment: Text.AlignVCenter
                            text: qsTr("from")
                            color: theme.muted
                            font.pixelSize: 14
                        }
                        ViewField {
                            id: bottomField
                            objectName: "bottomField"
                            def: "axis.bottom"
                            width: 62
                            validator: RegularExpressionValidator { regularExpression: /[-−]?[0-9]{0,3}(\.[0-9]?)?/ }
                            onTextEdited: backend.clearMessage()
                            onAccepted: axisFields.apply()
                            onGaveUp: { axisFields.show(); win.rest() }
                        }
                        Text {
                            property string def: "axis.top"
                            height: 36
                            verticalAlignment: Text.AlignVCenter
                            text: qsTr("to")
                            color: theme.muted
                            font.pixelSize: 14
                        }
                        ViewField {
                            id: topField
                            objectName: "topField"
                            def: "axis.top"
                            width: 62
                            validator: RegularExpressionValidator { regularExpression: /[-−]?[0-9]{0,3}(\.[0-9]?)?/ }
                            onTextEdited: backend.clearMessage()
                            onAccepted: axisFields.apply()
                            onGaveUp: { axisFields.show(); win.rest() }
                        }
                    }
                    QtObject {
                        id: axisFields
                        function text(level) {
                            return String(Math.round(level * 10) / 10).replace("-", "−")
                        }
                        function show() {
                            bottomField.text = text(backend.axisBottom)
                            topField.text = text(backend.axisTop)
                        }
                        function apply() {
                            if (backend.setAxis(topField.text, bottomField.text) === "") {
                                show()
                                win.rest()
                            }
                        }
                        Component.onCompleted: show()
                    }
                    Connections {
                        target: backend
                        function onAxisChanged() {
                            if (!bottomField.activeFocus && !topField.activeFocus)
                                axisFields.show()
                        }
                    }
                }
            }

            readonly property bool edited: startInput.edited || stopInput.edited
            readonly property string problem: edited
                ? backend.rangeProblem(startInput.number, startInput.unit, stopInput.number, stopInput.unit) : ""
            readonly property string caution: edited && problem.length === 0
                ? backend.rangeCaution(startInput.number, startInput.unit, stopInput.number, stopInput.unit) : ""
        }

        Row {
            id: messageLine
            property string def: "message"
            x: 16
            visible: !win.autoCovers
            y: settings.y + settings.height
            width: win.mainWidth - 32
            height: win.slim ? 40 : 24
            spacing: 8
            clip: true

            readonly property string text: settings.problem.length > 0 ? settings.problem
                                         : settings.caution.length > 0 ? settings.caution
                                         : backend.message.length > 0 ? backend.message : backend.autoSave.progressText
            readonly property string kind: settings.problem.length > 0 ? "error"
                                         : settings.caution.length > 0 ? "caution"
                                         : backend.message.length > 0 ? backend.messageKind : "run"

            Text {
                property string def: "message"
                visible: messageLine.text.length > 0
                text: messageLine.kind === "good" ? "✓" : messageLine.kind === "busy" ? "…" : messageLine.kind === "run" ? "●" : "!"
                color: messageLine.kind === "good" ? theme.good : messageLine.kind === "error" ? theme.error
                     : messageLine.kind === "caution" || messageLine.kind === "notice" ? theme.caution
                     : messageLine.kind === "run" ? theme.trace : theme.muted
                font.pixelSize: 15
                font.weight: Font.DemiBold
            }
            Text {
                objectName: "messageText"
                property string def: "message"
                width: messageLine.width - (messageLine.text.length > 0 ? 24 : 0)
                // In a slim window a message may take a second line. Pointing at
                // it shows it all.
                wrapMode: win.slim ? Text.Wrap : Text.NoWrap
                maximumLineCount: win.slim ? 2 : 1
                elide: Text.ElideRight
                text: messageLine.text.length > 0 ? messageLine.text
                    : guide.enabled ? qsTr("Point at anything to see what it means.") : ""
                color: messageLine.text.length > 0 ? theme.ink : theme.muted
                font.pixelSize: 14
            }
        }

        Rectangle {
            id: plotPanel
            property string def: "plot"
            x: 12
            y: messageLine.y + messageLine.height + 4
            visible: !(win.slim && win.tableVisible) && !win.autoCovers
            width: win.mainWidth - 24 - (table.visible && !win.slim ? table.width + 8 : 0)
            height: parent.height - y - (readouts.visible ? readouts.height : 12)
            radius: theme.radius
            color: theme.surface

            SpectrumPlot {
                id: plot
                objectName: "plot"
                anchors.fill: parent
                source: backend
                trace: theme.trace
                ink: theme.ink
                muted: theme.muted
                grid: theme.hairline
                surface: theme.surface
                faded: backend.outdated || !backend.connected

                HoverHandler {
                    id: plotHover
                    onPointChanged: plot.pointer = hovered ? point.position : Qt.point(-1, -1)
                    onHoveredChanged: if (!hovered) plot.pointer = Qt.point(-1, -1)
                }
            }

            Rectangle {
                readonly property string words: backend.problem.length > 0 ? backend.problem : backend.waitingFor
                property string def: backend.problem.length > 0 ? "plot.problem" : "plot.waiting"
                visible: words.length > 0
                anchors.horizontalCenter: parent.horizontalCenter
                y: Math.max(38, parent.height * 0.36 - height / 2)
                width: Math.min(440, parent.width - 100)
                height: notice.implicitHeight + 28
                radius: theme.radius
                color: theme.card
                border.width: 1
                border.color: theme.border

                Text {
                    id: notice
                    objectName: "notice"
                    x: 16
                    y: 14
                    width: parent.width - 32
                    text: parent.words
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    horizontalAlignment: Text.AlignHCenter
                    color: theme.ink
                    font.pixelSize: 15
                }
            }
        }

        PointTable {
            id: table
            objectName: "table"
            visible: win.tableVisible
            anchors.right: parent.right
            anchors.rightMargin: 12
            y: plotPanel.y
            width: win.slim ? root.width - 24 : Math.min(320, root.width * 0.48)
            height: plotPanel.height
        }

        Item {
            id: readouts
            property string def: "readings.panel"
            visible: win.roomy && !win.autoCovers
            width: win.mainWidth
            height: numbers.height + 22
            anchors.bottom: parent.bottom

            Flow {
                id: numbers
                x: 16
                y: 11
                width: parent.width - 32
                spacing: win.slim ? 18 : 26

                Readout { def: "peak.power"; label: qsTr("Peak power"); reading: backend.readings.peakPower }
                Readout { def: "peak.frequency"; label: qsTr("Peak frequency"); reading: backend.readings.peakFrequency }
                Readout { def: "floor"; label: qsTr("Noise floor"); reading: backend.readings.floor }
                Readout { visible: !win.slim; def: "center"; label: qsTr("Center"); reading: backend.readings.center }
                Readout { visible: !win.slim; def: "span"; label: qsTr("Span"); reading: backend.readings.span }
                Readout { visible: !win.slim; def: "points"; label: qsTr("Points"); reading: backend.readings.points }
                Readout { visible: !win.slim; def: "spacing"; label: qsTr("Point spacing"); reading: backend.readings.spacing }
                Readout { visible: !win.slim; def: "readings"; label: qsTr("Readings per point"); reading: backend.readings.readings }
                Readout { def: "sweeptime"; label: qsTr("Sweep time"); reading: backend.readings.sweeptime }
                Readout { visible: !win.slim; def: "attenuation"; label: qsTr("Attenuation"); reading: backend.readings.attenuation }
                Readout { visible: !win.slim; def: "battery"; label: qsTr("Battery"); reading: backend.readings.battery }
            }
        }

        AutoPanel {
            id: autoPanel
            objectName: "autoPanel"
            visible: win.autoVisible
            anchors.right: parent.right
            anchors.rightMargin: 12
            y: header.height + 8
            width: win.autoCovers ? root.width - 24 : 360
            height: root.height - y - 12
            onClosed: win.autoVisible = false
            onRested: win.rest()
        }

        QuitDialog {
            objectName: "quitDialog"
            visible: win.quitAsked
            anchors.fill: parent
            z: 20
            onKept: { win.quitAsked = false; win.rest() }
            onQuit: {
                backend.stopAutoSave()
                win.quitting = true
                Qt.quit()
            }
        }

        HelpOverlay {
            objectName: "help"
            visible: win.helpVisible
            anchors.fill: parent
            z: 10
            onClosed: win.helpVisible = false
        }
    }

    DefinitionCard {
        id: card
        objectName: "card"
        // Above the drop-down lists too, which live in the window's overlay.
        parent: Overlay.overlay ? Overlay.overlay.parent : null
    }
}
