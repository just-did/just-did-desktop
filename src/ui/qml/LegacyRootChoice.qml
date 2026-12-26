import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ApplicationWindow {
    id: root
    objectName: "legacyRootChoice"
    width: 570
    height: 440
    minimumWidth: 540
    minimumHeight: 400
    visible: false
    title: qsTr("JustDid - \u65e7\u7248\u6570\u636e\u6574\u7406")
    color: theme.canvas
    property int selection: -1
    JournalPalette { id: theme }

    Loader {
        anchors.fill: parent
        active: appAccess.locked
        sourceComponent: UnlockView {}
    }

    Loader {
        anchors.fill: parent
        anchors.margins: 28
        active: !appAccess.locked
        sourceComponent: ColumnLayout {
        spacing: 12
        Label {
            text: qsTr("\u68c0\u6d4b\u5230\u4e24\u4efd\u65e5\u62a5\u6570\u636e")
            font.family: theme.face
            font.pixelSize: 23
            font.bold: true
            color: theme.ink
        }
        Label {
            Layout.fillWidth: true
            text: qsTr("\u9009\u62e9\u4fdd\u7559\u54ea\u4e00\u4efd\u6570\u636e\u3002\u4e24\u4efd\u6570\u636e\u4e0d\u4f1a\u5408\u5e76\uff0c\u53e6\u4e00\u4efd\u5c06\u5728\u4e8b\u52a1\u5b8c\u6210\u540e\u6e05\u7406\u3002")
            wrapMode: Text.Wrap
            color: theme.muted
        }
        Label {
            Layout.fillWidth: true
            objectName: "legacySummaryLabel"
            text: {
                const n = legacySummary.split("|")
                return qsTr("\u65e7\u7248\u6570\u636e\uff1a%1 \u6761\uff0c%2 \u5929\n\u5f53\u524d\u6570\u636e\uff1a%3 \u6761\uff0c%4 \u5929")
                    .arg(n[0]).arg(n[1]).arg(n[2]).arg(n[3])
            }
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            color: theme.ink
        }
        Item { Layout.fillHeight: true }
        JournalButton {
            objectName: "useLegacyData"
            Layout.fillWidth: true
            highlighted: true
            text: qsTr("\u8fc1\u79fb\u65e7\u7248\u6570\u636e\uff08\u8986\u76d6\u5f53\u524d\u6570\u636e\uff09")
            onClicked: {
                if (!appAccess.locked) { root.selection = 1; root.close() }
            }
        }
        JournalButton {
            objectName: "keepConfiguredData"
            Layout.fillWidth: true
            destructive: true
            text: qsTr("\u653e\u5f03\u65e7\u7248\u6570\u636e\uff08\u4fdd\u7559\u5f53\u524d\u6570\u636e\uff09")
            onClicked: {
                if (!appAccess.locked) { root.selection = 0; root.close() }
            }
        }
        JournalButton {
            objectName: "cancelLegacyChoice"
            Layout.fillWidth: true
            quiet: true
            text: qsTr("\u53d6\u6d88")
            onClicked: root.close()
        }
    }
    }
}
