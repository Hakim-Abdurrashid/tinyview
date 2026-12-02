import QtQuick
import QtQuick.Controls

// The form for a run of automatic sweeps, and how the run is going.
Rectangle {
    id: panel

    property string def: "auto.run"
    readonly property var run: backend.autoSave
    readonly property int inner: width - 32
    // The short boxes stand three or two beside each other, the long ones two
    // or one, and in a slim window each is on its own.
    readonly property bool threes: inner >= 560
    readonly property bool twos: !threes && inner >= 300
    // Where the form would not fit, everything is a little smaller and the title
    // gives way.
    readonly property bool low: height < (threes ? 360 : twos ? 520 : 650)
    readonly property int gap: low ? 8 : 12
    readonly property int boxHeight: low ? 32 : 36
    readonly property int part: threes ? Math.floor((inner - 2 * gap) / 3) : twos ? Math.floor((inner - gap) / 2) : inner
    readonly property int nameWidth: threes ? inner - part - gap : inner
    readonly property int halfWidth: threes ? Math.floor((inner - gap) / 2) : inner

    // Until one is chosen here, the RBW is the one in use.
    property bool rbwChosen: false
    property double chosenRbw: 0
    readonly property double rbw: rbwChosen ? chosenRbw : backend.rbwSetting >= 0 ? backend.rbwSetting : run.lastRbwHz

    // The range starts out as the one in use. Not so in steps, where that is
    // only the latest step: then it is the one the last such run went through.
    readonly property bool stepping: stepBox.checked
    readonly property bool stepsKnown: stepping && run.stepsStopHz > 0
    readonly property double startInUse: backend.stopHz > 0 ? backend.startHz : run.lastStartHz
    readonly property double stopInUse: backend.stopHz > 0 ? backend.stopHz : run.lastStopHz

    readonly property var boxes: ({
        start: startInput.number, startUnit: startInput.unit, stop: stopInput.number, stopUnit: stopInput.unit,
        stepping: stepping, span: spanInput.number, spanUnit: spanInput.unit, rbw: rbw,
        name: nameField.text, folder: folderField.text, count: countField.text, untilStopped: forever.checked
    })
    // Looked up only between runs: it reads the whole folder, which may hold
    // very many files by the end of one.
    readonly property var plan: {
        if (run.active)
            return { ok: false, field: "", problem: "", caution: "", text: "", names: "", steps: 0 }
        run.revision // files may have come or gone
        return backend.planAutoSave(boxes, backend.connected)
    }
    property string names
    onPlanChanged: if (!run.active) names = plan.names

    // Keeps whatever has the keyboard in view.
    readonly property Item focusItem: Window.activeFocusItem
    onFocusItemChanged: {
        for (let item = focusItem; item; item = item.parent)
            if (item === form)
                scroll.show(focusItem)
    }

    signal closed()
    signal rested()

    function open() {
        run.refresh()
        if (run.active)
            runButton.forceActiveFocus(Qt.TabFocusReason)
        else if (stepping)
            startInput.edit()
        else
            nameField.forceActiveFocus()
    }
    function start() {
        if (!backend.startAutoSave(boxes))
            return
        startInput.edited = false
        stopInput.edited = false
        rbwChosen = false
        if (stepping) {
            startInput.reset()
            stopInput.reset()
            spanInput.reset()
        }
        panel.rested()
    }

    color: theme.surface
    radius: theme.radius

    Connections {
        target: backend
        function onFolderChosen(folder) { folderField.text = panel.run.shorten(folder) }
    }

    Item {
        id: head
        property string def: "auto.run"
        visible: !panel.low
        x: 16
        width: panel.inner
        height: panel.low ? 8 : 44

        Text {
            property string def: "auto.run"
            anchors.verticalCenter: parent.verticalCenter
            text: qsTr("Auto save")
            color: theme.ink
            font.pixelSize: 17
            font.weight: Font.DemiBold
        }
        ViewButton {
            objectName: "autoClose"
            def: "auto.close"
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            implicitHeight: 30
            text: qsTr("Close")
            onClicked: panel.closed()
        }
    }

    Flickable {
        id: scroll
        objectName: "autoForm"
        property string def: "auto.run"
        anchors.top: head.bottom
        anchors.bottom: foot.top
        width: parent.width
        clip: true
        contentHeight: form.height + 8
        boundsBehavior: Flickable.StopAtBounds
        interactive: contentHeight > height
        ScrollBar.vertical: ScrollBar {
            policy: scroll.interactive ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
            width: 8
            padding: 1
            contentItem: Rectangle { implicitWidth: 6; radius: 3; color: theme.border }
        }

        function show(item) {
            const top = item.mapToItem(form, 0, 0).y, bottom = top + item.height
            if (top - 24 < contentY)
                contentY = Math.max(0, top - 24)
            else if (bottom + 8 > contentY + height)
                contentY = Math.min(Math.max(0, contentHeight - height), bottom + 8 - height)
        }

        Flow {
            id: form
            x: 16
            y: 2
            width: panel.inner
            spacing: panel.gap
            enabled: !run.active

            Item {
                property string def: "auto.start"
                width: panel.part
                height: startInput.height
                FrequencyInput {
                    id: startInput
                    objectName: "auto.startInput"
                    label: qsTr("Start frequency")
                    def: "auto.start"
                    room: panel.part
                    boxHeight: panel.boxHeight
                    rowSpacing: panel.low ? 2 : 4
                    hz: panel.stepsKnown ? run.stepsStartHz : panel.startInUse
                    wantedUnit: panel.stepsKnown ? run.stepsStartUnit
                              : panel.stepping ? backend.frequencyParts(panel.stopInUse).unit : ""
                    wrong: panel.plan.field === "range" && !run.active
                    onTouched: backend.clearMessage()
                    onSubmitted: panel.start()
                    onGaveUp: panel.rested()
                }
            }
            Item {
                property string def: "auto.stop"
                width: panel.part
                height: stopInput.height
                FrequencyInput {
                    id: stopInput
                    objectName: "auto.stopInput"
                    label: qsTr("Stop frequency")
                    def: "auto.stop"
                    room: panel.part
                    boxHeight: panel.boxHeight
                    rowSpacing: panel.low ? 2 : 4
                    hz: panel.stepsKnown ? run.stepsStopHz : panel.stopInUse
                    wantedUnit: panel.stepsKnown ? run.stepsStopUnit : ""
                    wrong: panel.plan.field === "range" && !run.active
                    onTouched: backend.clearMessage()
                    onSubmitted: panel.start()
                    onGaveUp: panel.rested()
                }
            }
            Column {
                property string def: "auto.span"
                property var defArg: panel.plan
                width: panel.part
                spacing: panel.low ? 2 : 4
                ViewCheck {
                    id: stepBox
                    objectName: "auto.step"
                    def: "auto.step"
                    asLabel: true
                    text: qsTr("Step by a span of")
                    checked: run.lastStepping
                    onToggled: {
                        backend.clearMessage()
                        if (checked)
                            spanInput.edit()
                    }
                }
                FrequencyInput {
                    id: spanInput
                    objectName: "auto.spanInput"
                    def: "auto.span"
                    defArg: panel.plan
                    room: panel.part
                    boxHeight: panel.boxHeight
                    enabled: panel.stepping
                    hz: run.spanHz
                    wantedUnit: run.spanUnit
                    wrong: panel.plan.field === "span" && !run.active
                    onTouched: backend.clearMessage()
                    onSubmitted: panel.start()
                    onGaveUp: panel.rested()
                }
            }
            Column {
                property string def: "auto.rbw"
                width: panel.part
                spacing: panel.low ? 2 : 4
                Text {
                    property string def: "auto.rbw"
                    text: panel.part < 180 ? qsTr("RBW") : qsTr("Resolution bandwidth (RBW)")
                    color: theme.muted
                    font.pixelSize: 13
                }
                ViewChoice {
                    id: rbwChoice
                    objectName: "auto.rbwChoice"
                    property var options: []
                    def: "auto.rbw"
                    width: Math.min(198, parent.width)
                    implicitHeight: panel.boxHeight
                    popupWidth: 250
                    model: options
                    textRole: "label"
                    displayText: backend.rbwName(panel.rbw)
                    rowDef: function (row) { return row === 0 ? "auto.rbw.auto" : "auto.rbw.option" }
                    rowArg: function (row) { return options[row] }
                    rowEnd: function (row) { return options[row] ? qsTr("sweep %1").arg(options[row].time) : "" }
                    endDef: "auto.rbw.time"
                    popup.onAboutToShow: {
                        options = backend.rbwOptionsFor(panel.boxes)
                        currentIndex = options.findIndex(function (o) { return o.hz === panel.rbw })
                    }
                    popup.onClosed: panel.rested()
                    onActivated: function (row) {
                        panel.chosenRbw = options[row].hz
                        panel.rbwChosen = true
                    }
                    Component.onCompleted: options = backend.rbwOptions()
                }
            }
            Column {
                property string def: panel.stepping ? "auto.names" : "auto.name"
                property var defArg: panel.plan
                width: panel.nameWidth
                spacing: panel.low ? 2 : 4
                Text {
                    property string def: panel.stepping ? "auto.names" : "auto.name"
                    property var defArg: panel.plan
                    text: panel.stepping ? qsTr("File names") : qsTr("File name")
                    color: theme.muted
                    font.pixelSize: 13
                }
                ViewField {
                    id: nameField
                    objectName: "auto.nameField"
                    def: "auto.name"
                    visible: !panel.stepping
                    width: parent.width
                    implicitHeight: panel.boxHeight
                    text: run.lastName
                    wrong: panel.plan.field === "name" && !run.active
                    onTextEdited: backend.clearMessage()
                    onAccepted: panel.start()
                    onGaveUp: panel.rested()
                }
                // In steps the range decides the names, so there is none to type.
                Text {
                    objectName: "autoNames"
                    property string def: "auto.names"
                    property var defArg: panel.plan
                    visible: panel.stepping
                    width: parent.width
                    height: panel.boxHeight
                    verticalAlignment: Text.AlignVCenter
                    elide: Text.ElideRight
                    textFormat: Text.PlainText
                    text: panel.names.length > 0 ? panel.names : "–"
                    color: theme.ink
                    font.pixelSize: 15
                }
            }
            Column {
                property string def: "auto.folder"
                width: panel.halfWidth
                spacing: panel.low ? 2 : 4
                Text {
                    property string def: "auto.folder"
                    text: qsTr("Folder")
                    color: theme.muted
                    font.pixelSize: 13
                }
                Row {
                    property string def: "auto.folder"
                    width: parent.width
                    spacing: 6
                    ViewField {
                        id: folderField
                        objectName: "auto.folderField"
                        def: "auto.folder"
                        width: parent.width - browse.width - 6
                        implicitHeight: panel.boxHeight
                        text: run.lastFolder
                        wrong: panel.plan.field === "folder" && !run.active
                        onTextEdited: backend.clearMessage()
                        onAccepted: panel.start()
                        onGaveUp: panel.rested()
                    }
                    ViewButton {
                        id: browse
                        objectName: "auto.browse"
                        def: "auto.browse"
                        implicitHeight: panel.boxHeight
                        text: qsTr("Browse…")
                        onClicked: backend.chooseFolder(folderField.text)
                    }
                }
            }
            Column {
                property string def: panel.stepping ? "auto.count.each" : "auto.count"
                width: panel.halfWidth
                spacing: panel.low ? 2 : 4
                Text {
                    property string def: panel.stepping ? "auto.count.each" : "auto.count"
                    text: panel.stepping ? qsTr("CSV files for each step") : qsTr("Number of CSV files")
                    color: theme.muted
                    font.pixelSize: 13
                }
                Row {
                    property string def: panel.stepping ? "auto.count.each" : "auto.count"
                    spacing: 16
                    ViewField {
                        id: countField
                        objectName: "auto.countField"
                        def: panel.stepping ? "auto.count.each" : "auto.count"
                        width: 92
                        implicitHeight: panel.boxHeight
                        enabled: panel.stepping || !forever.checked
                        text: String(run.lastCount)
                        inputMethodHints: Qt.ImhDigitsOnly
                        validator: RegularExpressionValidator { regularExpression: /[0-9]{0,7}/ }
                        wrong: panel.plan.field === "count" && !run.active
                        onTextEdited: backend.clearMessage()
                        onAccepted: panel.start()
                        onGaveUp: panel.rested()
                    }
                    ViewCheck {
                        id: forever
                        objectName: "auto.forever"
                        def: "auto.forever"
                        implicitHeight: panel.boxHeight
                        // A run in steps ends by itself at the stop frequency.
                        visible: !panel.stepping
                        text: qsTr("Until I press Stop")
                        checked: run.lastForever
                    }
                }
            }
        }
    }

    // Always in view, however short the window is.
    Item {
        id: foot
        property string def: "auto.plan"
        anchors.bottom: parent.bottom
        x: 16
        width: panel.inner
        height: words.height + (bar.visible ? panel.gap + 2 : 0) + runButton.height + (panel.low ? 22 : 30)

        Rectangle {
            property string def: "auto.plan"
            y: panel.low ? 0 : 4
            width: parent.width
            height: 1
            color: theme.hairline
        }
        Text {
            id: words
            objectName: "autoWords"
            property string def: run.active ? "auto.progress" : panel.plan.ok || panel.plan.field === "tinySA" ? "auto.plan" : "auto.problem"
            y: panel.low ? 6 : 12
            width: parent.width
            wrapMode: Text.Wrap
            // Not so many that they leave no room for the boxes. Pointing at
            // them shows them all.
            maximumLineCount: Math.max(3, Math.min(8, Math.floor((panel.height - 180) / 20)))
            property string defArg: truncated ? text : ""
            elide: Text.ElideRight
            textFormat: Text.PlainText
            text: run.active ? run.progressText
                : [panel.plan.problem, panel.plan.caution, panel.plan.text].filter(function (t) { return t.length > 0 }).join(" ")
            color: theme.ink
            font.pixelSize: 14
        }
        Rectangle {
            id: bar
            property string def: "auto.progress"
            visible: run.active && run.wanted > 0
            anchors.top: words.bottom
            anchors.topMargin: panel.low ? 6 : 10
            width: parent.width
            height: 4
            color: theme.hairline
            Rectangle {
                width: run.wanted > 0 ? parent.width * Math.min(1, run.saved / run.wanted) : 0
                height: parent.height
                color: theme.trace
            }
        }
        ViewButton {
            id: runButton
            objectName: "auto.runButton"
            def: run.active ? "auto.stop.button" : "auto.start.button"
            anchors.bottom: parent.bottom
            anchors.bottomMargin: panel.low ? 8 : 10
            implicitHeight: panel.boxHeight
            width: parent.width - (lowClose.visible ? lowClose.width + 8 : 0)
            text: run.active ? qsTr("Stop saving") : qsTr("Start saving")
            primary: true
            enabled: run.active || panel.plan.ok
            onClicked: run.active ? backend.stopAutoSave() : panel.start()
        }
        // Where the title gives way, its button goes here.
        ViewButton {
            id: lowClose
            objectName: "autoCloseLow"
            def: "auto.close"
            visible: panel.low
            anchors.right: parent.right
            anchors.top: runButton.top
            implicitHeight: panel.boxHeight
            text: qsTr("Close")
            onClicked: panel.closed()
        }
    }
}
