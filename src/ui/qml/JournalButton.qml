import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Basic as Basic

Basic.Button {
    id: control
    property bool compact: false
    property bool quiet: false
    property bool destructive: false
    hoverEnabled: true
    leftPadding: compact ? 7 : 12
    rightPadding: leftPadding
    topPadding: 0
    bottomPadding: 0
    implicitWidth: Math.max(compact ? 25 : 54, implicitContentWidth + leftPadding + rightPadding)
    implicitHeight: compact ? 24 : 33

    JournalPalette { id: theme }

    contentItem: Text {
        text: control.text
        textFormat: Text.PlainText
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
        color: !control.enabled ? theme.faint
            : control.destructive || control.highlighted ? theme.paper
            : control.quiet ? theme.muted : theme.blue
        font.family: theme.face
        font.pixelSize: control.compact ? 12 : 13
        font.weight: control.highlighted || control.destructive ? Font.DemiBold : Font.Normal
    }

    background: Rectangle {
        radius: control.compact ? 5 : 7
        color: !control.enabled ? (control.quiet ? "transparent" : theme.tint)
            : control.destructive ? (control.down ? theme.dangerPress : theme.danger)
            : control.highlighted ? (control.down || control.hovered ? theme.bluePress : theme.blue)
            : control.hovered || control.down ? theme.blueWash
            : control.quiet ? "transparent" : theme.tint
        border.width: control.visualFocus ? 2 : 1
        border.color: control.visualFocus ? theme.blue
            : control.quiet || control.highlighted || control.destructive ? "transparent" : theme.rule
        Rectangle {
            anchors.fill: parent
            anchors.margins: 2
            visible: control.visualFocus && (control.highlighted || control.destructive)
            radius: Math.max(2, parent.radius - 2)
            border.width: 1
            border.color: theme.paper
            color: "transparent"
        }
    }
}
