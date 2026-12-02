import QtQuick

// The definition of whatever is under the pointer. It keeps clear of the thing
// it explains and inside the window.
Rectangle {
    id: card

    property bool guideIgnore: true
    // Over the plot and the table people are reading values; everywhere else
    // they are asking what something means.
    readonly property bool readingFirst: ["trace", "plot.above", "plot.below", "peak", "point"].includes(guide.key)
    readonly property real room: 8
    readonly property rect anchorRect: guide.anchor
    readonly property point at: guide.pointer

    function inside(value, size, limit) {
        return Math.max(room, Math.min(value, limit - size - room))
    }

    // Tries the natural places in turn and takes the first that fits. The last
    // one, beside the pointer, always does where the card is no wider than half
    // the window. In a window too narrow for that it goes above or below.
    readonly property point place: {
        const W = parent ? parent.width : 0, H = parent ? parent.height : 0
        const a = anchorRect
        const below = Qt.point(inside(at.x - 24, width, W), a.y + a.height + 8)
        const above = Qt.point(inside(at.x - 24, width, W), a.y - height - 8)
        const after = Qt.point(a.x + a.width + 10, inside(a.y - 4, height, H))
        const before = Qt.point(a.x - width - 10, inside(a.y - 4, height, H))
        const places = guide.atPointer ? [Qt.point(at.x + 20, at.y + 22), Qt.point(at.x - width - 16, at.y + 22),
                                          Qt.point(at.x + 20, at.y - height - 14), Qt.point(at.x - width - 16, at.y - height - 14)]
                     : guide.beside ? [after, before, below, above] : [below, above, after, before]
        for (const p of places)
            if (p.x >= room && p.y >= room && p.x + width + room <= W && p.y + height + room <= H)
                return p
        if (narrow) {
            const under = at.y + 22 + height + room <= H
            return Qt.point(inside(at.x - width / 2, width, W), under ? at.y + 22 : inside(at.y - height - 14, height, H))
        }
        return Qt.point(at.x + 20 + width + room <= W ? at.x + 20 : inside(at.x - width - 16, width, W),
                        inside(at.y + 22, height, H))
    }

    visible: guide.shown
    enabled: false
    x: Math.round(place.x)
    y: Math.round(place.y)
    z: 10000000
    readonly property bool narrow: parent !== null && parent.width < 560
    width: Math.min(370, !parent ? 370 : narrow ? parent.width - 2 * room : Math.floor(parent.width / 2) - 28)
    height: words.implicitHeight + 24
    radius: theme.radius
    color: theme.card
    border.width: 1
    border.color: theme.border

    Column {
        id: words
        x: 14
        y: 12
        width: parent.width - 28
        spacing: 6

        Text {
            objectName: "cardTerm"
            width: parent.width
            text: guide.term
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            color: theme.ink
            font.pixelSize: 16
            font.weight: Font.DemiBold
        }
        Item {
            visible: card.readingFirst && guide.now.length > 0
            width: parent.width
            height: nowText1.height

            // A short stroke in the trace color marks it as a live reading.
            Rectangle {
                width: 3
                height: parent.height
                color: theme.trace
            }
            Text {
                id: nowText1
                objectName: parent.visible ? "cardNow" : ""
                x: 11
                width: parent.width - 11
                text: guide.now
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: theme.ink
                font.pixelSize: 14
                font.weight: Font.DemiBold
            }
        }
        Text {
            objectName: "cardText"
            width: parent.width
            text: guide.text
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            lineHeight: 1.12
            color: theme.ink
            font.pixelSize: 14
        }
        Item {
            visible: !card.readingFirst && guide.now.length > 0
            width: parent.width
            height: nowText2.height

            // A short stroke in the trace color marks it as a live reading.
            Rectangle {
                width: 3
                height: parent.height
                color: theme.trace
            }
            Text {
                id: nowText2
                objectName: parent.visible ? "cardNow" : ""
                x: 11
                width: parent.width - 11
                text: guide.now
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: theme.ink
                font.pixelSize: 14
                font.weight: Font.DemiBold
            }
        }
    }
}
