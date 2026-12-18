import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Popup {
    id: root
    required property var controller
    property bool askingCancel: false
    readonly property string phase: controller.state
    readonly property bool busy: phase === "EXPORTING" || phase === "VERIFYING"
    readonly property bool committing: phase === "COMMITTING"
    readonly property bool hasQr: controller.qrImage !== ""
    readonly property bool awaitingPhone: phase === "WAITING_PHONE"
        || phase === "RECEIVING" || phase === "PREVIEW_READY" || phase === "EXPORT_DELIVERED"
        || phase === "COMPLETED" || (phase === "FAILED" && controller.locked)

    function statusTitle() {
        switch (phase) {
        case "EXPORTING": return qsTr("正在准备导出包")
        case "WAITING_PHONE": return qsTr("等待手机下载")
        case "EXPORT_DELIVERED": return qsTr("手机已保存导出包")
        case "RECEIVING": return qsTr("等待手机上传")
        case "VERIFYING": return qsTr("正在校验并生成预览")
        case "PREVIEW_READY": return qsTr("合并预览已就绪")
        case "COMMITTING": return qsTr("正在提交合并")
        case "COMPLETED": return qsTr("迁移已完成")
        case "FAILED": return qsTr("迁移需要处理")
        default: return qsTr("选择这台电脑的角色")
        }
    }

    anchors.centerIn: parent
    width: Math.min(444, parent.width - 24)
    height: Math.min(386, parent.height - 24)
    padding: 16
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape
    onClosed: askingCancel = false

    background: Rectangle {
        color: "#ffffff"
        border.color: "#d8e2ee"
        radius: 10
    }

    contentItem: ColumnLayout {
        spacing: 11
        RowLayout {
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                text: qsTr("数据迁移")
                color: "#16283b"
                font.pixelSize: 18
                font.bold: true
            }
            ToolButton {
                text: qsTr("关闭")
                Accessible.name: qsTr("关闭迁移窗口，不取消任务")
                onClicked: root.close()
            }
        }

        ScrollView {
            id: scroll
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentWidth: availableWidth
            clip: true
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

            ColumnLayout {
                width: scroll.availableWidth
                spacing: 10

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    font.bold: true
                    color: "#203852"
                    text: root.statusTitle()
                }
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    textFormat: Text.PlainText
                    visible: root.controller.message !== ""
                    text: root.controller.message
                    color: root.phase === "FAILED" ? "#a03530" : "#516479"
                }
                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    visible: root.controller.locked
                    color: "#815712"
                    text: qsTr("迁移期间可查看日记，不能记事、清理或提交同步。关闭窗口不会取消任务。")
                }

                RowLayout {
                    Layout.fillWidth: true
                    visible: !root.controller.locked && !root.busy && !root.committing
                    Button {
                        Layout.fillWidth: true
                        text: qsTr("导出到手机")
                        onClicked: root.controller.startExport()
                    }
                    Button {
                        Layout.fillWidth: true
                        text: qsTr("从手机接收")
                        onClicked: root.controller.startImport()
                    }
                }

                ProgressBar {
                    Layout.fillWidth: true
                    indeterminate: visible
                    visible: root.busy || (root.committing && !root.controller.activationFailed)
                }

                RowLayout {
                    Layout.fillWidth: true
                    visible: root.hasQr
                    spacing: 12

                    Rectangle {
                        Layout.preferredWidth: 146
                        Layout.preferredHeight: 146
                        color: "#ffffff"
                        border.color: "#d8e2ee"
                        radius: 4
                        Image {
                            anchors.fill: parent
                            anchors.margins: 6
                            source: root.hasQr ? root.controller.qrImage : ""
                            fillMode: Image.PreserveAspectFit
                            smooth: false
                            cache: false
                            Accessible.name: qsTr("数据迁移二维码")
                        }
                    }
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: qsTr("用手机的「迁移中转」扫码。换网络或断线后可重新扫码继续。")
                        color: "#516479"
                    }
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    visible: root.phase === "PREVIEW_READY" || root.phase === "COMPLETED"
                    spacing: 6
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: qsTr("原有 %1 条，新增 %2 条，合并后共 %3 条")
                            .arg(root.controller.preview.existing ?? 0)
                            .arg(root.controller.preview.added ?? 0)
                            .arg(root.controller.preview.total ?? 0)
                        color: "#203852"
                    }
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        visible: root.phase === "PREVIEW_READY"
                        text: qsTr("涉及 %1 天。确认前不会改动正在使用的数据。")
                            .arg(root.controller.preview.affectedDays ?? 0)
                        color: "#516479"
                    }
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        visible: root.phase === "PREVIEW_READY"
                            && (root.controller.preview.overlappingBatches ?? 0) > 0
                        text: qsTr("检测到 %1 个重叠同步批次。不会据此删除日记。")
                            .arg(root.controller.preview.overlappingBatches ?? 0)
                        color: "#815712"
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    visible: root.awaitingPhone || root.controller.locked
                    Button {
                        visible: root.awaitingPhone
                        text: root.phase === "COMPLETED" ? qsTr("显示回执二维码") : qsTr("重新显示二维码")
                        onClicked: root.controller.renewPairing()
                    }
                    Item { Layout.fillWidth: true }
                    Button {
                        visible: root.controller.locked && !root.busy && !root.committing
                        text: qsTr("取消迁移")
                        onClicked: root.askingCancel = true
                    }
                    Button {
                        visible: root.phase === "PREVIEW_READY" || root.controller.activationFailed
                        enabled: !root.askingCancel
                        highlighted: true
                        text: root.controller.activationFailed ? qsTr("重试启用") : qsTr("合并并启用")
                        onClicked: root.controller.confirmImport()
                    }
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    visible: root.askingCancel && root.controller.locked
                        && !root.busy && !root.committing
                    Label {
                        Layout.fillWidth: true
                        wrapMode: Text.Wrap
                        text: qsTr("取消本次迁移？原有日记会保留。")
                        color: "#815712"
                    }
                    RowLayout {
                        Button {
                            text: qsTr("继续迁移")
                            onClicked: root.askingCancel = false
                        }
                        Button {
                            text: qsTr("确认取消")
                            onClicked: {
                                root.askingCancel = false
                                root.controller.cancel()
                            }
                        }
                    }
                }
            }
        }
    }
}
