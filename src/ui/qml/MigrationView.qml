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
    property string networkNotice: ""
    property bool networkNoticeWarning: false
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
    function resetPage() {
        askingCancel = false
        choosingNetwork = false
        networkNotice = ""
    }

    function showNetworkNotice(warning) {
        networkNotice = root.statusMessage
        networkNoticeWarning = warning
    }

    onStatusMessageChanged: {
        if (networkNotice !== statusMessage)
            networkNotice = ""
    }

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
                visible: root.statusMessage !== "" && root.statusMessage !== root.networkNotice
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


            Rectangle {
                Layout.fillWidth: true
                visible: root.awaitingPhone && !root.busy && !root.committing
                implicitHeight: networkPanel.implicitHeight + 20
                radius: 8
                color: theme.tint
                border.color: theme.rule

                ColumnLayout {
                    id: networkPanel
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 10
                    spacing: 7

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Label {
                            Layout.fillWidth: true
                            text: qsTr("网络连接")
                            font.family: theme.face
                            font.pixelSize: 13
                            font.weight: Font.DemiBold
                            color: theme.ink
                        }
                        Rectangle {
                            implicitWidth: serviceBadge.implicitWidth + 14
                            implicitHeight: 22
                            radius: 5
                            color: root.serviceRunning ? theme.blueWash : theme.paper
                            border.color: root.serviceRunning ? theme.blueWash : theme.rule
                            Label {
                                id: serviceBadge
                                anchors.centerIn: parent
                                text: root.serviceRunning ? qsTr("运行中") : qsTr("已停止")
                                font.family: theme.face
                                font.pixelSize: 11
                                color: root.serviceRunning ? theme.bluePress : theme.muted
                            }
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        text: !root.controller || !root.controller.networkLabel ? qsTr("未选网卡，将使用自动选择的局域网地址")
                            : root.controller.networkLabel
                        textFormat: Text.PlainText
                        wrapMode: Text.WrapAnywhere
                        color: theme.muted
                        font.family: theme.face
                        font.pixelSize: 12
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        Item { Layout.fillWidth: true }
                        JournalButton {
                            objectName: "migrationSwitchNetwork"
                            text: qsTr("切换网卡")
                            quiet: true
                            onClicked: {
                                if (root.choosingNetwork) {
                                    root.choosingNetwork = false
                                } else {
                                    root.choosingNetwork = root.controller.requestNetworkSelection()
                                    if (root.choosingNetwork) {
                                        root.networks = root.controller.availableNetworks()
                                        root.networkNotice = ""
                                    } else {
                                        root.showNetworkNotice(true)
                                    }
                                }
                            }
                        }
                        JournalButton {
                            objectName: "migrationToggleService"
                            text: root.serviceRunning ? qsTr("停止服务") : qsTr("启动服务")
                            highlighted: !root.serviceRunning
                            onClicked: {
                                root.choosingNetwork = false
                                const wasRunning = root.serviceRunning
                                if (wasRunning)
                                    root.controller.stopService()
                                else
                                    root.controller.renewPairing()
                                root.showNetworkNotice(wasRunning === root.serviceRunning)
                            }
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        visible: root.networkNotice !== ""
                        wrapMode: Text.Wrap
                        textFormat: Text.PlainText
                        text: root.networkNotice
                        color: root.networkNoticeWarning ? theme.warning : theme.muted
                        font.family: theme.face
                        font.pixelSize: 12
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        visible: root.choosingNetwork && !root.serviceRunning
                        spacing: 4
                        Label {
                            Layout.fillWidth: true
                            text: qsTr("选择手机可以访问的网卡")
                            wrapMode: Text.Wrap
                            font.family: theme.face
                            font.pixelSize: 12
                            color: theme.muted
                        }
                        Repeater {
                            model: root.networks
                            Basic.ItemDelegate {
                                id: networkOption
                                required property var modelData
                                objectName: "migrationNetworkOption-" + modelData.interfaceName
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                implicitHeight: 36
                                leftPadding: 9
                                rightPadding: 9
                                hoverEnabled: true
                                text: modelData.label
                                highlighted: !!root.controller && modelData.label === root.controller.networkLabel
                                contentItem: RowLayout {
                                    spacing: 8
                                    Label {
                                        Layout.fillWidth: true
                                        text: {
                                            const label = networkOption.modelData.label
                                            const suffix = " · " + networkOption.modelData.address
                                            return label.endsWith(suffix) ? label.slice(0, -suffix.length) : label
                                        }
                                        textFormat: Text.PlainText
                                        elide: Text.ElideRight
                                        color: theme.ink
                                        font.family: theme.face
                                        font.pixelSize: 12
                                    }
                                    Label {
                                        text: networkOption.modelData.address
                                        textFormat: Text.PlainText
                                        color: theme.muted
                                        font.family: theme.face
                                        font.pixelSize: 12
                                    }
                                }
                                background: Rectangle {
                                    radius: 6
                                    color: networkOption.highlighted || networkOption.hovered ? theme.blueWash : theme.paper
                                    border.color: networkOption.visualFocus ? theme.blue : theme.rule
                                    border.width: networkOption.visualFocus ? 2 : 1
                                }
                                onClicked: {
                                    const accepted = root.controller.selectNetwork(modelData.interfaceName, modelData.address)
                                    if (accepted)
                                        root.choosingNetwork = false
                                    root.showNetworkNotice(!accepted)
                                }
                            }
                        }
                    }
                }
            }

            Rectangle {
                Layout.fillWidth: true
                visible: root.hasQr
                implicitHeight: scanPanel.implicitHeight + 20
                radius: 8
                color: theme.paper
                border.color: theme.rule

                GridLayout {
                    id: scanPanel
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: 10
                    columns: width >= 320 ? 2 : 1
                    columnSpacing: 12
                    rowSpacing: 7

                    Rectangle {
                        Layout.preferredWidth: 157
                        Layout.preferredHeight: 157
                        Layout.alignment: Qt.AlignHCenter | Qt.AlignVCenter
                        color: theme.paper
                        border.color: theme.rule
                        radius: 6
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
                    ColumnLayout {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        Layout.alignment: Qt.AlignVCenter
                        spacing: 5
                        Label {
                            Layout.fillWidth: true
                            font.family: theme.face
                            font.pixelSize: 13
                            font.weight: Font.DemiBold
                            color: theme.ink
                            wrapMode: Text.Wrap
                            text: root.phase === "COMPLETED" ? qsTr("扫码确认完成") : qsTr("用手机扫码")
                        }
                        Label {
                            Layout.fillWidth: true
                            font.family: theme.face
                            font.pixelSize: 12
                            wrapMode: Text.Wrap
                            text: root.phase === "COMPLETED" ? qsTr("在手机的迁移页面扫描回执码。")
                                : qsTr("在手机 JustDid 的数据迁移页面扫描这个二维码。")
                            color: theme.muted
                        }
                        JournalButton {
                            visible: root.awaitingPhone && root.serviceRunning
                            quiet: true
                            compact: true
                            text: qsTr("刷新二维码")
                            onClicked: root.controller.renewPairing()
                        }
                    }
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
                        + qsTr(" \u91cd\u53e0\u65e5\u671f %1 \u5929\u3002").arg(root.previewData.overlappingDays ?? 0)
                    color: theme.muted
                }
                Label {
                    font.family: theme.face
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    visible: root.phase === "PREVIEW_READY"
                    textFormat: Text.PlainText
                    text: qsTr("本机仅能根据保留的回执识别已导入的包。若曾清理迁移历史，同一备份或迁移数据可能再次合并，请在确认前核对预计条数。")
                    color: theme.warning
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
