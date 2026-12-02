import QtQuick
import QtQuick.Controls

// A box to tick, with its label.
AbstractButton {
    id: control

    property string def
    property var defArg
    property bool asLabel: false // above a box, the size of the other boxes' labels

    checkable: true
    implicitHeight: asLabel ? label.implicitHeight : 36
    implicitWidth: row.implicitWidth
    focusPolicy: Qt.StrongFocus
    opacity: enabled ? 1 : 0.55

    function press() {
        control.toggle()
        control.toggled()
    }
    Keys.onReturnPressed: control.press()
    Keys.onEnterPressed: control.press()

    contentItem: Item {
        Row {
            id: row
            anchors.verticalCenter: parent.verticalCenter
            spacing: 8

            Rectangle {
                width: control.asLabel ? 16 : 20
                height: width
                anchors.verticalCenter: parent.verticalCenter
                radius: Math.min(4, theme.radius)
                color: control.checked ? theme.accent : theme.control
                border.width: control.visualFocus ? 2 : 1
                border.color: control.visualFocus ? theme.ink : control.checked ? theme.accent : theme.border

                Text {
                    visible: control.checked
                    anchors.centerIn: parent
                    text: "✓"
                    color: theme.accentForeground
                    font.pixelSize: control.asLabel ? 12 : 14
                    font.weight: Font.DemiBold
                }
            }
            Text {
                id: label
                anchors.verticalCenter: parent.verticalCenter
                text: control.text
                color: control.asLabel ? theme.muted : theme.ink
                font.pixelSize: control.asLabel ? 13 : 15
            }
        }
    }
}
