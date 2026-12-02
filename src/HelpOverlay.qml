import QtQuick

Rectangle {
    id: root

    property string def: "help"
    readonly property int rowHeight: Math.max(18, Math.min(28, Math.floor((height - 100) / keys.count)))
    signal closed()

    color: "#cc000000"

    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        onClicked: root.closed()
    }

    Rectangle {
        property string def: "help"
        anchors.centerIn: parent
        width: Math.min(420, parent.width - 24)
        height: rows.implicitHeight + 36
        radius: theme.radius
        color: theme.card
        border.width: 1
        border.color: theme.border

        Column {
            id: rows
            x: 20
            y: 18
            width: parent.width - 40
            spacing: 2

            Text {
                property string def: "help"
                text: qsTr("Keyboard shortcuts")
                color: theme.ink
                font.pixelSize: 17
                font.weight: Font.DemiBold
                bottomPadding: 8
            }
            Repeater {
                id: keys
                model: [
                    ["Space", qsTr("Pause or resume"), "help.space"],
                    [Qt.platform.os === "osx" || Qt.platform.os === "macos" ? "⌘S" : "Ctrl+S", qsTr("Save the sweep as CSV"), "help.save"],
                    ["F", qsTr("Auto save: many CSV files"), "help.f"],
                    ["S", qsTr("Type a start frequency"), "help.s"],
                    ["E", qsTr("Type a stop frequency"), "help.e"],
                    ["R", qsTr("Choose the RBW"), "help.r"],
                    ["A", qsTr("Auto scale the power axis"), "help.a"],
                    ["T", qsTr("Show the table of points"), "help.t"],
                    ["D", qsTr("Definitions on or off"), "help.d"],
                    ["?", qsTr("This list"), "help.help"],
                    ["Q", qsTr("Quit"), "help.q"]
                ]
                delegate: Item {
                    required property var modelData
                    property string def: modelData[2]
                    width: rows.width
                    height: root.rowHeight

                    Text {
                        width: 62
                        height: parent.height
                        verticalAlignment: Text.AlignVCenter
                        text: parent.modelData[0]
                        color: theme.ink
                        font.pixelSize: 15
                        font.weight: Font.DemiBold
                    }
                    Text {
                        x: 64
                        width: parent.width - 64
                        elide: Text.ElideRight
                        height: parent.height
                        verticalAlignment: Text.AlignVCenter
                        text: parent.modelData[1]
                        color: theme.ink
                        font.pixelSize: 14
                    }
                }
            }
        }
    }
}
