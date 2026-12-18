import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts

Item {
    id: popup
    readonly property bool migrationLocked: !!migrationVM && migrationVM.locked
    objectName: "storageManagePopup"
    signal finished()
    function resetPage() { pendingAction = "" }
    property string pendingAction: ""
    property int pendingCount: 0
    property string pendingLabel: ""

    function ask(action, count, label) {
        pendingAction = action
        pendingCount = count
        pendingLabel = label
    }

    JournalPalette { id: theme }
    StackLayout {
        anchors.fill: parent
        currentIndex: popup.pendingAction === "" ? 0 : 1

        ColumnLayout {
            spacing: 4

            RowLayout {
                Layout.fillWidth: true
                JournalButton {
                    text: "‹"
                    compact: true
                    Accessible.name: qsTr("上个月")
                    onClicked: storageCleanupVM.prevMonth()
                }
                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    text: qsTr("%1年%2月").arg(storageCleanupVM.currentYear).arg(storageCleanupVM.currentMonth)
                    color: theme.ink
                    font.family: theme.face
                    font.pixelSize: 13
                    font.weight: Font.DemiBold
                }
                JournalButton {
                    text: "›"
                    compact: true
                    Accessible.name: qsTr("下个月")
                    enabled: storageCleanupVM.canGoNext
                    onClicked: storageCleanupVM.nextMonth()
                }
            }

            Row {
                Layout.alignment: Qt.AlignHCenter
                Repeater {
                    model: [qsTr("日"), qsTr("一"), qsTr("二"), qsTr("三"), qsTr("四"), qsTr("五"), qsTr("六")]
                    delegate: Label {
                        required property string modelData
                        width: grid.cellWidth
                        height: 17
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        text: modelData
                        color: theme.muted
                        font.family: theme.face
                        font.pixelSize: 11
                    }
                }
            }

            GridView {
                id: grid
                Layout.alignment: Qt.AlignHCenter
                Layout.preferredWidth: cellWidth * 7
                Layout.preferredHeight: cellHeight * 6
                cellWidth: 37
                cellHeight: 21
                model: storageCleanupVM.calendarModel
                interactive: false

                delegate: Basic.Button {
                    id: tile
                    required property int dayNumber
                    required property bool isCurrentMonth
                    required property bool isFuture
                    required property bool isPicked
                    required property bool hasReport
                    width: grid.cellWidth - 1
                    height: grid.cellHeight - 1
                    text: String(dayNumber)
                    enabled: isCurrentMonth && !isFuture && !popup.migrationLocked
                    padding: 0
                    Accessible.name: qsTr("%1日%2").arg(dayNumber).arg(isPicked ? qsTr("，已选择") : "")
                    contentItem: Label {
                        text: tile.text
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        color: !tile.isCurrentMonth || tile.isFuture ? theme.faint
                            : tile.isPicked ? theme.blue : theme.ink
                        font.family: theme.face
                        font.pixelSize: 11
                        font.weight: tile.isPicked ? Font.DemiBold : Font.Normal
                    }
                    background: Rectangle {
                        color: tile.isPicked || tile.hovered ? theme.blueWash : "transparent"
                        radius: 4
                        border.width: tile.visualFocus ? 2 : 1
                        border.color: tile.visualFocus || tile.isPicked ? theme.blue : "transparent"
                        Rectangle {
                            anchors.bottom: parent.bottom
                            anchors.right: parent.right
                            anchors.margins: 3
                            width: 3; height: 3; radius: 2
                            visible: tile.hasReport && tile.isCurrentMonth
                            color: theme.blue
                        }
                    }
                    onClicked: storageCleanupVM.toggleDay(dayNumber)
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Label {
                    Layout.fillWidth: true
                    text: qsTr("已选 %1 天").arg(storageCleanupVM.pickedCount)
                    color: theme.muted
                    font.family: theme.face
                    font.pixelSize: 12
                }
                JournalButton {
                    text: qsTr("全选")
                    compact: true
                    enabled: !popup.migrationLocked
                    onClicked: storageCleanupVM.toggleSelectAllMonth()
                }
            }

            GridLayout {
                Layout.fillWidth: true
                columns: 2
                rowSpacing: 4
                columnSpacing: 6
                JournalButton {
                    Layout.fillWidth: true
                    compact: true
                    text: qsTr("清理所选（%1）").arg(storageCleanupVM.pickedCount)
                    enabled: !popup.migrationLocked && storageCleanupVM.pickedCount > 0
                    onClicked: popup.ask("selected", storageCleanupVM.pickedCount, qsTr("清理所选日期"))
                }
                JournalButton {
                    Layout.fillWidth: true
                    compact: true
                    text: qsTr("一周前（%1）").arg(storageCleanupVM.weekCount)
                    enabled: !popup.migrationLocked && storageCleanupVM.weekCount > 0
                    onClicked: popup.ask("week", storageCleanupVM.weekCount, qsTr("清理一周前"))
                }
                JournalButton {
                    Layout.fillWidth: true
                    compact: true
                    text: qsTr("一月前（%1）").arg(storageCleanupVM.monthCount)
                    enabled: !popup.migrationLocked && storageCleanupVM.monthCount > 0
                    onClicked: popup.ask("month", storageCleanupVM.monthCount, qsTr("清理一月前"))
                }
                JournalButton {
                    Layout.fillWidth: true
                    compact: true
                    text: qsTr("一年前（%1）").arg(storageCleanupVM.yearCount)
                    enabled: !popup.migrationLocked && storageCleanupVM.yearCount > 0
                    onClicked: popup.ask("year", storageCleanupVM.yearCount, qsTr("清理一年前"))
                }
            }
            Item { Layout.fillHeight: true }
        }

        ColumnLayout {
            spacing: 12
            Item { Layout.fillHeight: true }
            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                text: popup.pendingLabel
                color: theme.ink
                font.family: theme.face
                font.pixelSize: 18
                font.weight: Font.DemiBold
            }
            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                text: qsTr("将删除 %1 天的日记，无法撤销。").arg(popup.pendingCount)
                color: theme.muted
                font.family: theme.face
                font.pixelSize: 13
            }
            RowLayout {
                Layout.alignment: Qt.AlignHCenter
                JournalButton {
                    text: qsTr("取消")
                    onClicked: popup.pendingAction = ""
                }
                JournalButton {
                    text: qsTr("确认清理")
                    destructive: true
                    enabled: !popup.migrationLocked
                    onClicked: {
                        if (popup.migrationLocked) return
                        const n = storageCleanupVM.executePending(popup.pendingAction)
                        toastVM.show(qsTr("已清理 %1 天的数据").arg(n))
                        popup.pendingAction = ""
                        popup.finished()
                    }
                }
            }
            Item { Layout.fillHeight: true }
        }
        }
}
