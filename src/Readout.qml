import QtQuick

// A named number with its unit. The unit explains itself separately.
Column {
    id: root

    property string label
    property string def
    property var reading: ({ number: "–", unit: "" })

    spacing: 2

    Text {
        property string def: root.def
        text: root.label
        color: theme.muted
        font.pixelSize: 13
    }
    Row {
        spacing: 4

        Text {
            id: number
            property string def: root.def
            text: root.reading ? root.reading.number : "–"
            color: theme.ink
            font.pixelSize: 18
            font.weight: Font.DemiBold
        }
        Text {
            property string def: text.length > 0 ? "unit." + text : root.def
            anchors.baseline: number.baseline
            text: root.reading ? root.reading.unit : ""
            color: theme.muted
            font.pixelSize: 14
        }
    }
}
