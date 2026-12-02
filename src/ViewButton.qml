import QtQuick
import QtQuick.Controls

AbstractButton {
    id: control

    property string def
    property var defArg
    property string keyHint
    property bool primary: false
    property bool tight: false // in a row that has little room

    implicitHeight: 36
    implicitWidth: content.implicitWidth + (tight ? 14 : 26)
    focusPolicy: Qt.TabFocus
    opacity: enabled ? 1 : 0.55

    Keys.onReturnPressed: control.click()
    Keys.onEnterPressed: control.click()

    contentItem: Item {
        Row {
            id: content
            anchors.centerIn: parent
            spacing: 8

            Text {
                text: control.text
                color: control.primary && control.enabled ? theme.accentForeground : theme.ink
                font.pixelSize: 14
                font.weight: control.primary ? Font.DemiBold : Font.Normal
            }
            Text {
                visible: control.keyHint.length > 0
                text: control.keyHint
                color: theme.muted
                font.pixelSize: 12
                anchors.baseline: parent.children[0].baseline
            }
        }
    }

    background: Rectangle {
        radius: theme.radius
        color: control.primary && control.enabled ? theme.accent : control.down ? theme.card : theme.control
        border.width: control.visualFocus ? 2 : 1
        border.color: control.visualFocus ? theme.ink : control.primary && control.enabled ? theme.accent : theme.border
    }
}
