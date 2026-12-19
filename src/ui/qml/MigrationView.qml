import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts

Item {
    id: root
    required property var controller
    property bool askingCancel: false
    property bool choosingNetwork: false
    property var networks: []
    readonly property bool serviceRunning: !!controller && controller.serviceRunning
    readonly property bool migrationLocked: !!controller && controller.locked
    readonly property bool activationFailed: !!controller && controller.activationFailed
    readonly property string statusMessage: controller ? controller.message : ""
    readonly property var previewData: controller ? controller.preview : ({})
    readonly property string phase: controller ? controller.state : ""
    readonly property bool busy: phase === "EXPORTING" || phase === "VERIFYING"
    readonly property bool committing: phase === "COMMITTING"
    readonly property bool hasQr: !!controller && controller.qrImage !== ""
    readonly property bool awaitingPhone: phase === "WAITING_PHONE"
        || phase === "RECEIVING" || phase === "PREVIEW_READY" || phase === "EXPORT_DELIVERED"
        || phase === "COMPLETED" || (phase === "FAILED" && migrationLocked)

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

    objectName: "migrationPopup"
    function resetPage() { askingCancel = false; choosingNetwork = false }

    JournalPalette { id: theme }

    ScrollView {
        id: scroll
        anchors.fill: parent
        contentWidth: availableWidth
        clip: true
        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

        ColumnLayout {
            width: scroll.availableWidth
            spacing: 10

            Label {

                font.family: theme.face
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.bold: true
                color: theme.ink
                text: root.statusTitle()
            }
            Label {
                font.family: theme.face
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                visible: root.statusMessage !== ""
                text: root.statusMessage
                color: root.phase === "FAILED" ? theme.danger : theme.muted
            }
            Label {
                font.family: theme.face
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                visible: root.migrationLocked
                color: theme.warning
                text: qsTr("迁移期间可查看日记，不能记事、清理或提交同步。关闭窗口不会取消任务。")
            }

            RowLayout {
                Layout.fillWidth: true
                visible: !root.migrationLocked && !root.busy && !root.committing && !root.serviceRunning
                JournalButton {
                    Layout.fillWidth: true
                    text: qsTr("导出到手机")
                    onClicked: root.controller.startExport()
                }
                JournalButton {
                    Layout.fillWidth: true
                    text: qsTr("从手机接收")
                    onClicked: root.controller.startImport()
                }
            }

            ProgressBar {
                Layout.fillWidth: true
                indeterminate: visible
                visible: root.busy || (root.committing && !root.activationFailed)
            }

            ColumnLayout {
                Layout.fillWidth: true
                visible: root.awaitingPhone && !root.busy && !root.committing
                spacing: 6

                Label {
                    font.family: theme.face
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    textFormat: Text.PlainText
                    text: (root.serviceRunning ? qsTr("迁移服务：运行中") : qsTr("迁移服务：已停止"))
                        + (root.controller.networkLabel ? "  ·  " + root.controller.networkLabel : "")
                    color: theme.muted
                }
                RowLayout {
                    Layout.fillWidth: true
                    JournalButton {
                        objectName: "migrationSwitchNetwork"
                        text: qsTr("切换网卡")
                        onClicked: {
                            root.choosingNetwork = root.controller.requestNetworkSelection()
                            if (root.choosingNetwork)
                                root.networks = root.controller.availableNetworks()
                        }
                    }
                    JournalButton {
                        objectName: "migrationToggleService"
                        text: root.serviceRunning ? qsTr("停止服务") : qsTr("启动服务")
                        onClicked: {
                            root.choosingNetwork = false
                            if (root.serviceRunning)
                                root.controller.stopService()
                            else
                                root.controller.renewPairing()
                        }
                    }
                }
                RowLayout {
                    Layout.fillWidth: true
                    visible: root.choosingNetwork && !root.serviceRunning
                    Basic.ComboBox {
                        id: networkChoice
                        objectName: "migrationNetworkChoice"
                        Layout.fillWidth: true
                        model: root.networks
                        textRole: "label"
                    }
                    JournalButton {
                        objectName: "migrationApplyNetwork"
                        text: qsTr("使用这张网卡")
                        enabled: networkChoice.currentIndex >= 0
                        onClicked: {
                            const nic = root.networks[networkChoice.currentIndex]
                            if (nic && root.controller.selectNetwork(nic.interfaceName, nic.address))
                                root.choosingNetwork = false
                        }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                visible: root.hasQr
                spacing: 12

                Rectangle {
                    Layout.preferredWidth: 157
                    Layout.preferredHeight: 157
                    color: theme.paper
                    border.color: theme.rule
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
                    font.family: theme.face
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTr("用手机的「迁移中转」扫码。换网络或断线后可重新扫码继续。")
                    color: theme.muted
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                visible: root.phase === "PREVIEW_READY" || root.phase === "COMPLETED"
                spacing: 6
                Label {
                    font.family: theme.face
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTr("原有 %1 条，新增 %2 条，合并后共 %3 条")
                        .arg(root.previewData.existing ?? 0)
                        .arg(root.previewData.added ?? 0)
                        .arg(root.previewData.total ?? 0)
                    color: theme.ink
                }
                Label {
                    font.family: theme.face
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    visible: root.phase === "PREVIEW_READY"
                    text: qsTr("涉及 %1 天。确认前不会改动正在使用的数据。")
                        .arg(root.previewData.affectedDays ?? 0)
                    color: theme.muted
                }
                Label {
                    font.family: theme.face
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    visible: root.phase === "PREVIEW_READY"
                        && (root.previewData.overlappingBatches ?? 0) > 0
                    text: qsTr("检测到 %1 个重叠同步批次。不会据此删除日记。")
                        .arg(root.previewData.overlappingBatches ?? 0)
                    color: theme.warning
                }
            }

            RowLayout {
                Layout.fillWidth: true
                visible: root.awaitingPhone || root.migrationLocked
                JournalButton {
                    visible: root.awaitingPhone && root.serviceRunning
                    text: qsTr("刷新二维码")
                    onClicked: root.controller.renewPairing()
                }
                Item { Layout.fillWidth: true }
                JournalButton {
                    visible: root.migrationLocked && !root.busy && !root.committing
                    text: qsTr("取消迁移")
                    onClicked: root.askingCancel = true
                }
                JournalButton {
                    visible: root.phase === "PREVIEW_READY" || root.activationFailed
                    enabled: !root.askingCancel
                    highlighted: true
                    text: root.activationFailed ? qsTr("重试启用") : qsTr("合并并启用")
                    onClicked: root.controller.confirmImport()
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                visible: root.askingCancel && root.migrationLocked
                    && !root.busy && !root.committing
                Label {
                    font.family: theme.face
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTr("取消本次迁移？原有日记会保留。")
                    color: theme.warning
                }
                RowLayout {
                    JournalButton {
                        text: qsTr("继续迁移")
                        onClicked: root.askingCancel = false
                    }
                    JournalButton {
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
