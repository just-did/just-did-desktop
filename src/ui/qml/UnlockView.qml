import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: root
    objectName: "unlockView"
    JournalPalette { id: theme }
    Rectangle {
        anchors.centerIn: parent
        width: Math.min(parent.width - 40, 388)
        height: form.implicitHeight + 48
        radius: 12; color: theme.paper; border.color: theme.rule
        ColumnLayout {
            id: form
            anchors.left: parent.left; anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            anchors.margins: 24; spacing: 12
            Label { text: qsTr("JustDid 已锁定"); color: theme.ink; font.family: theme.face; font.pixelSize: 23; font.bold: true }
            Label { text: qsTr("解锁后继续查看和记录日记。"); color: theme.muted }
            JournalButton {
                objectName: "helloUnlock"
                visible: appAccess.canHello; enabled: !appAccess.busy
                highlighted: true; Layout.fillWidth: true
                text: appAccess.busy ? qsTr("正在验证…") : qsTr("使用 Windows Hello 解锁")
                onClicked: appAccess.requestHello()
            }
            AccessPasswordField {
                id: pwd; objectName: "unlockPassword"
                Layout.fillWidth: true; enabled: !appAccess.busy
                placeholderText: qsTr("应用密码"); echoMode: TextInput.Password; maximumLength: 256
                Accessible.name: placeholderText
                onAccepted: submit.click()
            }
            JournalButton {
                id: submit; objectName: "passwordUnlock"
                Layout.fillWidth: true; enabled: !appAccess.busy && pwd.length > 0
                highlighted: !appAccess.canHello; text: qsTr("用应用密码解锁")
                onClicked: { const p = pwd.text; pwd.clear(); appAccess.unlock(p) }
            }
            Label {
                Layout.fillWidth: true; visible: text.length > 0
                text: appAccess.message; textFormat: Text.PlainText
                color: theme.warning; wrapMode: Text.Wrap
            }
        }
    }
    Component.onCompleted: pwd.forceActiveFocus()
}
