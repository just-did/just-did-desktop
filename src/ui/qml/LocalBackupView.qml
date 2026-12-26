import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs

ScrollView {
    id: root
    objectName: "backupPage"
    property var controller
    property bool migrationLocked: false
    readonly property string phase: controller ? controller.phase : ""
    readonly property var detail: controller ? controller.summary : ({})
    contentWidth: availableWidth
    clip: true

    JournalPalette { id: theme }
    FileDialog {
        id: saveDialog
        title: qsTr("保存 JustDid 备份")
        fileMode: FileDialog.SaveFile
        nameFilters: [qsTr("JustDid 备份 (*.zip)")]
        defaultSuffix: "zip"
        onAccepted: root.controller.exportTo(selectedFile)
    }
    FileDialog {
        id: openDialog
        title: qsTr("选择 JustDid 备份")
        fileMode: FileDialog.OpenFile
        nameFilters: [qsTr("JustDid 备份 (*.zip)")]
        onAccepted: root.controller.previewImport(selectedFile)
    }
    ColumnLayout {
        width: root.availableWidth
        spacing: 12

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: qsTr("把本机全部日报保存到一个 ZIP，或把备份中的记录合并到这台电脑。导入不会覆盖原有日报。")
            color: theme.muted
            font.family: theme.face
            font.pixelSize: 13
        }
        RowLayout {
            Layout.fillWidth: true
            enabled: !!root.controller && !root.controller.locked && !root.migrationLocked
            JournalButton {
                objectName: "exportBackupButton"
                text: qsTr("导出备份")
                onClicked: {
                    saveDialog.selectedFile = root.controller.suggestedExportFile(saveDialog.currentFolder)
                    saveDialog.open()
                }
            }
            JournalButton {
                objectName: "importBackupButton"
                text: qsTr("导入并合并")
                onClicked: openDialog.open()
            }
        }
        Label {
            Layout.fillWidth: true
            visible: root.migrationLocked && (!root.controller || !root.controller.locked)
            text: qsTr("扫码迁移正在进行，请完成后再使用备份。")
            wrapMode: Text.Wrap
            color: theme.warning
        }
        Label {
            Layout.fillWidth: true
            visible: !!root.controller && root.controller.locked
            text: qsTr("可查看日报，暂不能写入或同步。")
            wrapMode: Text.Wrap
            color: theme.warning
        }
        ProgressBar {
            Layout.fillWidth: true
            visible: !!root.controller && root.controller.busy
            indeterminate: visible
            Accessible.name: qsTr("正在处理备份")
        }
        Label {
            Layout.fillWidth: true
            visible: text.length !== 0
            text: root.controller ? root.controller.message : ""
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            color: root.phase === "error" || root.phase === "blocked" ? theme.warning : theme.ink
        }
        Label {
            Layout.fillWidth: true
            visible: root.phase === "preview" || root.phase === "exported"
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            text: {
                if (!root.detail.createdAt) return ""
                const date = qsTr("备份时间：%1 · %2 天").arg(root.detail.createdAt).arg(root.detail.days)
                const range = root.detail.first ? "\n" + root.detail.first + " 至 " + root.detail.last : ""
                if (root.phase === "exported") return date + range + "\n" + root.detail.path
                return date + range + "\n" + qsTr("当前 %1 条 · 新增 %2 条 · 涉及 %3 天")
                    .arg(root.detail.existing).arg(root.detail.added).arg(root.detail.affected)
                    + "\n" + qsTr("\u9884\u8ba1\u5408\u5e76\u540e %1 \u6761\uff0c\u91cd\u53e0 %2 \u5929\uff0c\u91cd\u53e0\u540c\u6b65\u6279\u6b21 %3")
                        .arg(root.detail.total).arg(root.detail.overlappingDays ?? 0).arg(root.detail.overlappingBatches ?? 0)
            }
            color: theme.muted
        }
        Label {
            Layout.fillWidth: true
            visible: root.phase === "preview"
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            text: qsTr("本机仅能根据保留的回执识别已导入的包。若曾清理迁移历史，同一备份或迁移数据可能再次合并，请在确认前核对预计条数。")
            color: theme.warning
        }
        RowLayout {
            visible: (!!root.controller && root.controller.canCancel) || root.phase === "retry" || root.phase === "exported"
            JournalButton {
                visible: !!root.controller && root.controller.canCancel
                quiet: true
                text: root.phase === "blocked" ? qsTr("取消并恢复写入") : qsTr("取消")
                onClicked: root.controller.cancel()
            }
            JournalButton {
                objectName: "confirmLocalImportButton"
                visible: root.phase === "preview" || root.phase === "retry"
                text: root.phase === "retry" ? qsTr("重试启用") : qsTr("合并并启用")
                onClicked: root.controller.confirmImport()
            }
            JournalButton {
                visible: root.phase === "exported"
                text: qsTr("打开所在文件夹")
                onClicked: root.controller.openFolder()
            }
        }
    }
}
