import QtQuick
import QtQuick.Controls

TextField {
    id: control

    property string def
    property var defArg
    property bool wrong: false

    signal gaveUp()

    implicitHeight: 36
    topPadding: 0
    bottomPadding: 0
    leftPadding: 10
    rightPadding: 10
    topInset: 0
    bottomInset: 0
    verticalAlignment: TextInput.AlignVCenter
    font.pixelSize: 16
    color: theme.ink
    selectionColor: theme.accent
    selectedTextColor: theme.accentForeground
    selectByMouse: true
    opacity: enabled ? 1 : 0.5
    // A click places the cursor after it gives focus, so select once it is done.
    onActiveFocusChanged: if (activeFocus) Qt.callLater(selectAll)
    Keys.onEscapePressed: control.gaveUp()

    background: Rectangle {
        radius: theme.radius
        color: theme.control
        border.width: control.activeFocus || control.wrong ? 2 : 1
        border.color: control.wrong ? theme.error : control.activeFocus ? theme.accent : theme.border
    }
}
