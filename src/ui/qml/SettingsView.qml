import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts

Basic.Popup {
    id: root
    objectName: "settingsPopup"

    property var migrationController
    property var backupController
    readonly property bool backupLocked: !!backupController && backupController.locked
    readonly property bool scanLocked: migrationLocked && !backupLocked
    readonly property bool migrationLocked: !!migrationController && migrationController.locked
    property string notice: ""
    property string preferredAction: "migration"
    property string activePage: "overview"
    signal migrationRequested()
    signal storageRequested()
    signal backupRequested()

    modal: true
    focus: true
    closePolicy: Popup.NoAutoClose
    anchors.centerIn: Overlay.overlay
    width: Overlay.overlay ? Math.min(440, Overlay.overlay.width - 24) : 440
    height: Overlay.overlay ? Math.min(420, Overlay.overlay.height - 24) : 420
    padding: 16

    function focusPage() {
        if (activePage !== "overview")
            backButton.forceActiveFocus(Qt.OtherFocusReason)
        else if (preferredAction === "backup" || backupLocked)
            backupButton.forceActiveFocus(Qt.OtherFocusReason)
        else if (preferredAction === "storage" && storageButton.enabled)
            storageButton.forceActiveFocus(Qt.OtherFocusReason)
        else
            migrationButton.forceActiveFocus(Qt.OtherFocusReason)
    }

    function showPage(page) {
        if (page === activePage) return
        if (activePage === "migration") migrationPage.resetPage()
        if (activePage === "storage") storagePage.resetPage()
        notice = ""
        activePage = page
        if (opened) Qt.callLater(root.focusPage)
    }

    onOpened: focusPage()
    onClosed: showPage("overview")
    JournalPalette { id: theme }
    Overlay.modal: Rectangle { color: theme.scrim }
    background: Rectangle {
        color: theme.paper
        radius: 12
        border.color: theme.rule
    }

    contentItem: ColumnLayout {
        Keys.onEscapePressed: event => {
            if (root.activePage === "overview") root.close()
            else root.showPage("overview")
            event.accepted = true
        }
        spacing: 9

        RowLayout {
            Layout.fillWidth: true
            JournalButton {
                id: backButton
                objectName: "dataManagementBackButton"
                visible: root.activePage !== "overview"
                quiet: true
                compact: true
                text: qsTr("← 返回")
                Accessible.name: qsTr("返回数据管理")
                onClicked: root.showPage("overview")
            }
            Label {
                Layout.fillWidth: true
                text: root.activePage === "migration" ? qsTr("数据迁移")
                    : root.activePage === "security" ? qsTr("访问保护")
                    : root.activePage === "backup" ? qsTr("备份与导入")
                    : root.activePage === "storage" ? qsTr("存储管理") : qsTr("数据管理")
                color: theme.ink
                font.family: theme.face
                font.pixelSize: 19
                font.weight: Font.DemiBold
            }
            JournalButton {
                quiet: true
                compact: true
                objectName: "closeSettings"
                text: qsTr("关闭")
                Accessible.name: qsTr("关闭数据管理")
                onClicked: root.close()
            }
        }

        Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: theme.rule }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: root.activePage === "migration" ? 1 : root.activePage === "storage" ? 2 : root.activePage === "backup" ? 3 : root.activePage === "security" ? 4 : 0

            ColumnLayout {
                spacing: 10

                Label {
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    text: qsTr("迁移日记到新电脑，或整理这台电脑上的日记。")
                    color: theme.muted
                    font.family: theme.face
                    font.pixelSize: 13
                }
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: migrationRow.implicitHeight + 18
                    radius: 8
                    color: theme.tint
                    border.color: theme.rule

                    RowLayout {
                        id: migrationRow
                        anchors.fill: parent
                        anchors.margins: 9
                        spacing: 10

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 3
                            Label {
                                Layout.fillWidth: true
                                text: qsTr("数据迁移")
                                color: theme.ink
                                font.family: theme.face
                                font.pixelSize: 14
                                font.weight: Font.DemiBold
                            }
                            Label {
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                text: root.scanLocked ? qsTr("迁移任务进行中，可返回继续。")
                                    : qsTr("通过手机在两台电脑之间迁移日记。")
                                color: root.scanLocked ? theme.warning : theme.muted
                                font.family: theme.face
                                font.pixelSize: 12
                            }
                        }

                        JournalButton {
                            id: migrationButton
                            enabled: !root.backupLocked
                            objectName: "settingsMigrationButton"
                            text: root.scanLocked ? qsTr("继续") : qsTr("进入")
                            Accessible.name: root.scanLocked ? qsTr("继续数据迁移") : qsTr("进入数据迁移")
                            onClicked: root.migrationRequested()
                        }
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: storageRow.implicitHeight + 18
                    radius: 8
                    color: theme.tint
                    border.color: theme.rule

                    RowLayout {
                        id: storageRow
                        anchors.fill: parent
                        anchors.margins: 9
                        spacing: 10

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 3
                            Label {
                                Layout.fillWidth: true
                                text: qsTr("存储管理")
                                color: theme.ink
                                font.family: theme.face
                                font.pixelSize: 14
                                font.weight: Font.DemiBold
                            }
                            Label {
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                text: root.migrationLocked ? qsTr("迁移期间暂不可清理。") : qsTr("按日期查看并清理本机日记。")
                                color: theme.muted
                                font.family: theme.face
                                font.pixelSize: 12
                            }
                        }

                        JournalButton {
                            id: storageButton
                            objectName: "settingsStorageButton"
                            enabled: !root.migrationLocked
                            text: qsTr("进入")
                            Accessible.name: qsTr("进入存储管理")
                            onClicked: root.storageRequested()
                        }
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: backupRow.implicitHeight + 18
                    radius: 8
                    color: theme.tint
                    border.color: theme.rule

                    RowLayout {
                        id: backupRow
                        anchors.fill: parent
                        anchors.margins: 9
                        spacing: 10

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 3
                            Label {
                                Layout.fillWidth: true
                                text: qsTr("备份与导入")
                                color: theme.ink
                                font.family: theme.face
                                font.pixelSize: 14
                                font.weight: Font.DemiBold
                            }
                            Label {
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                text: root.backupLocked ? qsTr("备份或导入正在进行，可返回继续操作。")
                                    : qsTr("将日报保存为 ZIP，或从备份合并日报。")
                                color: root.backupLocked ? theme.warning : theme.muted
                                font.family: theme.face
                                font.pixelSize: 12
                            }
                        }
                        JournalButton {
                            id: backupButton
                            objectName: "settingsBackupButton"
                            text: root.backupLocked ? qsTr("继续") : qsTr("进入")
                            Accessible.name: root.backupLocked ? qsTr("继续备份与导入") : qsTr("进入备份与导入")
                            onClicked: root.backupRequested()
                        }
                    }
                }
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: accessRow.implicitHeight + 18
                    radius: 8
                    color: theme.tint
                    border.color: theme.rule

                    RowLayout {
                        id: accessRow
                        anchors.fill: parent
                        anchors.margins: 9
                        spacing: 10

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 3
                            Label {
                                Layout.fillWidth: true
                                text: qsTr("访问保护")
                                color: theme.ink
                                font.family: theme.face
                                font.pixelSize: 14
                                font.weight: Font.DemiBold
                            }
                            Label {
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                text: appAccess.enabled ? qsTr("已开启应用访问保护。")
                                    : qsTr("锁定应用，验证身份后才能查看和记录。")
                                color: theme.muted
                                font.family: theme.face
                                font.pixelSize: 12
                            }
                        }

                        JournalButton {
                            id: accessButton
                            objectName: "settingsAccessButton"
                            text: qsTr("进入")
                            Accessible.name: qsTr("进入访问保护设置")
                            onClicked: root.showPage("security")
                        }
                    }
                }
                Label {
                    objectName: "settingsNotice"
                    Layout.fillWidth: true
                    visible: root.notice !== ""
                    text: root.notice
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    color: theme.warning
                    font.family: theme.face
                    font.pixelSize: 12
                }
                Item { Layout.fillHeight: true }
            }

            MigrationView {
                id: migrationPage
                controller: root.migrationController
            }

            StorageManagePopup {
                id: storagePage
                onFinished: root.showPage("overview")
            }
            LocalBackupView {
                controller: root.backupController
                migrationLocked: root.migrationLocked
            }
            AccessSettings {}
        }
    }
}
