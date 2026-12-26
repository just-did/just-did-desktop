pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Basic as Basic
import QtQuick.Layouts

Item {
    id: root
    property var controller
    property bool blocked: false
    property bool compact: false
    signal dateChosen(int year, int month, int day)
    readonly property bool ready: !blocked && !!controller && controller.available && !controller.updating
    readonly property bool updating: !!controller && controller.updating
    readonly property bool matchingInput: ready && !field.inputMethodComposing
        && controller.query === field.text.trim() && field.text.trim().length > 0
    readonly property var rows: matchingInput ? controller.results : []
    property bool wantsPopup: false
    implicitHeight: bar.implicitHeight + (statusLine.visible ? statusLine.implicitHeight + 4 : 0)
    implicitWidth: bar.implicitWidth
    JournalPalette { id: theme }

    function reset() {
        wantsPopup = false
        debounce.stop()
        resultPopup.close()
        if (controller) controller.clearSearch()
        field.clear()
    }
    function schedule() {
        debounce.stop()
        if (controller) controller.clearSearch()
        resultList.currentIndex = -1
        if (!ready || field.inputMethodComposing || !field.text.trim()) {
            wantsPopup = false
            resultPopup.close()
            return
        }
        wantsPopup = true
        if (!resultPopup.opened) resultPopup.open()
        debounce.restart()
    }
    function navigate(step) {
        if (!ready || field.inputMethodComposing || !field.text.trim()) return false
        if (!resultPopup.opened) { schedule(); return true }
        if (resultList.count > 0) {
            let index = resultList.currentIndex
            index = index < 0 ? (step > 0 ? 0 : resultList.count - 1) : index + step
            resultList.currentIndex = Math.max(0, Math.min(resultList.count - 1, index))
            resultList.positionViewAtIndex(resultList.currentIndex, ListView.Contain)
        }
        return true
    }
    function choose(index) {
        if (!ready || !matchingInput || !resultPopup.opened || index < 0 || index >= rows.length) return false
        const row = rows[index]
        const y = Number(row.year), m = Number(row.month), d = Number(row.day)
        if (!(y > 0 && m >= 1 && m <= 12 && d >= 1 && d <= 31)) return false
        reset()
        root.dateChosen(y,m,d)
        field.focus = false
        return true
    }
    onBlockedChanged: if (blocked) reset()
    // The controller emits one aggregate changed signal. Defer reset so
    // clearing its query cannot recursively re-evaluate the ready binding.
    onReadyChanged: if (!ready) Qt.callLater(function() { if (!root.ready) root.reset() })
    onVisibleChanged: if (!visible) reset()
    Component.onDestruction: if (controller) controller.clearSearch()

    // A committed diary change invalidates the controller query. Dismiss the
    // old popup after the synchronous clear/request sequence has settled.
    Connections {
        target: root.controller || null
        function onChanged() {
            if (root.wantsPopup && !root.matchingInput && !debounce.running)
                Qt.callLater(function() {
                    if (root.wantsPopup && !root.matchingInput && !debounce.running) root.reset()
                })
        }
    }

    Timer {
        id: debounce; interval: 200; repeat: false
        onTriggered: if (root.wantsPopup && root.ready && !field.inputMethodComposing && field.text.trim())
            root.controller.requestSearch(field.text.trim())
    }
    ColumnLayout {
        anchors.fill: parent; spacing: 4
        RowLayout {
            id: bar; Layout.fillWidth: true; spacing: 6
            Basic.TextField {
                id: field
                objectName: "diarySearchInput"
                Layout.minimumWidth: 60; Layout.fillWidth: true
                Layout.preferredHeight: root.compact ? 30 : 33
                enabled: root.ready
                placeholderText: !root.controller || !root.controller.initialized ? qsTr("索引尚未建立")
                    : !root.ready ? qsTr("搜索暂不可用") : qsTr("搜索日报")
                Accessible.name: qsTr("搜索日报")
                selectByMouse: true; color: theme.ink; placeholderTextColor: theme.faint
                font.family: theme.face; font.pixelSize: 13
                leftPadding: 8; rightPadding: 8
                background: Rectangle { color: field.enabled ? theme.tint : theme.canvas; radius: 7; border.color: field.activeFocus ? theme.blue : theme.rule }
                onTextChanged: root.schedule()
                onInputMethodComposingChanged: root.schedule()
                Keys.priority: Keys.BeforeItem
                Keys.onPressed: event => {
                    if (inputMethodComposing) return
                    if (event.key === Qt.Key_Escape && (root.wantsPopup || text.length)) { root.reset(); event.accepted=true }
                    else if (event.key === Qt.Key_Down) event.accepted=root.navigate(1)
                    else if (event.key === Qt.Key_Up) event.accepted=root.navigate(-1)
                    else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                        if (root.choose(resultList.currentIndex < 0 ? 0 : resultList.currentIndex)) event.accepted=true
                        else if (root.ready && text.trim()) {
                            root.wantsPopup=true; if (!resultPopup.opened) resultPopup.open()
                            debounce.stop(); root.controller.requestSearch(text.trim()); event.accepted=true
                        }
                    }
                }
            }
            JournalButton {
                objectName: "updateSearchIndexButton"
                Layout.alignment: Qt.AlignVCenter; Layout.preferredHeight: root.compact ? 30 : 33
                compact: true
                enabled: !!root.controller && root.controller.initialized && !root.blocked && !root.updating
                    && (root.controller.pendingCount > 0 || (!root.controller.available && root.controller.error.length > 0))
                text: root.updating ? qsTr("更新中…") : root.controller && !root.controller.available && root.controller.error ? qsTr("重建索引")
                    : qsTr("更新索引 %1").arg(root.controller ? Math.max(0,root.controller.pendingCount) : 0)
                Accessible.name: qsTr("更新待处理日报索引")
                ToolTip.visible: hovered
                ToolTip.text: qsTr("首次使用需建立索引；之后仅更新待处理日期")
                onClicked: { root.reset(); if (!root.controller.available) root.controller.rebuildIndex(); else root.controller.updatePending() }
            }
        }
        Label {
            id: statusLine; objectName: "searchIndexStatus"; Layout.fillWidth: true; visible: text.length>0
            text: root.blocked ? qsTr("当前操作期间搜索暂停") : !root.controller ? qsTr("搜索暂不可用")
                : root.controller.error ? qsTr("搜索索引：%1").arg(root.controller.error)
                : !root.controller.initialized ? qsTr("正在检查搜索索引…") : root.updating ? qsTr("正在更新索引，请稍候")
                : !root.ready ? qsTr("索引暂不可用，请重试")
                : root.controller.pendingCount > 0 ? qsTr("%1 天待更新；首次使用请更新索引").arg(root.controller.pendingCount) : ""
            textFormat: Text.PlainText; elide: Text.ElideRight
            color: root.controller && root.controller.error ? theme.danger : theme.muted
            font.family: theme.face; font.pixelSize: 11
            ToolTip.visible: statusMouse.containsMouse && statusLine.truncated; ToolTip.text: statusLine.text
            MouseArea { id: statusMouse; anchors.fill: parent; hoverEnabled: true; acceptedButtons: Qt.NoButton }
        }
    }
    Popup {
        id: resultPopup; objectName: "diarySearchResults"
        parent: Overlay.overlay
        readonly property point origin: root.mapToItem(parent,0,root.height+3)
        x: Math.min(origin.x,Math.max(0,parent.width-width)); y: origin.y
        width: root.width; height: Math.min(280,Math.max(88,parent.height-y-6),contentColumn.implicitHeight+16)
        padding: 8; modal: false; focus: false; closePolicy: Popup.CloseOnPressOutside
        background: Rectangle { color: theme.paper; radius: 9; border.color: theme.rule }
        onClosed: { root.wantsPopup=false; debounce.stop(); if (root.controller) root.controller.clearSearch() }
        contentItem: ColumnLayout {
            id: contentColumn; spacing: 5
            Label {
                Layout.fillWidth: true
                visible: root.rows.length===0 || (root.controller && root.controller.searching)
                text: !root.ready ? qsTr("搜索暂不可用") : root.controller.error ? qsTr("搜索失败，请重试")
                    : debounce.running || !root.matchingInput || root.controller.searching ? qsTr("正在搜索…")
                    : root.controller.pendingCount > 0 ? qsTr("暂无匹配，部分日期尚未更新") : qsTr("没有匹配的日报")
                textFormat: Text.PlainText; wrapMode: Text.Wrap; color: theme.muted; font.family: theme.face; font.pixelSize: 12
                topPadding: 7; bottomPadding: 7
            }
            Label {
                visible: root.matchingInput && root.controller.partial
                Layout.fillWidth: true; text: qsTr("部分关键词匹配")
                textFormat: Text.PlainText; color: theme.muted; font.family: theme.face; font.pixelSize: 11
            }
            ListView {
                id: resultList; objectName: "diarySearchResultList"
                Layout.fillWidth: true; Layout.preferredHeight: Math.min(220,contentHeight); Layout.fillHeight: true
                clip: true; model: root.rows; spacing: 3; visible: count>0; currentIndex: -1
                ScrollBar.vertical: Basic.ScrollBar { policy: ScrollBar.AsNeeded }
                delegate: Basic.ItemDelegate {
                    id: resultRow; objectName: "diarySearchResult_"+index
                    required property var modelData; required property int index
                    width: Math.max(0,ListView.view.width-10); height: 52; hoverEnabled: true
                    topPadding: 5; bottomPadding: 5; leftPadding: 10; rightPadding: 10
                    Accessible.name: qsTr("查看 %1 年 %2 月 %3 日日报").arg(modelData.year).arg(modelData.month).arg(modelData.day)
                    background: Rectangle {
                        radius: 6; color: resultRow.hovered || resultRow.index===resultList.currentIndex ? theme.blueWash : theme.tint
                        border.color: resultRow.index===resultList.currentIndex ? theme.blue : "transparent"
                    }
                    contentItem: ColumnLayout {
                        spacing: 3
                        RowLayout {
                            Layout.fillWidth: true
                            Label {
                                Layout.fillWidth: true; text: qsTr("%1年%2月%3日").arg(resultRow.modelData.year).arg(resultRow.modelData.month).arg(resultRow.modelData.day)
                                textFormat: Text.PlainText; color: theme.blue; font.family: theme.face; font.pixelSize: 13; font.weight: Font.DemiBold; elide: Text.ElideRight
                            }
                            Label { visible: resultRow.modelData.tier===1; text: qsTr("部分匹配"); textFormat: Text.PlainText; color: theme.muted; font.family: theme.face; font.pixelSize: 10 }
                        }
                        Text {
                            id: snippet
                            objectName: "diarySearchSummary_"+resultRow.index
                            Layout.fillWidth: true; Layout.fillHeight: true
                            readonly property var formatted: searchSummaryFormatter.format(
                                String(resultRow.modelData.sentence || ""), resultRow.modelData.highlights || [],
                                !!resultRow.modelData.omittedBefore, !!resultRow.modelData.omittedAfter,
                                snippet.font, Math.max(0,snippet.width))
                            text: formatted.html || ""
                            textFormat: Text.RichText; color: theme.ink; font.family: theme.face; font.pixelSize: 12
                            wrapMode: Text.NoWrap; clip: true; elide: Text.ElideNone
                        }
                    }
                    onClicked: root.choose(index)
                }
            }

        }
    }
}
