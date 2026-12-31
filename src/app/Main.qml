// P0 window: the channel's apps in a plain list. P2 replaces this with the catalog, app pages, updates and settings.
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ApplicationWindow {
    id: window
    width: 720
    height: 520
    visible: true
    title: qsTr("IceSuite Manager")

    header: ToolBar {
        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 12
            Label {
                textFormat: Text.PlainText
                text: catalog.channel ? qsTr("IceSuite apps (%1 channel)").arg(catalog.channel) : qsTr("IceSuite apps")
                font.bold: true
                Layout.fillWidth: true
            }
            ToolButton {
                text: qsTr("Refresh")
                enabled: !catalog.busy
                onClicked: catalog.refresh()
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 12
        spacing: 8

        Frame {
            objectName: "sourceNotice"
            visible: catalog.sourceNotice.length > 0
            Layout.fillWidth: true
            background: Rectangle { color: "#fff4ce"; border.color: "#c19c00"; radius: 4 }
            Label { textFormat: Text.PlainText; width: parent.width; text: catalog.sourceNotice; wrapMode: Text.Wrap; color: "#3b2f00" }
        }

        ListView {
            id: list
            objectName: "appList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            spacing: 6
            model: catalog
            delegate: Frame {
                required property string name
                required property string summary
                required property string version
                required property bool installable
                required property string note
                required property string installed
                width: ListView.view.width
                ColumnLayout {
                    anchors.fill: parent
                    RowLayout {
                        Label { textFormat: Text.PlainText; text: name; font.bold: true; Layout.fillWidth: true }
                        Label { textFormat: Text.PlainText; text: version }
                    }
                    Label { textFormat: Text.PlainText; text: summary; visible: summary.length > 0; wrapMode: Text.Wrap; Layout.fillWidth: true }
                    Label { textFormat: Text.PlainText; text: installed; visible: installed.length > 0; wrapMode: Text.Wrap; Layout.fillWidth: true }
                    Label {
                        textFormat: Text.PlainText
                        text: note.length > 0 ? note : (installable ? qsTr("Ready to install (P1)") : qsTr("Listed; the feed doesn't yet say how to install it"))
                        opacity: 0.7
                        wrapMode: Text.Wrap
                        Layout.fillWidth: true
                    }
                }
            }
        }

        Label {
            textFormat: Text.PlainText
            objectName: "status"
            text: catalog.status
            wrapMode: Text.Wrap
            Layout.fillWidth: true
            opacity: 0.8
        }
    }
}
