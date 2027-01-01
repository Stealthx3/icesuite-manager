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
    onActiveChanged: if (active) catalog.opened()
    onClosing: close => { close.accepted = actions.mayClose() }

    // A new message, or one that moved, can't be answered at once: the second click of a double click would hit it unread.
    Timer { id: settling; interval: Qt.styleHints.mouseDoubleClickInterval + 250 }
    Connections {
        target: actions
        function onMessagesChanged() { settling.restart() }
        function onCloseNoticeChanged() { settling.restart() }
    }

    // Where the keyboard was last: also while another window is in front.
    property Item last: null
    onActiveFocusItemChanged: if (activeFocusItem) { last = activeFocusItem; Qt.callLater(reveal) }
    function holds(item: Item): bool {
        for (let at = last; item && at; at = at.parent) if (at === item) return true
        return false
    }
    function reveal() {
        for (const view of [messages, list]) {
            if (!activeFocusItem || !holds(view)) continue
            const top = activeFocusItem.mapToItem(view.contentItem, 0, 0).y, bottom = top + activeFocusItem.height
            if (bottom > view.contentY + view.height) view.contentY = bottom - view.height
            if (top < view.contentY) view.contentY = top
        }
    }
    function rowOf(app: string): Item {
        for (let i = 0; i < rows.count; ++i) if (rows.itemAt(i)?.app === app) return rows.itemAt(i)
        return null
    }

    // Enter works like the space bar, as people expect on Windows. A key that is held down never presses anything.
    component PushButton: Button {
        id: push
        // The style shows the keyboard only after a Tab; here it is often put somewhere for the person.
        background: Rectangle {
            implicitWidth: 100
            implicitHeight: 40
            color: push.down ? push.palette.mid : push.flat && !push.hovered ? "transparent" : push.palette.button
            border.color: "#0b5394"
            border.width: push.activeFocus ? 3 : 0
        }
        Keys.onPressed: event => {
            const enter = event.key === Qt.Key_Return || event.key === Qt.Key_Enter
            if (!enter && event.key !== Qt.Key_Space) { event.accepted = false; return }
            event.accepted = enter || event.isAutoRepeat
            if (enter && !event.isAutoRepeat) click()
        }
    }
    // For one app. When it goes, the keyboard stays at that app.
    component AppButton: PushButton {
        required property Item home
        required property string appName
        Accessible.name: qsTr("%1 %2", "button, app").arg(text).arg(appName)
        onVisibleChanged: if (!visible && focus) home.focus = true
    }
    component Notice: Frame {
        property alias text: words.text
        visible: text.length > 0
        Layout.fillWidth: true
        background: Rectangle { color: "#fff4ce"; border.color: "#c19c00"; radius: 4 }
        Label {
            id: words
            textFormat: Text.PlainText
            width: parent.width
            wrapMode: Text.Wrap
            color: "#3b2f00"
            onTextChanged: () => { if (words.text.length > 0) words.Accessible.announce(words.text) }
        }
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
            PushButton {
                id: refresh
                objectName: "refresh"
                flat: true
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

        Notice { objectName: "sourceNotice"; text: catalog.sourceNotice }
        Notice { objectName: "oldNotice"; text: catalog.oldNotice }
        Notice { objectName: "closeNotice"; text: actions.closeNotice }

        // what an app has to say: a question, a refusal or a result
        Flickable {
            id: messages
            objectName: "messages"
            visible: said.count > 0
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(contentHeight, window.height / 2)
            contentHeight: saidColumn.height
            clip: true
            ScrollBar.vertical: ScrollBar {}
            Column {
                id: saidColumn
                width: messages.width
                spacing: 6
                Repeater {
                    id: said
                    model: actions.messages
                    // It takes the keyboard from its app, or from nowhere. Someone who is elsewhere only hears it.
                    onItemAdded: (index, item) => {
                        if (!window.last || window.last === window.contentItem || window.holds(window.rowOf(item.app))) item.forceActiveFocus()
                        else item.announce()
                    }
                    onItemRemoved: (index, item) => { if (window.holds(item)) (window.rowOf(item.app) ?? refresh).forceActiveFocus() }
                    delegate: Frame {
                        id: message
                        required property string app
                        required property int number
                        required property string name
                        required property string text
                        required property string folder
                        required property var offers
                        required property bool isError
                        required property bool isCareful
                        readonly property string folderLine: folder.length > 0 ? qsTr("Old files may still be in: %1").arg(folder) : ""
                        readonly property string spoken: (isError ? qsTr("Error: %1").arg(text) : text) + (folderLine.length > 0 ? "\n" + folderLine : "")
                        function announce() { words.Accessible.announce(spoken) }
                        objectName: "message-" + app
                        width: saidColumn.width
                        background: Rectangle { color: message.isError ? "#fdf1f0" : "#eef4fb"; border.color: message.isError ? "#a4262c" : "#5b8db8"; border.width: words.activeFocus ? 2 : 1; radius: 4 }
                        ColumnLayout {
                            anchors.fill: parent
                            RowLayout {
                                visible: message.isError
                                spacing: 6
                                Rectangle {
                                    implicitWidth: 18
                                    implicitHeight: 18
                                    radius: 9
                                    color: "#a4262c"
                                    Label { anchors.centerIn: parent; text: "!"; color: "white"; font.bold: true; Accessible.ignored: true }
                                }
                                Label { objectName: "error-" + message.app; textFormat: Text.PlainText; text: qsTr("Error"); color: "#a4262c"; font.bold: true; Accessible.ignored: true }
                            }
                            // The keyboard comes here first, so that it is read before anything is pressed. Tab goes on to the buttons.
                            // A careful question starts on its no instead.
                            Label {
                                id: words
                                objectName: "text-" + message.app
                                focus: !message.isCareful
                                activeFocusOnTab: true
                                Accessible.role: message.isError ? Accessible.AlertMessage : Accessible.StaticText
                                Accessible.name: message.spoken
                                Accessible.focusable: true
                                textFormat: Text.PlainText
                                text: message.text
                                wrapMode: Text.Wrap
                                color: "#102a43"
                                Layout.fillWidth: true
                            }
                            Label {
                                visible: message.folderLine.length > 0
                                Accessible.ignored: true         // spoken with the text
                                textFormat: Text.PlainText
                                text: message.folderLine
                                wrapMode: Text.WrapAnywhere
                                color: "#102a43"
                                Layout.fillWidth: true
                            }
                            Flow {
                                spacing: 6
                                Layout.fillWidth: true
                                Repeater {
                                    model: message.offers
                                    PushButton {
                                        required property var modelData
                                        objectName: "choice-" + message.app + "-" + modelData.choice
                                        text: modelData.label
                                        Accessible.description: message.name
                                        // The no of a careful question: the keyboard starts here once it takes keys, and the question is said.
                                        readonly property bool startsHere: message.isCareful && modelData.isNo
                                        property bool said: false
                                        focus: startsHere
                                        onActiveFocusChanged: if (activeFocus && startsHere && !said) { said = true; message.announce() }
                                        enabled: !settling.running
                                        onClicked: actions.choose(message.app, message.number, modelData.choice)
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        Flickable {
            id: list
            objectName: "appList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentHeight: rowColumn.height
            clip: true
            ScrollBar.vertical: ScrollBar {}
            Column {
                id: rowColumn
                objectName: "apps"
                Accessible.role: Accessible.List
                Accessible.name: qsTr("Apps")
                width: list.width
                spacing: 6
                Repeater {
                    id: rows
                    model: catalog
                    // an app that is gone from the list: on to the one that took its place, or the last
                    onItemRemoved: (index, item) => { if (window.holds(item)) (rows.itemAt(Math.min(index, rows.count - 1)) ?? refresh).forceActiveFocus() }
                    delegate: Frame {
                        id: row
                        objectName: "row-" + app
                        Accessible.role: Accessible.ListItem
                        Accessible.name: name
                        required property string app
                        required property string action
                        required property bool removable
                        required property string name
                        required property string summary
                        required property string version
                        required property bool installable
                        required property string note
                        required property string installed
                        readonly property string busy: actions.revision >= 0 ? actions.busyText(app) : ""
                        readonly property bool downloading: actions.revision >= 0 && actions.isDownloading(app)
                        // what begins, but not every percent
                        onDownloadingChanged: if (downloading) heading.Accessible.announce(qsTr("Downloading %1").arg(name))
                        onBusyChanged: if (busy.length > 0 && !actions.isDownloading(app)) heading.Accessible.announce(qsTr("%1: %2", "app, what goes on").arg(name).arg(busy))
                        width: rowColumn.width
                        background: Rectangle { color: "transparent"; border.color: heading.activeFocus ? "#5b8db8" : "#bdbdbd"; border.width: heading.activeFocus ? 2 : 1 }
                        ColumnLayout {
                            anchors.fill: parent
                            RowLayout {
                                Label {
                                    id: heading
                                    objectName: "name-" + row.app
                                    focus: true
                                    activeFocusOnTab: activeFocus    // no stop of its own, but Tab goes on from here
                                    Accessible.focusable: true
                                    textFormat: Text.PlainText
                                    text: row.name
                                    font.bold: true
                                    Layout.fillWidth: true
                                }
                                Label { textFormat: Text.PlainText; text: row.version }
                            }
                            Label { textFormat: Text.PlainText; text: row.summary; visible: text.length > 0; wrapMode: Text.Wrap; Layout.fillWidth: true }
                            Label { textFormat: Text.PlainText; text: row.installed; visible: text.length > 0; wrapMode: Text.Wrap; Layout.fillWidth: true }
                            Label {
                                textFormat: Text.PlainText
                                objectName: "note-" + row.app
                                text: row.note.length > 0 ? row.note : (row.installable ? "" : qsTr("Listed; the feed doesn't yet say how to install it"))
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
                                AppButton {
                                    objectName: "cancel-" + row.app
                                    home: heading
                                    appName: row.name
                                    visible: row.downloading
                                    text: qsTr("Cancel")
                                    onClicked: actions.cancelDownload(row.app)
                                }
                                AppButton {
                                    objectName: "action-" + row.app
                                    home: heading
                                    appName: row.name
                                    visible: row.action.length > 0 && row.busy.length === 0
                                    text: row.action === "update" ? qsTr("Update") : row.action === "repair" ? qsTr("Repair") : qsTr("Install")
                                    onClicked: row.action === "repair" ? actions.askRepair(row.app) : actions.askInstall(row.app)
                                }
                                AppButton {
                                    objectName: "remove-" + row.app
                                    home: heading
                                    appName: row.name
                                    visible: row.removable && row.busy.length === 0
                                    text: qsTr("Remove")
                                    onClicked: actions.askRemove(row.app)
                                }
                            }
                        }
                    }
                }
            }
        }

        Label {
            textFormat: Text.PlainText
            id: status
            objectName: "status"
            text: catalog.status
            onTextChanged: () => status.Accessible.announce(status.text)
            wrapMode: Text.Wrap
            Layout.fillWidth: true
            opacity: 0.8
        }
    }
}
