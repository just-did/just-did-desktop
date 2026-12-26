import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts

Rectangle {
    id: root
    property var hostWindow
    color: theme.canvas
    readonly property bool migrationLocked: !!migrationVM && migrationVM.locked
    readonly property bool compact: height < 515

    function openSettings() {
        if (settingsPopup.visible) return
        settingsPopup.showPage("overview")
        settingsPopup.notice = ""
        settingsPopup.open()
    }

    function storageUnavailableReason() {
        if (backupVM && backupVM.locked)
            return qsTr("备份或导入进行中，暂不能写入")
        if (root.migrationLocked)
            return qsTr("迁移期间暂不能清理日记")
        return storageCleanupVM.requestOpen(connectionVM.started)
    }

    function openSettingsChild(panel) {
        if (panel === "storage") {
            const reason = storageUnavailableReason()
            if (reason !== "") {
                settingsPopup.notice = reason
                return
            }
        }
        settingsPopup.preferredAction = panel
        settingsPopup.showPage(panel)
    }

    function openMigration() {
        settingsPopup.showPage("migration")
        if (!settingsPopup.visible) settingsPopup.open()
    }

    function openStorage() {
        if (settingsPopup.visible) {
            root.openSettingsChild("storage")
            return
        }
        const reason = storageUnavailableReason()
        if (reason !== "") {
            toastVM.show(reason)
        } else {
            settingsPopup.showPage("storage")
            settingsPopup.open()
        }
    }
    JournalPalette { id: theme }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: root.compact ? 12 : 16
        spacing: root.compact ? 10 : 12

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 12

            Rectangle {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.minimumWidth: 250
                color: theme.paper
                border.color: theme.rule
                radius: 12

                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: root.compact ? 13 : 16
                    spacing: 10

                    SearchBox {
                        id: diarySearch
                        objectName: "diarySearchBox"
                        Layout.fillWidth: true
                        controller: searchController
                        compact: root.compact
                        blocked: appAccess.locked || root.migrationLocked || (backupVM && backupVM.locked) || settingsPopup.visible
                        onDateChosen: (year, month, day) => {
                            calendarVM.loadMonth(year, month)
                            timelineVM.selectDate(year, month, day)
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        Label {
                            Layout.fillWidth: true
                            Layout.minimumWidth: 0
                            elide: Text.ElideRight
                            text: qsTr("%1年%2月%3日").arg(timelineVM.selectedYear)
                                .arg(timelineVM.selectedMonth).arg(timelineVM.selectedDay)
                            color: theme.ink
                            font.family: theme.face
                            font.pixelSize: root.compact ? 22 : 27
                            font.weight: Font.DemiBold
                        }
                        Label {
                            text: listView.count ? qsTr("%1 个时间点").arg(listView.count) : ""
                            color: theme.muted
                            font.family: theme.face
                            font.pixelSize: 12
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 1
                        color: theme.rule
                    }

                    Item {
                        id: reportViewport
                        Layout.fillWidth: true
                        Layout.fillHeight: true

                        ListView {
                            id: listView
                            anchors.fill: parent
                            // Reserve the gutter even before overflow so wrapping stays stable.
                            anchors.rightMargin: reportScrollBar.width + 4
                            model: recordListModel
                            clip: true
                            spacing: 2

                            ScrollBar.vertical: Basic.ScrollBar {
                                id: reportScrollBar
                                parent: reportViewport
                                anchors.top: parent.top
                                anchors.bottom: parent.bottom
                                anchors.right: parent.right
                                width: 8
                                leftPadding: 2
                                rightPadding: 2
                                policy: ScrollBar.AsNeeded
                                visible: listView.contentHeight > listView.height

                                contentItem: Rectangle {
                                    radius: width / 2
                                    color: reportScrollBar.pressed ? theme.blue : theme.faint
                                }
                            }

                            delegate: RecordItem {
                                required property string time
                                required property string content
                                width: ListView.view.width
                                timeText: time
                                contentText: content
                            }
                        }

                        Column {
                            anchors.centerIn: parent
                            width: parent.width
                            spacing: 5
                            visible: listView.count === 0

                            Rectangle {
                                anchors.horizontalCenter: parent.horizontalCenter
                                width: 32; height: 3; radius: 2
                                color: theme.blue
                            }
                            Label {
                                width: parent.width
                                horizontalAlignment: Text.AlignHCenter
                                text: qsTr("这天还没有日记")
                                color: theme.ink
                                font.family: theme.face
                                font.pixelSize: 16
                                font.weight: Font.DemiBold
                            }
                            Label {
                                width: parent.width
                                horizontalAlignment: Text.AlignHCenter
                                wrapMode: Text.Wrap
                                text: qsTr("刚做完一件事？在下方记一笔。")
                                color: theme.muted
                                font.family: theme.face
                                font.pixelSize: 12
                            }
                        }
                    }
                }
            }

            ColumnLayout {
                Layout.preferredWidth: 220
                Layout.minimumWidth: 205
                Layout.maximumWidth: 240
                Layout.fillHeight: true
                spacing: root.compact ? 8 : 10

                Rectangle {
                    id: calendarPaper
                    Layout.fillWidth: true
                    readonly property int padding: root.compact ? 7 : 11
                    implicitHeight: calendarLayout.implicitHeight + padding * 2
                    color: theme.paper
                    radius: 12
                    border.color: theme.rule

                    ColumnLayout {
                        id: calendarLayout
                        anchors.fill: parent
                        anchors.margins: calendarPaper.padding
                        spacing: root.compact ? 2 : 4

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 4
                            JournalButton {
                                text: "‹"
                                compact: true
                                Accessible.name: qsTr("上个月")
                                onClicked: calendarVM.prevMonth()
                            }
                            Label {
                                Layout.fillWidth: true
                                horizontalAlignment: Text.AlignHCenter
                                text: qsTr("%1年%2月").arg(calendarVM.currentYear).arg(calendarVM.currentMonth)
                                color: theme.ink
                                font.family: theme.face
                                font.pixelSize: 14
                                font.weight: Font.DemiBold
                            }
                            JournalButton {
                                text: "›"
                                compact: true
                                Accessible.name: qsTr("下个月")
                                enabled: calendarVM.canGoNext
                                onClicked: calendarVM.nextMonth()
                            }
                        }

                        Row {
                            Layout.alignment: Qt.AlignHCenter
                            Repeater {
                                model: [qsTr("日"), qsTr("一"), qsTr("二"), qsTr("三"), qsTr("四"), qsTr("五"), qsTr("六")]
                                delegate: Label {
                                    required property string modelData
                                    width: calendarGrid.cellWidth
                                    height: root.compact ? 16 : 19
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
                            id: calendarGrid
                            Layout.alignment: Qt.AlignHCenter
                            Layout.preferredWidth: cellWidth * 7
                            Layout.preferredHeight: cellHeight * 6
                            cellWidth: Math.floor((calendarPaper.width - calendarPaper.padding * 2) / 7)
                            cellHeight: root.compact ? 19 : 25
                            model: calendarModel
                            interactive: false
                            clip: true

                            delegate: Basic.Button {
                                id: dayCell
                                required property int dayNumber
                                required property bool isCurrentMonth
                                required property bool isToday
                                required property bool isFuture
                                required property bool isSelected
                                required property bool hasReport
                                width: calendarGrid.cellWidth - 1
                                height: calendarGrid.cellHeight - 1
                                enabled: isCurrentMonth
                                padding: 0
                                text: String(dayNumber)
                                Accessible.name: qsTr("%1日%2").arg(dayNumber).arg(hasReport ? qsTr("，有日记") : "")
                                contentItem: Label {
                                    text: dayCell.text
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                    color: !dayCell.isCurrentMonth ? theme.faint
                                        : dayCell.isToday ? theme.paper
                                        : dayCell.isFuture ? theme.faint : theme.ink
                                    font.family: theme.face
                                    font.pixelSize: 12
                                    font.weight: dayCell.isToday || dayCell.isSelected ? Font.DemiBold : Font.Normal
                                }
                                background: Rectangle {
                                    radius: 5
                                    color: !dayCell.isCurrentMonth ? "transparent"
                                        : dayCell.isToday ? theme.blue
                                        : dayCell.isSelected || dayCell.hovered ? theme.blueWash : "transparent"
                                    border.color: dayCell.visualFocus ? theme.blue
                                        : dayCell.isSelected && !dayCell.isToday ? theme.blue : "transparent"
                                    border.width: dayCell.visualFocus ? 2 : 1
                                    Rectangle {
                                        width: 3; height: 3; radius: 2
                                        anchors.right: parent.right
                                        anchors.bottom: parent.bottom
                                        anchors.margins: 3
                                        color: dayCell.isToday ? theme.paper : theme.blue
                                        visible: dayCell.hasReport && dayCell.isCurrentMonth
                                    }
                                }
                                onClicked: timelineVM.selectDate(calendarVM.currentYear,
                                                                 calendarVM.currentMonth, dayNumber)
                            }
                        }
                    }
                }

                Rectangle {
                    id: toolsPaper
                    objectName: "phoneSyncCard"
                    property bool choosingNetwork: false
                    property var networkOptions: []
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.minimumHeight: header.implicitHeight + storageRow.implicitHeight + padding * 2
                        + (addressLine.visible ? addressLine.implicitHeight + 6 : 0)
                        + (syncNotice.visible ? syncNotice.implicitHeight + 6 : 0) + 30
                    readonly property int padding: root.compact ? 8 : 10
                    color: theme.paper
                    radius: 12
                    border.color: theme.rule

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: toolsPaper.padding
                        spacing: root.compact ? 5 : 7

                        RowLayout {
                            id: header
                            Layout.fillWidth: true
                            spacing: 6

                            Label {
                                text: qsTr("手机同步")
                                color: theme.ink
                                font.family: theme.face
                                font.pixelSize: 13
                                font.weight: Font.DemiBold
                            }

                            Label {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                elide: Text.ElideRight
                                text: connectionVM.syncing ? qsTr("正在同步")
                                    : connectionVM.started ? qsTr("等待手机扫码") : qsTr("未开启")
                                color: connectionVM.syncing ? theme.warning : theme.muted
                                font.family: theme.face
                                font.pixelSize: 11
                            }

                            JournalButton {
                                objectName: "phoneSyncSwitchNetwork"
                                compact: true
                                quiet: true
                                text: qsTr("切换网卡")
                                onClicked: {
                                    if (toolsPaper.choosingNetwork) {
                                        toolsPaper.choosingNetwork = false
                                        return
                                    }
                                    toolsPaper.choosingNetwork = connectionVM.requestNetworkSelection()
                                    if (toolsPaper.choosingNetwork)
                                        toolsPaper.networkOptions = connectionVM.availableNetworks()
                                }
                            }

                            JournalButton {
                                objectName: "phoneSyncToggle"
                                text: connectionVM.started ? qsTr("停止") : qsTr("启动")
                                compact: true
                                onClicked: {
                                    toolsPaper.choosingNetwork = false
                                    if (connectionVM.started) connectionVM.stopServer()
                                    else connectionVM.startServer()
                                }
                            }
                        }

                        Label {
                            id: addressLine
                            Layout.fillWidth: true
                            visible: text !== ""
                            text: connectionVM.networkLabel
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            font.family: theme.face
                            font.pixelSize: 11
                            color: theme.muted
                        }

                        Label {
                            id: syncNotice
                            Layout.fillWidth: true
                            visible: text !== ""
                            text: connectionVM.networkNotice
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                            font.family: theme.face
                            font.pixelSize: 11
                            color: connectionVM.networkWarning ? theme.warning : theme.muted
                        }

                        Rectangle {
                            id: qrWell
                            objectName: "phoneSyncQrWell"
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            Layout.minimumHeight: 24
                            color: theme.tint
                            radius: 8

                            Image {
                                id: qrImage
                                objectName: "phoneSyncQrImage"
                                anchors.centerIn: parent
                                width: Math.floor(Math.max(0, Math.min(qrWell.width, qrWell.height) - 8))
                                height: width
                                visible: connectionVM.started && connectionVM.localIP !== "127.0.0.1"
                                function refreshSource() {
                                    source = connectionVM.started && connectionVM.qrVersion > 0
                                        ? "image://qrcode/current?v=" + connectionVM.qrVersion : ""
                                }
                                Component.onCompleted: refreshSource()
                                Connections {
                                    target: connectionVM
                                    function onQrCodeUrlChanged() { qrImage.refreshSource() }
                                }
                                fillMode: Image.PreserveAspectFit
                                cache: false
                                smooth: false
                                Accessible.name: qsTr("同步二维码")
                            }

                            Label {
                                anchors.centerIn: parent
                                width: Math.max(0, parent.width - 16)
                                visible: !toolsPaper.choosingNetwork && !qrImage.visible
                                text: connectionVM.started ? qsTr("当前没有可扫码的局域网地址")
                                    : qsTr("启动后，用手机扫描二维码")
                                horizontalAlignment: Text.AlignHCenter
                                wrapMode: Text.Wrap
                                font.family: theme.face
                                font.pixelSize: 11
                                color: theme.muted
                            }

                            ListView {
                                objectName: "phoneSyncNetworkOptions"
                                anchors.fill: parent
                                anchors.margins: 4
                                visible: toolsPaper.choosingNetwork && !connectionVM.started
                                clip: true
                                spacing: 4
                                model: toolsPaper.networkOptions
                                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                                delegate: JournalButton {
                                    required property var modelData
                                    objectName: "phoneSyncNic-" + modelData.name
                                    width: ListView.view.width - 8
                                    compact: true
                                    highlighted: modelData.label === connectionVM.networkLabel
                                    text: modelData.label
                                    onClicked: {
                                        if (connectionVM.selectNetwork(modelData.name, modelData.address))
                                            toolsPaper.choosingNetwork = false
                                    }
                                }
                            }
                        }

                        RowLayout {
                            id: storageRow
                            Layout.fillWidth: true
                            spacing: 7

                            Label {
                                Layout.fillWidth: true
                                Layout.minimumWidth: 0
                                text: qsTr("存储 %1").arg(storageVM.totalSizeText)
                                elide: Text.ElideRight
                                color: theme.muted
                                font.family: theme.face
                                font.pixelSize: 11
                            }

                            Rectangle {
                                Layout.preferredWidth: root.compact ? 44 : 57
                                Layout.preferredHeight: 4
                                radius: 2
                                color: theme.rule

                                Rectangle {
                                    width: parent.width * Math.max(0, Math.min(1, storageVM.usageRatio))
                                    height: parent.height
                                    radius: 2
                                    color: storageVM.usageRatio > 0.8 ? theme.warning : theme.blue
                                }
                            }
                        }
                    }
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: root.compact ? 65 : 74
            radius: 10
            color: theme.paper
            border.color: inputArea.editing ? theme.blue : theme.rule

            RowLayout {
                anchors.fill: parent
                anchors.margins: 8
                spacing: 10

                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 0

                    Label {
                        Layout.leftMargin: 7
                        text: qsTr("随手记录")
                        color: theme.blue
                        font.family: theme.face
                        font.pixelSize: 11
                        font.weight: Font.DemiBold
                    }

                    ScrollableTextArea {
                        id: inputArea
                        objectName: "mainDraftEditor"
                        Component.onCompleted: text = root.hostWindow ? root.hostWindow.mainDraft : ""
                        onTextChanged: if (root.hostWindow && !appAccess.locked) root.hostWindow.mainDraft = text
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        showVerticalScrollBar: false
                        placeholderText: root.migrationLocked ? qsTr("迁移期间暂不能保存") : qsTr("刚刚做了什么？")
                    }
                }
                JournalButton {
                    highlighted: true
                    text: qsTr("记一笔")
                    enabled: !root.migrationLocked && inputArea.text.trim() !== ""
                    onClicked: {
                        floatingInputVM.inputText = inputArea.text
                        floatingInputVM.submitRecord()
                        if (floatingInputVM.inputText === "") inputArea.text = ""
                    }
                }
            }
        }
    }

    SettingsView {
        id: settingsPopup
        migrationController: migrationVM
        backupController: backupVM
        onBackupRequested: root.openSettingsChild("backup")
        onMigrationRequested: root.openSettingsChild("migration")
        onStorageRequested: root.openSettingsChild("storage")
    }
    Connections {
        target: migrationVM || null
        function onDataRootChanged() { Qt.callLater(root.openMigration) }
    }

    Rectangle {
        id: toast
        objectName: "mainToast"
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.top: parent.top
        anchors.topMargin: 12
        visible: toastVM.message !== ""
        color: theme.ink
        radius: 8
        width: Math.min(root.width - 36, toastText.implicitWidth + 32)
        height: toastText.contentHeight + 16
        z: 100
        Text {
            id: toastText
            anchors.centerIn: parent
            width: parent.width - 24
            text: toastVM.message
            textFormat: Text.PlainText
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            color: theme.paper
            font.family: theme.face
            font.pixelSize: 12
        }
    }
}
