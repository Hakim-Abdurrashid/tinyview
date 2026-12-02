import QtQuick
import QtQuick.Controls

// The sweep as numbers.
Rectangle {
    id: root

    property string def: "table"
    readonly property int numberWidth: 48
    readonly property int powerWidth: 104

    color: theme.surface
    radius: theme.radius

    Item {
        id: head
        x: 12
        width: parent.width - 24
        height: 36

        Text {
            property string def: "table.number"
            width: root.numberWidth
            height: parent.height
            verticalAlignment: Text.AlignVCenter
            text: qsTr("Point")
            color: theme.muted
            font.pixelSize: 13
        }
        Text {
            property string def: "table.frequency"
            x: root.numberWidth
            width: head.width - root.numberWidth - root.powerWidth
            height: parent.height
            horizontalAlignment: Text.AlignRight
            verticalAlignment: Text.AlignVCenter
            text: qsTr("Frequency")
            color: theme.muted
            font.pixelSize: 13
        }
        Text {
            property string def: "table.power"
            x: head.width - root.powerWidth
            width: root.powerWidth
            height: parent.height
            horizontalAlignment: Text.AlignRight
            verticalAlignment: Text.AlignVCenter
            text: qsTr("Power")
            color: theme.muted
            font.pixelSize: 13
        }
    }
    Rectangle {
        property string def: "table"
        y: head.height
        width: parent.width
        height: 1
        color: theme.hairline
    }
    ListView {
        id: list
        objectName: "pointList"
        property string def: "table"
        anchors.fill: parent
        anchors.topMargin: head.height + 1
        anchors.bottomMargin: 4
        clip: true
        model: backend.points
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

        delegate: Rectangle {
            id: row
            required property int number
            required property string frequency
            required property string power
            required property bool isPeak
            property string def: isPeak ? "peak" : "point"
            property var defArg: number - 1
            property bool guideBeside: true

            width: ListView.view.width
            height: 26
            color: isPeak ? theme.control : "transparent"

            Rectangle {
                visible: row.isPeak
                width: 3
                height: parent.height
                color: theme.trace
            }
            Text {
                x: 12
                anchors.verticalCenter: parent.verticalCenter
                text: row.number
                color: theme.muted
                font.pixelSize: 14
            }
            Text {
                x: 12 + root.numberWidth
                width: head.width - root.numberWidth - root.powerWidth
                anchors.verticalCenter: parent.verticalCenter
                horizontalAlignment: Text.AlignRight
                text: row.frequency
                color: theme.ink
                font.pixelSize: 14
            }
            Text {
                x: 12 + head.width - root.powerWidth
                width: root.powerWidth
                anchors.verticalCenter: parent.verticalCenter
                horizontalAlignment: Text.AlignRight
                text: row.power
                color: theme.ink
                font.pixelSize: 14
                font.weight: row.isPeak ? Font.DemiBold : Font.Normal
            }
        }
    }
}
