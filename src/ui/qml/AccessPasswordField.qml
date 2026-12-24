import QtQuick
import QtQuick.Controls.Basic as Basic

Basic.TextField {
    id: field
    JournalPalette { id: theme }
    implicitHeight: 35
    leftPadding: 10
    rightPadding: 10
    font.family: theme.face
    font.pixelSize: 13
    color: theme.ink
    placeholderTextColor: theme.muted
    echoMode: TextInput.Password
    maximumLength: 256
    background: Rectangle {
        radius: 6
        color: theme.tint
        border.color: field.activeFocus ? theme.blue : theme.rule
        border.width: field.activeFocus ? 2 : 1
    }
}
