import QtQuick

// A frequency with its unit. It shows what the tinySA reports until it is
// edited, and then keeps what was typed until that is set or given up.
Grid {
    id: root

    property string label
    property bool compact: false
    property int room: 0 // how wide it may be, or 0 for as wide as it likes
    property int boxHeight: 36
    readonly property int unitWidth: compact ? 70 : room > 0 && room < 198 ? 72 : 82
    property string def
    property var defArg
    property double hz: 0
    property string wantedUnit: "" // to show it in, or empty for the one that suits it
    property bool edited: false
    property bool wrong: false
    readonly property string number: field.text
    readonly property string unit: units.currentText

    signal touched()
    signal submitted()
    signal gaveUp()

    columns: compact ? 2 : 1
    columnSpacing: 6
    rowSpacing: 4
    verticalItemAlignment: Grid.AlignVCenter

    function reset() {
        const parts = backend.frequencyParts(root.hz, root.wantedUnit)
        field.text = parts.number
        field.cursorPosition = 0 // a long one shows its beginning, not its end
        units.currentIndex = units.model.indexOf(parts.unit)
        root.edited = false
    }
    function edit() {
        field.forceActiveFocus()
    }

    onHzChanged: if (!edited) reset()
    onWantedUnitChanged: if (!edited) reset()
    Component.onCompleted: reset()

    Text {
        property string def: root.def
        visible: text.length > 0
        text: root.label
        color: theme.muted
        font.pixelSize: 13
    }
    Row {
        spacing: 4

        ViewField {
            id: field
            objectName: root.def + "Field"
            def: root.def
            defArg: root.defArg
            width: root.compact ? 72 : root.room > 0 ? Math.min(112, root.room - root.unitWidth - 4) : 112
            implicitHeight: root.boxHeight
            wrong: root.wrong
            inputMethodHints: Qt.ImhFormattedNumbersOnly
            validator: RegularExpressionValidator { regularExpression: /[0-9]{0,12}(\.[0-9]{0,12})?\s*([kKmMgG]?[hH]?[zZ]?)/ }
            onTextEdited: {
                root.edited = true
                root.touched()
            }
            onAccepted: root.submitted()
            onGaveUp: {
                root.reset()
                root.gaveUp()
            }
        }
        ViewChoice {
            id: units
            objectName: root.def + "Unit"
            def: "unit." + currentText
            rowDef: function (row) { return "unit." + model[row] }
            width: root.unitWidth
            implicitHeight: root.boxHeight
            model: ["GHz", "MHz", "kHz", "Hz"]
            onActivated: {
                root.edited = true
                root.touched()
            }
            popup.onClosed: root.gaveUp()
        }
    }
}
