import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts

ScrollView {
    id: root
    objectName: "accessSettings"
    contentWidth: availableWidth; clip: true
    property string mode: ""
    property string notice: ""
    property bool useHello: false
    function reset() {
        if (mode !== "") appAccess.cancelProtectionVerification()
        oldPwd.clear(); newPwd.clear(); again.clear()
        useHello = false; mode = ""; notice = ""
    }
    onVisibleChanged: if (!visible) reset()
    Component.onDestruction: {
        if (mode !== "" && appAccess) appAccess.cancelProtectionVerification()
    }
    Connections {
        target: appAccess
        function onPasswordChangeFinished(success) {
            if (!root.visible || root.mode !== "change") return
            if (success) {
                root.reset()
                root.notice = qsTr("密码已更新。")
            } else {
                root.notice = appAccess.message
            }
        }
        function onProtectionDisabledFinished(success) {
            if (!root.visible || root.mode !== "disable") return
            if (success) {
                root.reset()
                root.notice = qsTr("访问保护已关闭。")
            } else {
                root.notice = appAccess.message
            }
        }
        function onChanged() {
            if (!appAccess.canHello && !appAccess.busy) root.useHello = false
        }
    }
    JournalPalette { id: theme }
    ColumnLayout {
        width: root.availableWidth; spacing: 8
        Label {
            Layout.fillWidth: true; wrapMode: Text.Wrap
            text: appAccess.enabled ? qsTr("访问保护已开启") : qsTr("访问保护未开启")
            color: theme.ink; font.bold: true; font.pixelSize: 16
        }
        Label {
            Layout.fillWidth: true; wrapMode: Text.Wrap; color: theme.muted
            text: qsTr("只锁定应用界面，不加密日报。已启动的手机同步不会中断。")
        }
        Label {
            visible: appAccess.enabled; Layout.fillWidth: true; wrapMode: Text.Wrap; color: theme.muted
            text: appAccess.canHello ? qsTr("解锁方式：Windows Hello 或应用密码") : qsTr("解锁方式：应用密码（当前应用会话无法使用 Windows Hello）")
        }
        RowLayout {
            visible: appAccess.enabled && root.mode === ""
            Label { text: qsTr("无操作后锁定"); color: theme.ink }
            Basic.ComboBox {
                palette.buttonText: theme.ink
                palette.button: theme.tint
                objectName: "accessIdleMinutes"
                readonly property var values: [1, 5, 10, 30, 0]
                model: [qsTr("1 分钟"),qsTr("5 分钟"),qsTr("10 分钟"),qsTr("30 分钟"),qsTr("不自动锁定")]
                currentIndex: values.indexOf(appAccess.minutes)
                onActivated: i => { appAccess.setMinutes(values[i]); currentIndex = Qt.binding(() => values.indexOf(appAccess.minutes)) }
            }
        }
        RowLayout {
            visible: appAccess.enabled && root.mode === ""
            JournalButton { objectName: "changeAppPassword"; text: qsTr("修改密码"); onClicked: {root.reset(); root.mode="change";oldPwd.forceActiveFocus()} }
            JournalButton { objectName: "disableAccess"; quiet: true; text: qsTr("关闭保护"); onClicked: {root.reset(); root.mode="disable";oldPwd.forceActiveFocus()} }
        }
        Label {
            visible: !appAccess.enabled; Layout.fillWidth: true; wrapMode: Text.Wrap; color: theme.muted
            text: qsTr("请先设置至少 6 位的应用密码。此密码可用于备用解锁和验证安全操作，请妥善保存。")
        }
        Label {
            visible: root.mode === "disable"; Layout.fillWidth: true; wrapMode: Text.Wrap
            color: theme.muted
            text: qsTr("关闭后，下次启动应用不再要求身份验证。")
        }
        RowLayout {
            visible: (root.mode === "change" || root.mode === "disable") && appAccess.canHello
            Label { text: qsTr("验证方式"); color: theme.ink }
            JournalButton {
                objectName: root.mode === "disable" ? "disableByPassword" : "passwordChangeByPassword"
                compact: true; highlighted: !root.useHello; enabled: !appAccess.busy
                text: qsTr("原密码")
                onClicked: { root.useHello=false; root.notice=""; oldPwd.forceActiveFocus() }
            }
            JournalButton {
                objectName: root.mode === "disable" ? "disableByHello" : "passwordChangeByHello"
                compact: true; highlighted: root.useHello; enabled: !appAccess.busy
                text: qsTr("Windows Hello")
                onClicked: { root.useHello=true; root.notice=""; oldPwd.clear(); if (root.mode === "change") newPwd.forceActiveFocus(); else saveButton.forceActiveFocus() }
            }
        }
        AccessPasswordField {
            id: oldPwd; objectName: "currentAppPassword"; Layout.fillWidth: true
            visible: appAccess.enabled && root.mode !== "" && !root.useHello
            enabled: !appAccess.busy
            echoMode: TextInput.Password; maximumLength: 256; placeholderText: qsTr("当前应用密码")
        }
        AccessPasswordField {
            id: newPwd; objectName: "newAppPassword"; Layout.fillWidth: true
            visible: !appAccess.enabled || root.mode === "change"
            enabled: !appAccess.busy
            echoMode: TextInput.Password; maximumLength: 256; placeholderText: qsTr("新应用密码（至少 6 位）")
        }
        AccessPasswordField {
            id: again; objectName: "confirmAppPassword"; Layout.fillWidth: true; visible: newPwd.visible
            enabled: !appAccess.busy
            echoMode: TextInput.Password; maximumLength: 256; placeholderText: qsTr("再次输入新密码")
        }
        RowLayout {
            visible: !appAccess.enabled || root.mode !== ""
            JournalButton {
                id: saveButton
                objectName: "saveAccessSettings"; highlighted: true
                enabled: !appAccess.busy
                text: appAccess.busy ? qsTr("正在验证…") : !appAccess.enabled ? qsTr("开启访问保护") :
                    root.mode === "change" ? (root.useHello ? qsTr("验证并修改密码") : qsTr("保存新密码")) : qsTr("验证并关闭保护")
                onClicked: {
                    const wasEnabled=appAccess.enabled
                    const mode=root.mode
                    if (mode === "change" && root.useHello) {
                        root.notice = ""
                        if (!appAccess.changePasswordWithHello(newPwd.text, again.text))
                            root.notice = appAccess.message
                        return
                    }
                    if (mode === "disable" && root.useHello) {
                        root.notice = ""
                        if (!appAccess.disableProtectionWithHello())
                            root.notice = appAccess.message
                        return
                    }
                    const ok=!wasEnabled ? appAccess.enableProtection(newPwd.text, again.text)
                           : mode === "change" ? appAccess.changePassword(oldPwd.text,newPwd.text,again.text)
                           : appAccess.disableProtection(oldPwd.text)
                    if(ok) {
                        root.reset()
                        root.notice=!wasEnabled ? qsTr("已开启，可用顶部的「锁定」试一下。") : mode==="change" ? qsTr("密码已更新。") : qsTr("访问保护已关闭。")
                    } else { root.notice=appAccess.message; oldPwd.clear() }
                }
            }
            JournalButton { quiet: true; visible: appAccess.enabled; text: qsTr("取消"); onClicked: root.reset() }
        }
        Label { Layout.fillWidth: true; visible: text!==""; text:root.notice; wrapMode:Text.Wrap; color:theme.muted }
    }
}
