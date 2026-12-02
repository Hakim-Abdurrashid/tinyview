import QtQuick
import QtQuick.Controls

// A drop-down list. Rows can carry a second, quieter text at their end.
ComboBox {
    id: control

    property string def
    property var defArg
    property var rowDef: function (row) { return control.def }
    property var rowArg: function (row) { return undefined }
    property var rowEnd: function (row) { return "" }
    property string endDef: ""
    property int popupWidth: control.width

    implicitHeight: 36
    topPadding: 0
    bottomPadding: 0
    leftPadding: 10
    rightPadding: 24
    topInset: 0
    bottomInset: 0
    font.pixelSize: 16
    focusPolicy: Qt.StrongFocus
    opacity: enabled ? 1 : 0.5
    onEnabledChanged: if (!enabled) popup.close()

    contentItem: Text {
        text: control.displayText
        color: theme.ink
        font: control.font
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }

    indicator: Text {
        x: control.width - width - 10
        y: (control.height - height) / 2
        text: "▾"
        color: theme.muted
        font.pixelSize: 14
    }

    background: Rectangle {
        radius: theme.radius
        color: theme.control
        border.width: control.activeFocus || control.popup.visible ? 2 : 1
        border.color: control.activeFocus || control.popup.visible ? theme.accent : theme.border
    }

    delegate: ItemDelegate {
        id: row

        required property var model
        required property int index
        readonly property var entry: control.model[index]
        property string def: control.rowDef(index)
        property var defArg: control.rowArg(index)
        property bool guideBeside: true

        width: control.popupWidth - 2
        implicitHeight: 32
        padding: 0
        highlighted: control.highlightedIndex === index

        contentItem: Item {
            Text {
                id: rowLabel
                x: 12
                anchors.verticalCenter: parent.verticalCenter
                text: control.textRole ? row.entry[control.textRole] : row.entry
                color: theme.ink
                font.pixelSize: 15
                font.weight: control.currentIndex === row.index ? Font.DemiBold : Font.Normal
            }
            Text {
                property string def: text.length > 0 ? control.endDef : ""
                property var defArg: row.defArg
                property bool guideBeside: true
                anchors.right: parent.right
                anchors.rightMargin: 12
                anchors.verticalCenter: parent.verticalCenter
                text: control.rowEnd(row.index)
                color: theme.muted
                font.pixelSize: 13
            }
        }
        background: Rectangle {
            color: row.highlighted ? theme.control : "transparent"
            Rectangle {
                visible: control.currentIndex === row.index
                width: 3
                height: parent.height
                color: theme.accent
            }
        }
    }

    popup: Popup {
        id: list

        y: control.height + 4
        width: control.popupWidth
        padding: 1
        margins: 4 // keeps it inside the window
        implicitHeight: Math.min(contentItem.implicitHeight + 2, (control.Window.height || 400) - 8)

        contentItem: ListView {
            property string def: control.def
            clip: true
            implicitHeight: contentHeight
            model: control.popup.visible ? control.delegateModel : null
            currentIndex: control.highlightedIndex
            boundsBehavior: Flickable.StopAtBounds
        }
        background: Rectangle {
            property string def: control.def
            radius: theme.radius
            color: theme.card
            border.width: 1
            border.color: theme.border
        }
    }
}
