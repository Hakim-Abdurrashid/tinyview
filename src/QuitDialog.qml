import QtQuick

// Asked before a run is ended by closing the window.
Rectangle {
    id: root

    property string def: "quit"
    signal kept()
    signal quit()

    color: "#cc000000"
    onVisibleChanged: if (visible) keepButton.forceActiveFocus(Qt.TabFocusReason)
    Keys.onEscapePressed: root.kept()

    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
    }
    Rectangle {
        property string def: "quit"
        anchors.centerIn: parent
        width: Math.min(400, parent.width - 24)
        height: content.implicitHeight + 36
        radius: theme.radius
        color: theme.card
        border.width: 1
        border.color: theme.border

        Column {
            id: content
            x: 20
            y: 18
            width: parent.width - 40
            spacing: 12

            Text {
                property string def: "quit"
                width: parent.width
                wrapMode: Text.Wrap
                text: qsTr("Stop auto save and quit?")
                color: theme.ink
                font.pixelSize: 17
                font.weight: Font.DemiBold
            }
            Text {
                property string def: "quit"
                width: parent.width
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                text: backend.autoSave.progressText
                color: theme.ink
                font.pixelSize: 14
            }
            Flow {
                property string def: "quit"
                width: parent.width
                spacing: 8
                ViewButton {
                    id: keepButton
                    objectName: "keepButton"
                    def: "quit.keep"
                    primary: true
                    text: qsTr("Keep saving")
                    onClicked: root.kept()
                }
                ViewButton {
                    objectName: "quitButton"
                    def: "quit.quit"
                    text: qsTr("Stop and quit")
                    onClicked: root.quit()
                }
            }
        }
    }
}
