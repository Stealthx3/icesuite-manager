// P1's window: the channel's apps in a plain list, with install, update, repair and remove. P2 replaces this with the catalog,
// app pages, updates and settings.
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ApplicationWindow {
    id: window
    width: 720
    height: 520
    visible: true
    title: qsTr("IceSuite Manager")
    onClosing: close => { close.accepted = actions.mayClose() }

    // A new message, or one that moved, can't be answered at once: the second click of a double click would hit it unread.
    Timer { id: settling; interval: Qt.styleHints.mouseDoubleClickInterval + 250 }
    Connections {
        target: actions
        function onMessagesChanged() { settling.restart() }
        function onCloseNoticeChanged() { settling.restart() }
    }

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

        Frame {
            objectName: "closeNotice"
            visible: actions.closeNotice.length > 0
            Layout.fillWidth: true
            background: Rectangle { color: "#fff4ce"; border.color: "#c19c00"; radius: 4 }
            Label { textFormat: Text.PlainText; width: parent.width; text: actions.closeNotice; wrapMode: Text.Wrap; color: "#3b2f00" }
        }

        // what an app has to say: a question, a refusal or a result
        ListView {
            id: messages
            objectName: "messages"
            visible: count > 0
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(contentHeight, window.height / 2)
            clip: true
            spacing: 6
            model: actions.messages
            ScrollBar.vertical: ScrollBar {}
            delegate: Frame {
                id: message
                required property var modelData
                objectName: "message-" + modelData.app
                width: ListView.view.width
                background: Rectangle { color: "#eef4fb"; border.color: "#5b8db8"; radius: 4 }
                ColumnLayout {
                    anchors.fill: parent
                    Label { textFormat: Text.PlainText; text: message.modelData.text; wrapMode: Text.Wrap; color: "#102a43"; Layout.fillWidth: true }
                    Label {
                        visible: message.modelData.folder.length > 0
                        textFormat: Text.PlainText
                        text: qsTr("Old files may still be in: %1").arg(message.modelData.folder)
                        wrapMode: Text.WrapAnywhere
                        color: "#102a43"
                        Layout.fillWidth: true
                    }
                    Flow {
                        spacing: 6
                        Layout.fillWidth: true
                        Repeater {
                            model: message.modelData.offers
                            Button {
                                required property var modelData
                                objectName: "choice-" + message.modelData.app + "-" + modelData.choice
                                text: modelData.label
                                enabled: !settling.running
                                onClicked: actions.choose(message.modelData.app, message.modelData.number, modelData.choice)
                            }
                        }
                    }
                }
            }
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
                id: row
                required property string app
                required property string action
                required property bool removable
                readonly property string busy: actions.revision >= 0 ? actions.busyText(app) : ""
                readonly property bool downloading: actions.revision >= 0 && actions.isDownloading(app)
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
                        objectName: "note-" + row.app
                        text: note.length > 0 ? note : (installable ? "" : qsTr("Listed; the feed doesn't yet say how to install it"))
                        visible: text.length > 0
                        opacity: 0.7
                        wrapMode: Text.Wrap
                        Layout.fillWidth: true
                    }
                    RowLayout {
                        Label {
                            objectName: "busy-" + row.app
                            textFormat: Text.PlainText
                            text: row.busy
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                        }
                        Button {
                            objectName: "cancel-" + row.app
                            visible: row.downloading
                            text: qsTr("Cancel")
                            onClicked: actions.cancelDownload(row.app)
                        }
                        Button {
                            objectName: "action-" + row.app
                            visible: row.action.length > 0 && row.busy.length === 0
                            text: row.action === "update" ? qsTr("Update") : row.action === "repair" ? qsTr("Repair") : qsTr("Install")
                            onClicked: row.action === "repair" ? actions.askRepair(row.app) : actions.askInstall(row.app)
                        }
                        Button {
                            objectName: "remove-" + row.app
                            visible: row.removable && row.busy.length === 0
                            text: qsTr("Remove")
                            onClicked: actions.askRemove(row.app)
                        }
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
