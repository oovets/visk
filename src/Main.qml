pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import QtQuick.Templates as T
import QtMultimedia

ApplicationWindow {
    id: win
    objectName: "viskWindow"
    width: 366
    height: 486
    minimumWidth: 314
    minimumHeight: 370
    visible: false
    title: "Visk"
    flags: Qt.Window | Qt.FramelessWindowHint
    color: "transparent"

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property bool rightToLeft: Qt.locale(translator.language).textDirection === Qt.RightToLeft
    readonly property int textSize: theme.textSize
    readonly property color quiet: blend(theme.foreground, 0.69)
    readonly property color divider: blend(theme.foreground, 0.15)
    readonly property color raised: blend(theme.foreground, 0.065)
    readonly property color hovered: blend(theme.foreground, 0.105)
    readonly property color tint: blend(theme.accent, 0.18)
    readonly property var panes: backend.panes
    readonly property bool splitOpen: panes.length > 1
    readonly property bool inChat: backend.chatId !== "" && !setupVisible && !choosingSplit
    readonly property bool setupVisible: editingConnection || (!backend.configured && !connection.busy)
    readonly property bool popupOpen: help.visible || discardDialog.visible || aliasDialog.visible || connectionDialog.visible
    readonly property bool imageViewerOpen: fullImageWindow.visible
    readonly property bool mediaPlayerOpen: mediaWindow.visible
    property bool editingConnection: false
    property bool quitting: false
    property bool showTimestamps: false
    property bool showReactions: true
    property bool choosingSplit: false
    property bool searchOpen: false
    property var drafts: Object.create(null)
    property var replyDrafts: Object.create(null)
    property var failedDrafts: Object.create(null)
    readonly property var activeReply: replyDrafts[backend.chatId] || ({})
    property string lastDraftChat: ""
    property string displayedChat: ""

    function blend(color, opacity) {
        const base = theme.background
        return Qt.rgba(base.r * (1 - opacity) + color.r * opacity,
                       base.g * (1 - opacity) + color.g * opacity,
                       base.b * (1 - opacity) + color.b * opacity, 1)
    }

    function resizeWindow(step) {
        const maxWidth = Math.max(win.minimumWidth, win.screen.width - 32)
        const maxHeight = Math.max(win.minimumHeight, win.screen.height - 32)
        win.width = Math.min(maxWidth, Math.max(win.minimumWidth, win.width + 36 * step))
        win.height = Math.min(maxHeight, Math.max(win.minimumHeight, win.height + 48 * step))
    }

    function focusPage() {
        if (!win.visible || win.popupOpen)
            return
        if (win.inChat)
            composer.forceActiveFocus()
        else if (win.setupVisible)
            serverUrl.forceActiveFocus()
        else if (win.searchOpen)
            search.forceActiveFocus()
        else
            chatList.forceActiveFocus()
    }

    function openSearch() {
        if (win.inChat || win.setupVisible)
            win.showList()
        win.searchOpen = true
        win.focusPage()
    }

    function closeSearch() {
        win.searchOpen = false
        search.clear()
    }

    function showChat(id) {
        backend.openChat(id)
        if (backend.chatId === id)
            win.closeSearch()
        win.focusPage()
    }

    function selectChat(id) {
        if (!win.choosingSplit) {
            win.showChat(id)
            return
        }
        if (backend.openSplit(id))
            win.cancelSplitChoice()
    }

    function toggleSplit() {
        if (win.choosingSplit) {
            win.cancelSplitChoice()
        } else if (win.splitOpen) {
            backend.closeSplit()
            win.focusPage()
        } else if (win.inChat) {
            win.choosingSplit = true
            search.clear()
            chatList.currentIndex = 0
            win.focusPage()
        }
    }

    function cancelSplitChoice() {
        win.closeSearch()
        win.choosingSplit = false
        win.focusPage()
    }

    function openNotificationChat(id) {
        if (!id || win.quitting)
            return
        win.choosingSplit = false
        win.showChat(id)
        if (backend.chatId !== id)
            return

        win.closeImageViewer(false)
        win.closeMediaPlayer(false)
        win.editingConnection = false
        help.close()
        discardDialog.close()
        aliasDialog.close()
        connectionDialog.close()
        win.showVisk()
        win.focusPage()
    }

    function showList() {
        win.closeSearch()
        win.editingConnection = false
        win.choosingSplit = false
        backend.closeChat()
        win.focusPage()
    }

    function showSetup() {
        win.closeSearch()
        serverUrl.text = connection.serverUrl
        password.text = ""
        win.editingConnection = true
        win.focusPage()
    }

    function setReplyDraft(chatId, reply) {
        const next = Object.assign(Object.create(null), win.replyDrafts)
        if (reply && reply.id)
            next[chatId] = reply
        else
            delete next[chatId]
        win.replyDrafts = next
    }

    function startReply(chatId, chatTitle, message) {
        if (!message.canReply || !message.id)
            return
        const reply = {
            id: message.id,
            sender: message.mine ? qsTr("You") : message.sender || chatTitle,
            text: (message.text || "").replace(/\s+/g, " ").trim() || win.attachmentLabel(message)
        }
        if (backend.chatId !== chatId)
            win.showChat(chatId)
        if (backend.chatId === chatId) {
            win.setReplyDraft(chatId, reply)
            win.focusPage()
        }
    }

    function attachmentLabel(message) {
        if (message.images && message.images.length)
            return qsTr("Image")
        const file = message.files && message.files.length ? message.files[0] : null
        if (!file)
            return qsTr("Attachment")
        if (file.kind === "video")
            return qsTr("Video")
        if (file.kind === "audio")
            return qsTr("Audio")
        return file.name || qsTr("File")
    }

    function formatDuration(ms) {
        const total = Math.max(0, Math.floor((ms || 0) / 1000))
        const time = new Date(2000, 0, 1, 0, 0, total)
        return time.toLocaleTimeString(Qt.locale(translator.language), total >= 3600 ? "h:mm:ss" : "m:ss")
    }

    function cancelReply() {
        win.setReplyDraft(backend.chatId, null)
        win.restoreFailedDraft()
        win.focusPage()
    }

    function restoreFailedDraft() {
        const chatId = backend.chatId
        const pending = win.failedDrafts[chatId]
        if (!pending || composer.text.trim() || win.activeReply.id)
            return
        const failed = pending.shift()
        if (!pending.length)
            delete win.failedDrafts[chatId]
        win.setReplyDraft(chatId, failed.reply)
        composer.text = failed.text
        composer.cursorPosition = composer.length
    }

    function sendDraft() {
        const chatId = backend.chatId
        const text = composer.text
        if (win.inChat && text.trim() && backend.send(text, win.activeReply.id || "")) {
            win.setReplyDraft(chatId, null)
            composer.clear()
            win.restoreFailedDraft()
        }
    }

    function acceptSetup() {
        if (serverUrl.text.trim() && password.text && !connection.busy)
            connection.save(serverUrl.text.trim(), password.text)
    }

    function draftChat() {
        const hasDraft = id => (win.drafts[id] || "").trim() || win.failedDrafts[id]
        if (hasDraft(win.lastDraftChat))
            return win.lastDraftChat
        return Object.keys(win.drafts).find(hasDraft) || Object.keys(win.failedDrafts)[0]
    }

    function showVisk() {
        if (win.imageViewerOpen) {
            fullImageWindow.showFullScreen()
            fullImageWindow.requestActivate()
        } else if (win.mediaPlayerOpen) {
            mediaWindow.showFullScreen()
            mediaWindow.requestActivate()
        } else {
            if (win.visibility === Window.Minimized)
                win.showNormal()
            else
                win.show()
            win.requestActivate()
        }
    }

    function hideVisk() {
        if (win.imageViewerOpen)
            win.closeImageViewer(false)
        win.closeMediaPlayer(false)
        win.hide()
    }

    function openImageViewer(id) {
        if (!id || win.imageViewerOpen)
            return
        fullImageWindow.actualSize = false
        attachmentImages.openFull(id)
        fullImageWindow.showFullScreen()
        fullImageWindow.requestActivate()
        win.hide()
    }

    function closeImageViewer(restoreChat) {
        if (!win.imageViewerOpen)
            return
        if (restoreChat && !win.quitting) {
            win.show()
            win.requestActivate()
        }
        fullImageWindow.hide()
        attachmentImages.closeFull()
    }

    function openMediaPlayer(id) {
        if (!id || win.imageViewerOpen || win.mediaPlayerOpen)
            return
        attachmentMedia.open(id)
        mediaWindow.started = true
        mediaWindow.showFullScreen()
        mediaWindow.requestActivate()
        win.hide()
    }

    function closeMediaPlayer(restoreChat) {
        if (!win.mediaPlayerOpen)
            return
        if (restoreChat && !win.quitting) {
            win.show()
            win.requestActivate()
        }
        mediaWindow.hide()
        attachmentMedia.close()
    }

    function quitApp() {
        win.quitting = true
        Qt.quit()
    }

    function requestQuit() {
        if (backend.sending || win.quitting)
            return
        if (!win.draftChat()) {
            win.quitApp()
            return
        }
        help.close()
        aliasDialog.close()
        connectionDialog.close()
        win.closeImageViewer(false)
        win.closeMediaPlayer(false)
        win.showVisk()
        discardDialog.open()
    }

    onClosing: function(event) {
        if (!win.quitting) {
            event.accepted = false
            win.hideVisk()
        }
    }

    onVisibleChanged: {
        if (visible) {
            Qt.callLater(win.focusPage)
        } else {
            help.close()
            discardDialog.close()
            aliasDialog.close()
            connectionDialog.close()
        }
    }
    onInChatChanged: {
        backend.setConversationsVisible(inChat)
        Qt.callLater(win.focusPage)
    }
    onSetupVisibleChanged: Qt.callLater(win.focusPage)

    Connections {
        target: backend

        function onChatChanged() {
            if (win.displayedChat === backend.chatId)
                return
            aliasDialog.close()
            win.displayedChat = backend.chatId
            composer.text = win.drafts[backend.chatId] || ""
            win.restoreFailedDraft()
            if (!backend.chatId)
                win.choosingSplit = false
        }

        function onSendFailed(chatId, text, reply) {
            const draft = win.drafts[chatId] || ""
            const currentReply = win.replyDrafts[chatId] || ({})
            const failedReply = reply || ({})
            // Preserve a separate draft if the new text answers a different message.
            if ((draft.trim() || currentReply.id)
                && (currentReply.id || "") !== (failedReply.id || "")) {
                if (!win.failedDrafts[chatId])
                    win.failedDrafts[chatId] = []
                win.failedDrafts[chatId].push({text: text, reply: failedReply})
                return
            }
            win.setReplyDraft(chatId, failedReply)
            const restored = draft ? text + "\n" + draft : text
            if (chatId === backend.chatId) {
                const cursor = composer.cursorPosition
                composer.text = restored
                composer.cursorPosition = restored.length - draft.length + cursor
            } else {
                win.drafts[chatId] = restored
                win.lastDraftChat = chatId
            }
        }
    }

    Connections {
        target: connection
        function onSetupAccepted() {
            win.editingConnection = false
            password.clear()
            win.focusPage()
        }
    }

    Shortcut {
        sequence: "F1"
        enabled: !aliasDialog.visible && !connectionDialog.visible
        onActivated: help.opened ? help.close() : help.open()
    }
    Shortcut {
        sequence: "Ctrl+?"
        enabled: !aliasDialog.visible && !connectionDialog.visible
        onActivated: help.opened ? help.close() : help.open()
    }
    Shortcut {
        sequence: "F2"
        enabled: editAliasButton.visible && !win.popupOpen
        onActivated: aliasDialog.edit()
    }
    Shortcut { sequence: "Ctrl+Q"; enabled: !win.popupOpen; onActivated: win.requestQuit() }
    Shortcut { sequence: "Ctrl+W"; enabled: !win.popupOpen; onActivated: win.hide() }
    Shortcut { sequence: "Ctrl+T"; enabled: !win.popupOpen; onActivated: win.showTimestamps = !win.showTimestamps }
    Shortcut { sequence: "Ctrl+R"; enabled: !win.popupOpen; onActivated: win.showReactions = !win.showReactions }
    Shortcut { sequence: "Ctrl+Up"; enabled: !win.popupOpen; onActivated: win.resizeWindow(1) }
    Shortcut { sequence: "Ctrl+Down"; enabled: !win.popupOpen; onActivated: win.resizeWindow(-1) }
    Shortcut {
        sequence: "Ctrl+D"
        enabled: !win.popupOpen && (win.inChat || win.choosingSplit)
        onActivated: win.toggleSplit()
    }
    Shortcut {
        sequence: "Ctrl+F"
        enabled: backend.configured && !win.popupOpen
        onActivated: win.openSearch()
    }
    Shortcut {
        sequence: "Ctrl+K"
        enabled: backend.configured && !win.popupOpen
        onActivated: win.openSearch()
    }
    Shortcut {
        sequence: "Ctrl+Shift+R"
        enabled: backend.configured && !win.setupVisible && !win.popupOpen
        onActivated: backend.refresh()
    }
    Shortcut {
        sequence: "Escape"
        onActivated: {
            if (connectionDialog.visible)
                connectionDialog.close()
            else if (aliasDialog.visible)
                aliasDialog.close()
            else if (discardDialog.visible)
                discardDialog.close()
            else if (help.visible)
                help.close()
            else if (win.searchOpen) {
                win.closeSearch()
                win.focusPage()
            } else if (win.choosingSplit)
                win.cancelSplitChoice()
            else if (win.inChat && win.activeReply.id)
                win.cancelReply()
            else if (win.inChat || (win.editingConnection && backend.configured))
                win.showList()
            else
                win.hide()
        }
    }

    component Ink: Text {
        color: theme.foreground
        font.pixelSize: win.textSize
        renderType: Text.NativeRendering
        textFormat: Text.PlainText
    }

    component InlineAttachment: Rectangle {
        id: tile
        required property string attachmentId
        required property bool nearViewport
        // A video tile shows its poster frame, when there is one, and plays.
        property bool video: false
        property string fileName: ""
        property real fileSize: -1
        property bool completed: false
        property url imageSource: ""
        property bool unavailable: false
        readonly property bool shouldLoad: completed && win.visible && visible
                                           && nearViewport && attachmentId !== ""
        implicitHeight: Math.round(width * 0.62)
        color: win.raised
        radius: Math.min(theme.radius, 6)
        border.width: activeFocus || tileHover.hovered ? 1 : 0
        border.color: activeFocus ? theme.accent : win.divider
        activeFocusOnTab: shouldLoad
        Accessible.name: video ? qsTr("Play video") : qsTr("View full image")
        Accessible.description: video ? fileName : ""
        Accessible.role: Accessible.Button
        Accessible.onPressAction: tile.openFull()

        function openFull() {
            if (!shouldLoad)
                return
            if (video)
                win.openMediaPlayer(attachmentId)
            else
                win.openImageViewer(attachmentId)
        }

        function readCache() {
            imageSource = attachmentImages.source(attachmentId)
            unavailable = attachmentImages.failed(attachmentId)
        }

        function load() {
            if (!shouldLoad)
                return
            readCache()
            if (!imageSource.toString() && !unavailable)
                attachmentImages.request(attachmentId)
        }

        Component.onCompleted: completed = true
        onShouldLoadChanged: load()
        onAttachmentIdChanged: {
            imageSource = ""
            unavailable = false
            load()
        }

        Connections {
            target: attachmentImages
            function onChanged(id) {
                if (id === tile.attachmentId && tile.shouldLoad)
                    tile.readCache()
            }
        }

        TapHandler { onTapped: tile.openFull() }
        HoverHandler {
            id: tileHover
            cursorShape: tile.shouldLoad ? Qt.PointingHandCursor : Qt.ArrowCursor
        }
        Keys.onReturnPressed: tile.openFull()
        Keys.onEnterPressed: tile.openFull()
        Keys.onSpacePressed: tile.openFull()

        Image {
            id: attachmentPhoto
            objectName: tile.video ? "inlineVideoPoster" : "inlineMessageImage"
            anchors.fill: parent
            anchors.margins: 1
            source: tile.shouldLoad ? tile.imageSource : ""
            fillMode: Image.PreserveAspectFit
            asynchronous: true
            cache: false
            Accessible.name: qsTr("Attachment")
        }

        Ink {
            readonly property bool failedToLoad: tile.unavailable || attachmentPhoto.status === Image.Error
            anchors.fill: parent
            anchors.margins: 8
            anchors.topMargin: tile.video ? playBadge.y + playBadge.height + 4 : 8
            visible: tile.shouldLoad && attachmentPhoto.status !== Image.Ready
            // Without a poster frame a video still plays, so its tile names
            // the file instead of reporting a failure.
            text: tile.video
                  ? (failedToLoad ? [tile.fileName || qsTr("Video"),
                                     tile.fileSize >= 0 ? Qt.locale(translator.language).formattedDataSize(tile.fileSize, 1, Locale.DataSizeSIFormat) : ""]
                                        .filter(part => part !== "").join(" · ")
                                  : qsTr("Loading preview…"))
                  : failedToLoad ? qsTr("Image unavailable") : qsTr("Loading image…")
            color: win.quiet
            wrapMode: Text.Wrap
            elide: Text.ElideMiddle
            maximumLineCount: 2
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: tile.video ? Text.AlignTop : Text.AlignVCenter
        }

        Rectangle {
            id: playBadge
            objectName: "videoPlayBadge"
            visible: tile.video
            width: Math.round(Math.min(48, tile.height * 0.34))
            height: width
            radius: width / 2
            anchors.centerIn: parent
            color: Qt.rgba(0, 0, 0, 0.55)
            border.width: 1
            border.color: Qt.rgba(1, 1, 1, 0.7)

            Text {
                anchors.centerIn: parent
                anchors.horizontalCenterOffset: Math.round(parent.width * 0.05)
                text: "▶"
                color: "white"
                font.pixelSize: Math.round(parent.width * 0.42)
            }
        }
    }

    component FileAttachment: Rectangle {
        id: chip
        required property var file
        readonly property bool playable: file.playable === true
        readonly property string kind: file.kind || "file"
        readonly property string extension: {
            const name = file.name || ""
            const dot = name.lastIndexOf(".")
            return dot > 0 && name.length - dot <= 5 ? name.slice(dot + 1).toUpperCase() : ""
        }
        readonly property string kindLabel: kind === "video" ? qsTr("Video") : kind === "audio" ? qsTr("Audio") : qsTr("File")
        objectName: "fileAttachment"
        implicitHeight: Math.max(44, chipText.implicitHeight + 14)
        color: win.raised
        radius: Math.min(theme.radius, 6)
        border.width: activeFocus || (playable && chipHover.hovered) ? 1 : 0
        border.color: activeFocus ? theme.accent : win.divider
        activeFocusOnTab: playable
        Accessible.name: (playable ? (kind === "audio" ? qsTr("Play audio") : qsTr("Play video")) + ": " : "")
                         + (file.name || kindLabel)
        Accessible.role: playable ? Accessible.Button : Accessible.StaticText
        Accessible.onPressAction: chip.activate()

        function activate() {
            if (playable)
                win.openMediaPlayer(file.id)
        }

        TapHandler { enabled: chip.playable; onTapped: chip.activate() }
        HoverHandler {
            id: chipHover
            cursorShape: chip.playable ? Qt.PointingHandCursor : Qt.ArrowCursor
        }
        Keys.onReturnPressed: chip.activate()
        Keys.onEnterPressed: chip.activate()
        Keys.onSpacePressed: chip.activate()

        Rectangle {
            id: chipBadge
            anchors.left: parent.left
            anchors.leftMargin: 7
            anchors.verticalCenter: parent.verticalCenter
            width: 30
            height: 30
            radius: chip.playable ? width / 2 : Math.min(theme.radius, 4)
            color: chip.playable ? theme.accent : win.hovered

            Ink {
                anchors.centerIn: parent
                anchors.horizontalCenterOffset: chip.kind === "video" && chip.playable ? 1 : 0
                text: chip.kind === "video" ? "▶" : chip.kind === "audio" ? "♪" : chip.extension || "•"
                color: chip.playable ? theme.accentForeground : win.quiet
                font.pixelSize: chip.kind === "file" && chip.extension.length > 2 ? 9 : 13
                font.bold: chip.kind === "file"
            }
        }

        Column {
            id: chipText
            anchors.left: chipBadge.right
            anchors.right: parent.right
            anchors.leftMargin: 8
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter

            Ink {
                objectName: "fileAttachmentName"
                width: parent.width
                text: chip.file.name || chip.kindLabel
                elide: Text.ElideMiddle
            }

            Ink {
                width: parent.width
                text: [chip.file.size >= 0 ? Qt.locale(translator.language).formattedDataSize(chip.file.size, 1, Locale.DataSizeSIFormat) : "",
                       chip.kindLabel].filter(part => part !== "").join(" · ")
                color: win.quiet
                font.pixelSize: Math.max(10, win.textSize - 2)
                elide: Text.ElideRight
            }
        }
    }

    component LiveDot: Rectangle {
        radius: width / 2
        color: !backend.configured || backend.live ? theme.accent : win.quiet
        Accessible.ignored: !backend.configured
        Accessible.name: backend.live ? qsTr("Live") : qsTr("Live updates unavailable")
        Accessible.role: Accessible.Indicator
        ToolTip.visible: backend.configured && liveHover.hovered
        ToolTip.text: Accessible.name
        ToolTip.delay: 750
        HoverHandler { id: liveHover }
    }

    component Action: AbstractButton {
        id: action
        property bool filled: false
        property int iconSize: win.textSize
        property string description: text
        implicitWidth: Math.max(34, contentItem.implicitWidth + 18)
        implicitHeight: 34
        hoverEnabled: true
        Accessible.name: description
        ToolTip.visible: hovered && description !== text && description.length > 0
        ToolTip.text: description
        ToolTip.delay: 750

        background: Rectangle {
            radius: Math.min(theme.radius, 8)
            color: action.filled && action.enabled ? theme.accent
                   : action.hovered || action.activeFocus ? win.hovered
                   : action.filled ? win.raised : "transparent"
            border.width: action.activeFocus ? 1 : 0
            border.color: action.filled && action.enabled ? theme.accentForeground : theme.accent
        }

        contentItem: Ink {
            text: action.text
            color: action.filled && action.enabled ? theme.accentForeground
                   : action.enabled ? theme.foreground : win.quiet
            font.pixelSize: action.iconSize
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
    }

    component Field: T.TextField {
        id: field
        implicitHeight: 40
        leftPadding: 11
        rightPadding: 11
        font.pixelSize: win.textSize
        color: theme.foreground
        placeholderTextColor: win.quiet
        selectionColor: theme.accent
        selectedTextColor: theme.accentForeground
        verticalAlignment: TextInput.AlignVCenter
        selectByMouse: true
        background: Rectangle {
            objectName: field.objectName ? field.objectName + "Background" : ""
            implicitHeight: 40
            radius: Math.min(theme.radius, 8)
            color: win.raised
            border.color: win.divider
            border.width: 1
        }
        Ink {
            anchors.fill: parent
            anchors.leftMargin: field.leftPadding
            anchors.rightMargin: field.rightPadding
            text: field.placeholderText
            color: field.placeholderTextColor
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
            visible: !field.text && !field.inputMethodComposing
        }
    }


    component ConversationPane: ColumnLayout {
        id: pane
        required property var paneData
        property bool second: false
        readonly property string chatId: paneData.id || ""
        readonly property bool active: chatId !== "" && backend.chatId === chatId
        property var displayedMessages: []
        property string displayedId: ""
        property double displayedRevision: -1

        objectName: second ? "secondConversationPane" : "firstConversationPane"
        spacing: 0

        function updateMessages() {
            const id = pane.paneData.id || ""
            const revision = pane.paneData.messageRevision || 0
            if (id === pane.displayedId && revision === pane.displayedRevision)
                return

            const changedChat = id !== pane.displayedId
            pane.displayedId = id
            pane.displayedRevision = revision
            pane.displayedMessages = (pane.paneData.messages || []).slice().reverse()
            if (changedChat && messageList)
                messageList.positionViewAtBeginning()
        }

        onPaneDataChanged: updateMessages()
        Component.onCompleted: updateMessages()

        AbstractButton {
            id: paneHeader
            objectName: pane.second ? "secondPaneHeader" : "firstPaneHeader"
            Layout.fillWidth: true
            Layout.preferredHeight: Math.max(26, win.textSize + 10)
            visible: win.splitOpen
            text: pane.paneData.title || ""
            hoverEnabled: true
            leftPadding: 13
            rightPadding: 13
            Accessible.description: pane.active ? qsTr("Active conversation") : ""
            onClicked: win.showChat(pane.chatId)

            contentItem: Ink {
                text: paneHeader.text
                color: pane.active ? theme.foreground : win.quiet
                font.pixelSize: Math.max(11, win.textSize - 1)
                font.weight: Font.DemiBold
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideRight
            }

            background: Rectangle {
                color: pane.active ? win.tint : paneHeader.hovered ? win.hovered : win.raised
                border.width: paneHeader.activeFocus ? 1 : 0
                border.color: theme.accent

                Rectangle {
                    visible: pane.active
                    anchors.left: parent.left
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    anchors.topMargin: 5
                    anchors.bottomMargin: 5
                    width: 2
                    color: theme.accent
                }
            }
        }

        ListView {
            id: messageList
            objectName: pane.second ? "secondMessageList" : "messageList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.leftMargin: 13
            Layout.rightMargin: 13
            Layout.topMargin: win.splitOpen ? 4 : 7
            Layout.bottomMargin: win.splitOpen ? 4 : 7
            clip: true
            spacing: win.splitOpen ? 5 : 8
            topMargin: 4
            bottomMargin: 4
            cacheBuffer: 150
            verticalLayoutDirection: ListView.BottomToTop
            model: pane.displayedMessages
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            TapHandler {
                enabled: win.splitOpen && !pane.active
                gesturePolicy: TapHandler.DragThreshold
                onTapped: win.showChat(pane.chatId)
            }

            delegate: Item {
                id: messageRow
                required property var modelData
                readonly property bool outgoing: modelData.mine
                readonly property var images: modelData.images || []
                readonly property var files: modelData.files || []
                readonly property var videos: files.filter(file => file.kind === "video" && file.playable)
                readonly property var otherFiles: files.filter(file => !(file.kind === "video" && file.playable))
                readonly property var reactions: modelData.reactions || []
                readonly property string styledBody: modelData.styledText || ""
                readonly property var reply: modelData.reply || ({})
                readonly property bool canReply: modelData.canReply === true
                readonly property int replyGutter: replyButton.width + 6
                readonly property real bubbleWidthLimit: Math.min(width * 0.86, width - replyGutter)
                width: messageList.width
                height: messageBody.height

                HoverHandler { id: rowHover }

                Column {
                    id: messageBody
                    anchors.left: messageRow.outgoing ? undefined : parent.left
                    anchors.right: messageRow.outgoing ? parent.right : undefined
                    width: Math.max(messageBubble.width, messageQuote.width)
                    spacing: 4

                    Ink {
                        width: parent.width
                        text: messageRow.modelData.sender || ""
                        visible: text !== "" && !messageRow.outgoing
                        color: win.quiet
                        font.pixelSize: Math.max(10, win.textSize - 2)
                        elide: Text.ElideRight
                    }

                    Item {
                        id: messageQuote
                        objectName: "messageReply"
                        visible: quoteText.text !== ""
                        width: quoteText.text === "" ? 0
                             : Math.min(messageRow.bubbleWidthLimit,
                                        Math.max(messageBubble.width, quoteSender.implicitWidth + 8,
                                                 quoteText.implicitWidth + 8))
                        implicitHeight: quoteContent.implicitHeight

                        Rectangle {
                            anchors.left: parent.left
                            anchors.top: parent.top
                            anchors.bottom: parent.bottom
                            width: 2
                            radius: 1
                            color: win.divider
                        }

                        Column {
                            id: quoteContent
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.leftMargin: 8

                            Ink {
                                id: quoteSender
                                objectName: "messageReplySender"
                                width: parent.width
                                visible: text !== ""
                                text: (messageRow.reply.sender || "").replace(/\s+/g, " ").trim()
                                color: win.quiet
                                font.pixelSize: Math.max(10, win.textSize - 2)
                                font.bold: true
                                elide: Text.ElideRight
                            }

                            Ink {
                                id: quoteText
                                objectName: "messageReplyText"
                                width: parent.width
                                text: messageRow.reply.text || ""
                                color: win.quiet
                                font.pixelSize: Math.max(10, win.textSize - 2)
                                elide: Text.ElideRight
                            }
                        }
                    }

                    Rectangle {
                        id: messageBubble
                        objectName: "messageBubble"
                        width: Math.min(messageRow.bubbleWidthLimit,
                                        Math.max(messageRow.images.length || messageRow.videos.length ? 248
                                                 : messageRow.files.length ? 220 : 54,
                                                 bubbleText.implicitWidth + 20))
                        x: messageRow.outgoing !== win.rightToLeft ? messageBody.width - width : 0
                        implicitHeight: bubbleContent.implicitHeight + 15
                        color: messageRow.outgoing ? win.tint : win.raised
                        radius: Math.max(8, Math.min(theme.radius, 12))

                        Column {
                            id: bubbleContent
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 10
                            anchors.topMargin: 7
                            spacing: 7

                            Ink {
                                id: bubbleText
                                objectName: "messageBodyText"
                                width: parent.width
                                visible: text !== ""
                                textFormat: messageRow.styledBody ? Text.StyledText : Text.PlainText
                                text: messageRow.styledBody || messageRow.modelData.text || ""
                                wrapMode: Text.Wrap
                                linkColor: theme.accent
                                onLinkActivated: link => {
                                    if (win.splitOpen && !pane.active)
                                        win.showChat(pane.chatId)
                                    backend.openLink(link)
                                }
                                HoverHandler {
                                    cursorShape: bubbleText.hoveredLink ? Qt.PointingHandCursor : Qt.ArrowCursor
                                }
                            }

                            Repeater {
                                model: messageRow.images
                                delegate: InlineAttachment {
                                    id: tileDelegate
                                    required property string modelData
                                    attachmentId: modelData
                                    width: bubbleContent.width
                                    nearViewport: {
                                        if (!messageRow || !messageBody || !messageBubble || !bubbleContent
                                             || !tileDelegate || !messageList)
                                            return false
                                        const top = messageRow.y + messageBody.y + messageBubble.y
                                                    + bubbleContent.y + tileDelegate.y
                                        const start = messageList.contentY - messageList.cacheBuffer
                                        const end = messageList.contentY + messageList.height + messageList.cacheBuffer
                                        return top + height >= start && top <= end
                                    }
                                }
                            }

                            Repeater {
                                model: messageRow.videos
                                delegate: InlineAttachment {
                                    id: videoDelegate
                                    required property var modelData
                                    attachmentId: modelData.id
                                    video: true
                                    fileName: modelData.name || ""
                                    fileSize: modelData.size >= 0 ? modelData.size : -1
                                    width: bubbleContent.width
                                    nearViewport: {
                                        if (!messageRow || !messageBody || !messageBubble || !bubbleContent
                                             || !videoDelegate || !messageList)
                                            return false
                                        const top = messageRow.y + messageBody.y + messageBubble.y
                                                    + bubbleContent.y + videoDelegate.y
                                        const start = messageList.contentY - messageList.cacheBuffer
                                        const end = messageList.contentY + messageList.height + messageList.cacheBuffer
                                        return top + height >= start && top <= end
                                    }
                                }
                            }

                            Repeater {
                                model: messageRow.otherFiles
                                delegate: FileAttachment {
                                    required property var modelData
                                    file: modelData
                                    width: bubbleContent.width
                                }
                            }
                        }
                    }

                    Flow {
                        objectName: "messageReactions"
                        visible: win.showReactions && messageRow.reactions.length > 0
                        width: messageRow.bubbleWidthLimit
                        x: messageRow.outgoing !== win.rightToLeft ? messageBody.width - width : 0
                        layoutDirection: messageRow.outgoing ? Qt.RightToLeft : Qt.LeftToRight
                        spacing: 4
                        Accessible.name: qsTr("Reactions")
                        Accessible.role: Accessible.Grouping

                        Repeater {
                            model: win.showReactions ? messageRow.reactions : []
                            delegate: Rectangle {
                                id: reactionChip
                                required property var modelData
                                implicitWidth: reactionText.implicitWidth + 12
                                implicitHeight: Math.max(19, reactionText.implicitHeight + 4)
                                radius: Math.min(theme.radius, 8)
                                color: win.raised
                                Accessible.name: reactionText.text
                                Accessible.role: Accessible.StaticText

                                Ink {
                                    id: reactionText
                                    anchors.centerIn: parent
                                    font.pixelSize: Math.max(11, win.textSize - 1)
                                    Accessible.ignored: true
                                    text: {
                                        const reaction = reactionChip.modelData
                                        if (reaction.count > 1)
                                            return reaction.emoji + " " + reaction.count.toLocaleString(
                                                Qt.locale(translator.language), "f", 0)
                                        return reaction.emoji
                                    }
                                }
                            }
                        }
                    }

                    Ink {
                        objectName: "messageTimestamp"
                        width: parent.width
                        elide: Text.ElideRight
                        text: {
                            const time = messageRow.modelData.time
                            return time && !isNaN(time.getTime())
                                   ? time.toLocaleTimeString(Qt.locale(translator.language), Locale.ShortFormat)
                                   : ""
                        }
                        visible: win.showTimestamps && text !== ""
                        color: win.quiet
                        font.pixelSize: Math.max(10, win.textSize - 2)
                        horizontalAlignment: messageRow.outgoing ? Text.AlignRight : Text.AlignLeft
                    }
                }

                Action {
                    id: replyButton
                    objectName: "messageReplyButton"
                    visible: messageRow.canReply
                    width: 27
                    height: 26
                    x: messageBody.x + messageBubble.x
                        + (messageRow.outgoing !== win.rightToLeft ? -width - 3 : messageBubble.width + 3)
                    y: messageBody.y + messageBubble.y
                    opacity: rowHover.hovered || hovered || activeFocus ? 1 : 0
                    text: win.rightToLeft ? "↪" : "↩"
                    description: qsTr("Reply")
                    focusPolicy: Qt.StrongFocus
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                    onClicked: win.startReply(pane.chatId, pane.paneData.title || "", messageRow.modelData)
                }
            }

            Ink {
                visible: messageList.count === 0
                anchors.centerIn: parent
                width: parent.width - 14
                text: pane.paneData.loading ? qsTr("Loading messages…") : qsTr("No messages yet")
                color: win.quiet
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
            }
        }
    }

    Rectangle {
        anchors.fill: parent
        color: theme.background
        radius: theme.radius
        border.color: win.divider
        border.width: 1
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 1
        spacing: 0

        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        RowLayout {
            Layout.fillWidth: true
            Layout.preferredHeight: 52
            Layout.leftMargin: 13
            Layout.rightMargin: 12
            spacing: 6

            Action {
                visible: win.inChat || win.choosingSplit || (win.editingConnection && backend.configured)
                text: win.rightToLeft ? "›" : "‹"
                description: qsTr("Conversations")
                iconSize: win.textSize + 10
                onClicked: win.choosingSplit ? win.cancelSplitChoice() : win.showList()
            }

            LiveDot {
                visible: !win.inChat && !win.choosingSplit && !(win.editingConnection && backend.configured)
                Layout.leftMargin: 4
                Layout.rightMargin: 5
                Layout.preferredHeight: 8
                Layout.preferredWidth: 8
            }

            Ink {
                Layout.fillWidth: true
                text: win.choosingSplit ? qsTr("Choose a second conversation")
                      : win.inChat && !win.splitOpen ? backend.chatTitle : "Visk"
                font.weight: Font.DemiBold
                font.pixelSize: win.textSize + 2
                elide: Text.ElideRight
            }

            LiveDot {
                visible: win.inChat
                Layout.preferredHeight: 5
                Layout.preferredWidth: 5
                Layout.rightMargin: 5
            }

            Action {
                id: editAliasButton
                objectName: "editAliasButton"
                visible: win.inChat && backend.canAliasActiveContact
                text: "✎"
                description: qsTr("Edit contact alias")
                iconSize: win.textSize + 5
                onClicked: aliasDialog.edit()
            }

            Action {
                objectName: "splitButton"
                visible: win.inChat
                description: win.splitOpen ? qsTr("Close split view") : qsTr("Split view")
                onClicked: win.toggleSplit()

                contentItem: Item {
                    implicitWidth: 16
                    implicitHeight: 16

                    Rectangle {
                        id: splitIcon
                        anchors.centerIn: parent
                        width: 16
                        height: 14
                        radius: 2
                        color: "transparent"
                        border.color: win.splitOpen ? theme.accent : theme.foreground
                        border.width: 1

                        Rectangle {
                            anchors.centerIn: parent
                            width: splitIcon.width - 2
                            height: 1
                            color: splitIcon.border.color
                        }
                    }
                }
            }

            Action {
                objectName: "settingsButton"
                visible: backend.configured && !win.setupVisible && !win.inChat && !win.choosingSplit
                enabled: !backend.sending
                text: "⋯"
                description: qsTr("Connection settings")
                iconSize: win.textSize + 7
                onClicked: connectionDialog.openProvider(false)
            }

            Action {
                objectName: "hideButton"
                text: "×"
                description: qsTr("Hide")
                iconSize: win.textSize + 8
                onClicked: win.hide()
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: win.divider
        }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: win.setupVisible ? 0 : win.inChat ? 2 : 1

            Item {
                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 17
                    spacing: 10

                    Ink {
                        Layout.topMargin: 4
                        Layout.fillWidth: true
                        text: qsTr("Connect to BlueBubbles")
                        font.pixelSize: win.textSize + 6
                        font.weight: Font.DemiBold
                        wrapMode: Text.Wrap
                    }

                    Ink {
                        Layout.fillWidth: true
                        Layout.topMargin: 6
                        text: qsTr("Server address")
                        color: win.quiet
                    }

                    Field {
                        id: serverUrl
                        objectName: "serverUrlField"
                        Layout.fillWidth: true
                        text: connection.serverUrl
                        placeholderText: "https://"
                        Accessible.name: qsTr("Server address")
                        inputMethodHints: Qt.ImhUrlCharactersOnly | Qt.ImhNoPredictiveText
                        onAccepted: password.forceActiveFocus()
                    }

                    Ink {
                        Layout.fillWidth: true
                        Layout.topMargin: 4
                        text: qsTr("Password")
                        color: win.quiet
                    }

                    Field {
                        id: password
                        objectName: "passwordField"
                        Layout.fillWidth: true
                        echoMode: TextInput.Password
                        Accessible.name: qsTr("Password")
                        onAccepted: win.acceptSetup()
                    }

                    Action {
                        Layout.fillWidth: true
                        Layout.topMargin: 4
                        filled: true
                        text: connection.busy ? qsTr("Connecting…") : qsTr("Connect")
                        enabled: serverUrl.text.trim() !== "" && password.text !== "" && !connection.busy
                        onClicked: win.acceptSetup()
                    }

                    Action {
                        objectName: "telegramSetupButton"
                        Layout.fillWidth: true
                        Layout.topMargin: 4
                        text: qsTr("Telegram")
                        onClicked: connectionDialog.openProvider(true)
                    }

                    Item { Layout.fillHeight: true }
                }
            }

            Item {
                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 12
                    spacing: 9

                    Field {
                        id: search
                        objectName: "chatSearch"
                        Layout.fillWidth: true
                        placeholderText: qsTr("Find a conversation")
                        Accessible.name: placeholderText
                        visible: win.searchOpen
                        enabled: backend.configured
                        onTextChanged: chatList.currentIndex = 0
                        onAccepted: chatList.openSelection()
                        Keys.onUpPressed: chatList.decrementCurrentIndex()
                        Keys.onDownPressed: chatList.incrementCurrentIndex()
                    }

                    ListView {
                        id: chatList
                        objectName: "chatList"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        spacing: 3
                        currentIndex: 0
                        onCountChanged: if (count && currentIndex < 0) currentIndex = 0
                        activeFocusOnTab: true
                        keyNavigationWraps: true
                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                        readonly property var visibleChats: {
                            const term = search.text.trim().toLocaleLowerCase()
                            return backend.chats.filter(chat =>
                                (!win.choosingSplit || chat.id !== backend.chatId)
                                && (!term || chat.title.toLocaleLowerCase().includes(term)))
                        }
                        model: visibleChats
                        Keys.onReturnPressed: chatList.openSelection()
                        Keys.onEnterPressed: chatList.openSelection()

                        function openSelection() {
                            const chat = visibleChats[Math.max(0, currentIndex)]
                            if (chat)
                                win.selectChat(chat.id)
                        }

                        delegate: AbstractButton {
                            id: chatRow
                            required property var modelData
                            required property int index
                            readonly property string service: modelData.service || ""
                            readonly property bool unread: modelData.unread === true
                            width: chatList.width
                            height: 54
                            leftPadding: 12
                            rightPadding: 11
                            hoverEnabled: true
                            focusPolicy: Qt.ClickFocus
                            Accessible.name: modelData.title
                            Accessible.description: [service, unread ? qsTr("Unread") : ""].filter(Boolean).join(" · ")
                            onClicked: {
                                chatList.currentIndex = index
                                win.selectChat(modelData.id)
                            }
                            background: Rectangle {
                                radius: Math.min(theme.radius, 8)
                                color: chatRow.ListView.isCurrentItem ? win.raised
                                       : chatRow.hovered ? win.hovered : "transparent"
                                border.width: chatRow.activeFocus ? 1 : 0
                                border.color: theme.accent
                            }
                            contentItem: RowLayout {
                                spacing: 8

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 3
                                    Ink {
                                        Layout.fillWidth: true
                                        text: chatRow.modelData.title
                                        font.weight: Font.DemiBold
                                        elide: Text.ElideRight
                                        maximumLineCount: 1
                                    }
                                    Ink {
                                        Layout.fillWidth: true
                                        text: (chatRow.modelData.preview || "").replace(/\s+/g, " ")
                                        color: win.quiet
                                        font.pixelSize: Math.max(10, win.textSize - 1)
                                        elide: Text.ElideRight
                                        maximumLineCount: 1
                                        visible: text !== ""
                                    }
                                }

                                Ink {
                                    visible: text !== ""
                                    text: chatRow.service
                                    color: win.quiet
                                    font.pixelSize: Math.max(10, win.textSize - 2)
                                }

                                Rectangle {
                                    objectName: "unreadDot"
                                    visible: chatRow.unread
                                    Layout.preferredHeight: 6
                                    Layout.preferredWidth: 6
                                    radius: 3
                                    color: theme.accent
                                }

                                Ink {
                                    text: win.rightToLeft ? "‹" : "›"
                                    font.pixelSize: win.textSize + 6
                                    color: win.quiet
                                }
                            }
                        }

                        Ink {
                            visible: chatList.count === 0
                            anchors.centerIn: parent
                            width: parent.width - 22
                            text: connection.busy ? qsTr("Connecting…")
                                  : backend.loading ? qsTr("Loading conversations…")
                                  : backend.chats.length > 0 ? qsTr("No matching conversations")
                                  : qsTr("No conversations")
                            color: win.quiet
                            wrapMode: Text.Wrap
                            horizontalAlignment: Text.AlignHCenter
                        }
                    }
                }
            }

            Item {
                ColumnLayout {
                    anchors.fill: parent
                    spacing: 0

                    ConversationPane {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        Layout.preferredHeight: 1
                        paneData: win.panes[0] || ({})
                    }

                    Rectangle {
                        visible: win.splitOpen
                        Layout.fillWidth: true
                        Layout.preferredHeight: 1
                        color: win.divider
                    }

                    ConversationPane {
                        visible: win.splitOpen
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        Layout.preferredHeight: 1
                        second: true
                        paneData: win.panes[1] || ({})
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 1
                        color: win.divider
                    }

                    RowLayout {
                        objectName: "replyDraftPreview"
                        visible: Boolean(win.activeReply.id)
                        Layout.fillWidth: true
                        Layout.leftMargin: 11
                        Layout.rightMargin: 11
                        Layout.topMargin: 7
                        spacing: 7

                        Rectangle {
                            Layout.fillHeight: true
                            Layout.topMargin: 3
                            Layout.bottomMargin: 3
                            Layout.preferredWidth: 2
                            radius: 1
                            color: win.divider
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 0

                            Ink {
                                Layout.fillWidth: true
                                text: win.activeReply.sender
                                      ? qsTr("Replying to %1").arg(win.activeReply.sender) : qsTr("Reply")
                                color: win.quiet
                                font.pixelSize: Math.max(10, win.textSize - 2)
                                font.bold: true
                                elide: Text.ElideRight
                            }

                            Ink {
                                objectName: "replyDraftText"
                                Layout.fillWidth: true
                                text: win.activeReply.text || ""
                                color: win.quiet
                                font.pixelSize: Math.max(10, win.textSize - 2)
                                elide: Text.ElideRight
                            }
                        }

                        Action {
                            objectName: "cancelReplyButton"
                            Layout.preferredWidth: 27
                            Layout.preferredHeight: 26
                            text: "×"
                            description: qsTr("Cancel reply")
                            onClicked: win.cancelReply()
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        Layout.margins: 11
                        Layout.topMargin: win.activeReply.id ? 4 : 11
                        spacing: 7

                        ScrollView {
                            Layout.fillWidth: true
                            Layout.preferredHeight: Math.max(41, Math.min(win.splitOpen ? 82 : 115, composer.contentHeight + 19))
                            clip: true
                            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

                            background: Rectangle {
                                objectName: "composerBackground"
                                color: win.raised
                                radius: Math.min(theme.radius, 8)
                                border.width: 1
                                border.color: win.divider
                            }

                            TextArea {
                                id: composer
                                objectName: "composer"
                                leftPadding: 11
                                rightPadding: 11
                                topPadding: 10
                                bottomPadding: 8
                                wrapMode: TextEdit.Wrap
                                textFormat: TextEdit.PlainText
                                font.pixelSize: win.textSize
                                Accessible.name: win.splitOpen ? qsTr("Message to %1").arg(backend.chatTitle) : qsTr("Message")
                                color: theme.foreground
                                selectByMouse: true
                                background: null

                                onTextChanged: {
                                    if (backend.chatId) {
                                        win.drafts[backend.chatId] = text
                                        if (text.trim())
                                            win.lastDraftChat = backend.chatId
                                        else if (win.failedDrafts[backend.chatId])
                                            Qt.callLater(win.restoreFailedDraft)
                                    }
                                }
                                Keys.onPressed: function(event) {
                                    if (inputMethodComposing || selectedText.length
                                        || (event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)))
                                        return
                                    const position = composerEdits.substituteEmoticon(textDocument, cursorPosition, event.text)
                                    if (position >= 0) {
                                        cursorPosition = position
                                        event.accepted = true
                                    }
                                }
                                Keys.onReturnPressed: function(event) {
                                    event.accepted = !composer.inputMethodComposing && !(event.modifiers & Qt.ShiftModifier)
                                    if (event.accepted)
                                        win.sendDraft()
                                }
                                Keys.onEnterPressed: function(event) {
                                    event.accepted = !composer.inputMethodComposing && !(event.modifiers & Qt.ShiftModifier)
                                    if (event.accepted)
                                        win.sendDraft()
                                }
                            }
                        }

                        Action {
                            objectName: "sendButton"
                            Layout.preferredHeight: 41
                            Layout.preferredWidth: 42
                            Layout.alignment: Qt.AlignBottom
                            filled: true
                            text: "↑"
                            description: qsTr("Send")
                            iconSize: win.textSize + 7
                            enabled: composer.text.trim() !== ""
                            onClicked: win.sendDraft()
                        }
                    }
                }
            }
        }

        Ink {
            Layout.fillWidth: true
            Layout.leftMargin: 14
            Layout.rightMargin: 14
            Layout.bottomMargin: visible ? 11 : 0
            visible: text !== ""
            text: backend.error || connection.warning
            color: win.quiet
            wrapMode: Text.Wrap
        }
    }

    Window {
        id: fullImageWindow
        objectName: "fullImageWindow"
        transientParent: null
        screen: win.screen
        flags: Qt.Window | Qt.FramelessWindowHint
        visible: false
        title: qsTr("Image")
        color: theme.background
        property bool actualSize: false

        function toggleImageSize() {
            actualSize = !actualSize
            fullImageViewport.contentX = (fullImageViewport.contentWidth - fullImageViewport.width) / 2
            fullImageViewport.contentY = (fullImageViewport.contentHeight - fullImageViewport.height) / 2
        }

        onClosing: function(event) {
            if (!win.quitting) {
                event.accepted = false
                win.closeImageViewer(true)
            }
        }

        Shortcut { sequence: "Escape"; onActivated: win.closeImageViewer(true) }
        Shortcut { sequence: "Ctrl+W"; onActivated: win.closeImageViewer(true) }
        Shortcut { sequence: "Ctrl+Q"; onActivated: win.requestQuit() }

        ColumnLayout {
            anchors.fill: parent
            spacing: 0
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            RowLayout {
                Layout.fillWidth: true
                Layout.margins: 8
                spacing: 6

                Item { Layout.fillWidth: true }

                Action {
                    objectName: "imageSizeButton"
                    visible: fullImagePhoto.status === Image.Ready
                    text: fullImageWindow.actualSize ? qsTr("Fit") : qsTr("100%")
                    onClicked: fullImageWindow.toggleImageSize()
                }

                Action {
                    text: "×"
                    description: qsTr("Back to conversation")
                    iconSize: win.textSize + 8
                    onClicked: win.closeImageViewer(true)
                }
            }

            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                Flickable {
                    id: fullImageViewport
                    anchors.fill: parent
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    contentWidth: Math.max(width, fullImagePhoto.width)
                    contentHeight: Math.max(height, fullImagePhoto.height)
                    ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AsNeeded }
                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                    Image {
                        id: fullImagePhoto
                        objectName: "fullImagePhoto"
                        readonly property real scaleToFit: status === Image.Ready
                                                           ? Math.min(fullImageViewport.width / sourceSize.width,
                                                                      fullImageViewport.height / sourceSize.height)
                                                           : 0
                        readonly property real displayScale: fullImageWindow.actualSize ? 1 : scaleToFit
                        x: Math.max(0, (fullImageViewport.width - width) / 2)
                        y: Math.max(0, (fullImageViewport.height - height) / 2)
                        width: sourceSize.width * displayScale
                        height: sourceSize.height * displayScale
                        source: fullImageWindow.visible ? attachmentImages.fullSource : ""
                        fillMode: Image.PreserveAspectFit
                        asynchronous: true
                        cache: false
                        Accessible.name: qsTr("Attachment")
                    }
                }

                Ink {
                    anchors.fill: parent
                    anchors.margins: 12
                    visible: fullImagePhoto.status !== Image.Ready
                    text: attachmentImages.fullFailed || fullImagePhoto.status === Image.Error
                          ? qsTr("Image unavailable") : qsTr("Loading image…")
                    color: win.quiet
                    wrapMode: Text.Wrap
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
            }
        }
    }

    Window {
        id: mediaWindow
        objectName: "mediaWindow"
        transientParent: null
        screen: win.screen
        flags: Qt.Window | Qt.FramelessWindowHint
        visible: false
        title: attachmentMedia.kind === "audio" ? qsTr("Audio") : qsTr("Video")
        color: theme.background
        // Qt Multimedia probes the GPU's decoders when the first player is
        // made, so the player waits for the first video and then stays.
        property bool started: false
        readonly property var player: mediaLoader.item

        onClosing: function(event) {
            if (!win.quitting) {
                event.accepted = false
                win.closeMediaPlayer(true)
            }
        }

        Shortcut { sequence: "Escape"; onActivated: win.closeMediaPlayer(true) }
        Shortcut { sequence: "Ctrl+W"; onActivated: win.closeMediaPlayer(true) }
        Shortcut { sequence: "Ctrl+Q"; onActivated: win.requestQuit() }
        Shortcut {
            sequences: ["Space", "K"]
            enabled: mediaWindow.player !== null
            onActivated: mediaWindow.player.toggle()
        }
        Shortcut {
            sequence: "Left"
            enabled: mediaWindow.player !== null
            onActivated: mediaWindow.player.skip(win.rightToLeft ? 5000 : -5000)
        }
        Shortcut {
            sequence: "Right"
            enabled: mediaWindow.player !== null
            onActivated: mediaWindow.player.skip(win.rightToLeft ? -5000 : 5000)
        }
        Shortcut {
            sequence: "M"
            enabled: mediaWindow.player !== null
            onActivated: mediaWindow.player.toggleMute()
        }

        ColumnLayout {
            anchors.fill: parent
            spacing: 0
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            RowLayout {
                Layout.fillWidth: true
                Layout.margins: 8
                spacing: 6

                Ink {
                    objectName: "mediaTitle"
                    Layout.fillWidth: true
                    Layout.leftMargin: 6
                    text: attachmentMedia.name
                    color: win.quiet
                    elide: Text.ElideMiddle
                }

                Action {
                    text: "×"
                    description: qsTr("Back to conversation")
                    iconSize: win.textSize + 8
                    onClicked: win.closeMediaPlayer(true)
                }
            }

            Loader {
                id: mediaLoader
                Layout.fillWidth: true
                Layout.fillHeight: true
                active: mediaWindow.started
                sourceComponent: mediaPlayerView
            }
        }

        Component {
            id: mediaPlayerView

            Item {
                id: playerView
                objectName: "mediaPlayerView"
                readonly property bool playing: player.playbackState === MediaPlayer.PlayingState
                readonly property bool broken: player.error !== MediaPlayer.NoError
                readonly property bool audioOnly: attachmentMedia.kind === "audio" || (player.mediaStatus >= MediaPlayer.LoadedMedia && !player.hasVideo)

                function toggle() {
                    if (!player.source.toString() || playerView.broken)
                        return
                    if (playerView.playing)
                        player.pause()
                    else
                        player.play()
                }

                function skip(delta) {
                    if (player.seekable)
                        player.position = Math.max(0, Math.min(player.duration, player.position + delta))
                }

                function toggleMute() {
                    sound.muted = !sound.muted
                }

                MediaPlayer {
                    id: player
                    objectName: "mediaPlayer"
                    source: mediaWindow.visible ? attachmentMedia.source : ""
                    audioOutput: AudioOutput { id: sound }
                    videoOutput: videoFrame
                    onSourceChanged: {
                        if (source.toString())
                            play()
                    }
                }

                ColumnLayout {
                    anchors.fill: parent
                    spacing: 0

                    Item {
                        Layout.fillWidth: true
                        Layout.fillHeight: true

                        VideoOutput {
                            id: videoFrame
                            objectName: "mediaVideo"
                            anchors.fill: parent
                            visible: !playerView.audioOnly && !playerView.broken
                            fillMode: VideoOutput.PreserveAspectFit
                        }

                        TapHandler {
                            enabled: !playerView.audioOnly
                            onTapped: playerView.toggle()
                        }

                        Ink {
                            anchors.centerIn: parent
                            visible: playerView.audioOnly && attachmentMedia.source.toString() !== "" && !playerView.broken
                            text: "♪"
                            color: theme.accent
                            font.pixelSize: Math.round(Math.min(parent.width, parent.height) * 0.3)
                        }

                        Ink {
                            objectName: "mediaStatus"
                            anchors.fill: parent
                            anchors.margins: 12
                            visible: text !== ""
                            text: {
                                if (attachmentMedia.failed && attachmentMedia.tooLarge)
                                    return qsTr("This file is too large to play here.")
                                if (attachmentMedia.failed || playerView.broken)
                                    return attachmentMedia.kind === "audio" ? qsTr("Audio unavailable") : qsTr("Video unavailable")
                                if (attachmentMedia.loading)
                                    return attachmentMedia.progress > 0
                                           ? qsTr("Downloading… %1%").arg(Math.round(attachmentMedia.progress * 100)
                                                                             .toLocaleString(Qt.locale(translator.language), "f", 0))
                                           : qsTr("Downloading…")
                                return ""
                            }
                            color: win.quiet
                            wrapMode: Text.Wrap
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                    }

                    RowLayout {
                        objectName: "mediaControls"
                        Layout.fillWidth: true
                        Layout.margins: 8
                        spacing: 8
                        enabled: attachmentMedia.source.toString() !== "" && !playerView.broken

                        Action {
                            objectName: "mediaPlayButton"
                            text: playerView.playing ? "❚❚" : "▶"
                            description: playerView.playing ? qsTr("Pause (Space)") : qsTr("Play (Space)")
                            onClicked: playerView.toggle()
                        }

                        Ink {
                            text: win.formatDuration(player.position)
                            color: win.quiet
                            font.features: { "tnum": 1 }
                        }

                        Slider {
                            id: seekBar
                            objectName: "mediaSeekBar"
                            Layout.fillWidth: true
                            from: 0
                            to: Math.max(1, player.duration)
                            enabled: player.seekable
                            Accessible.name: qsTr("Position")
                            onMoved: player.position = value

                            // Follows playback, except while it is being dragged.
                            Binding on value {
                                value: player.position
                                when: !seekBar.pressed
                                restoreMode: Binding.RestoreNone
                            }
                        }

                        Ink {
                            text: win.formatDuration(player.duration)
                            color: win.quiet
                            font.features: { "tnum": 1 }
                        }

                        Action {
                            objectName: "mediaMuteButton"
                            text: sound.muted ? qsTr("Unmute") : qsTr("Mute")
                            description: (sound.muted ? qsTr("Unmute") : qsTr("Mute")) + " (M)"
                            iconSize: Math.max(10, win.textSize - 1)
                            onClicked: playerView.toggleMute()
                        }
                    }
                }
            }
        }
    }

    Popup {
        id: connectionDialog
        objectName: "connectionDialog"
        property bool showingTelegram: false
        anchors.centerIn: Overlay.overlay
        width: Math.min(win.width - 28, 327)
        modal: true
        focus: true
        padding: 16
        Overlay.modal: Rectangle { color: theme.light ? "#40000000" : "#99000000" }

        function openProvider(telegram) {
            showingTelegram = telegram
            open()
        }

        function focusAction() {
            if (showingTelegram) {
                if (telegramToggle.enabled)
                    telegramToggle.forceActiveFocus()
                else
                    closeConnection.forceActiveFocus()
            } else {
                blueBubblesSettings.forceActiveFocus()
            }
        }

        onOpened: focusAction()
        onClosed: Qt.callLater(win.focusPage)
        background: Rectangle {
            color: theme.background
            border.color: win.divider
            radius: theme.radius
        }

        contentItem: ColumnLayout {
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            spacing: 8

            Ink {
                Layout.fillWidth: true
                Layout.bottomMargin: 5
                text: connectionDialog.showingTelegram ? qsTr("Telegram") : qsTr("Connection settings")
                font.pixelSize: win.textSize + 3
                font.weight: Font.DemiBold
                wrapMode: Text.Wrap
            }

            Action {
                id: blueBubblesSettings
                objectName: "blueBubblesSettingsButton"
                visible: !connectionDialog.showingTelegram
                Layout.fillWidth: true
                text: qsTr("BlueBubbles")
                onClicked: {
                    connectionDialog.close()
                    win.showSetup()
                }
            }

            Action {
                objectName: "telegramSettingsButton"
                visible: !connectionDialog.showingTelegram
                Layout.fillWidth: true
                text: qsTr("Telegram")
                onClicked: {
                    connectionDialog.showingTelegram = true
                    connectionDialog.focusAction()
                }
            }

            Ink {
                objectName: "telegramConnectionStatus"
                visible: connectionDialog.showingTelegram && text !== ""
                Layout.fillWidth: true
                color: win.quiet
                text: backend.telegramError || (backend.telegramConnected ? qsTr("Telegram is connected.") : "")
                wrapMode: Text.Wrap
            }

            Ink {
                objectName: "telegramConnectionHelp"
                visible: connectionDialog.showingTelegram && !backend.telegramConnected && !backend.telegramConnecting
                Layout.fillWidth: true
                color: win.quiet
                text: qsTr("Run visk-telegram login in a terminal, then select Connect here.")
                wrapMode: Text.Wrap
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 4
                spacing: 6

                Item { Layout.fillWidth: true }
                Action {
                    id: closeConnection
                    text: qsTr("Close")
                    onClicked: connectionDialog.close()
                }
                Action {
                    id: telegramToggle
                    objectName: "telegramToggleButton"
                    visible: connectionDialog.showingTelegram
                    enabled: !backend.telegramConnecting && !backend.sending
                    filled: !backend.telegramConnected
                    text: backend.telegramConnected ? qsTr("Disconnect")
                          : backend.telegramConnecting ? qsTr("Connecting…") : qsTr("Connect")
                    onClicked: {
                        if (backend.telegramConnected)
                            backend.disconnectTelegram()
                        else
                            backend.connectTelegram()
                    }
                }
            }
        }
    }

    Popup {
        id: help
        objectName: "help"
        anchors.centerIn: Overlay.overlay
        width: Math.min(win.width - 28, 327)
        modal: true
        focus: true
        padding: 16
        onClosed: Qt.callLater(win.focusPage)
        Overlay.modal: Rectangle { color: theme.light ? "#40000000" : "#99000000" }
        background: Rectangle {
            color: theme.background
            border.color: win.divider
            radius: theme.radius
        }

        contentItem: ColumnLayout {
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            spacing: 8

            Ink {
                Layout.fillWidth: true
                Layout.bottomMargin: 5
                text: qsTr("Keyboard shortcuts")
                font.pixelSize: win.textSize + 3
                font.weight: Font.DemiBold
            }

            Repeater {
                model: [
                    { key: "Enter", label: qsTr("Send a message") },
                    { key: "Shift+Enter", label: qsTr("New line") },
                    { key: "Ctrl+F", label: qsTr("Find a conversation") },
                    { key: "F2", label: qsTr("Edit contact alias") },
                    { key: "Ctrl+↑ / ↓", label: qsTr("Resize window") },
                    { key: "Ctrl+D", label: qsTr("Split view") },
                    { key: "Ctrl+R", label: qsTr("Toggle reactions") },
                    { key: "Ctrl+Shift+R", label: qsTr("Refresh") },
                    { key: "Ctrl+T", label: qsTr("Toggle timestamps") },
                    { key: "Esc", label: qsTr("Go back or hide") },
                    { key: "Ctrl+W", label: qsTr("Hide") },
                    { key: "Ctrl+Q", label: qsTr("Quit") }
                ]
                delegate: RowLayout {
                    id: helpRow
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 12

                    Ink {
                        Layout.preferredWidth: 92
                        text: helpRow.modelData.key
                        color: theme.accent
                        font.weight: Font.DemiBold
                    }
                    Ink {
                        Layout.fillWidth: true
                        text: helpRow.modelData.label
                        wrapMode: Text.Wrap
                    }
                }
            }
        }
    }

    Popup {
        id: aliasDialog
        objectName: "aliasDialog"
        property string chatId: ""
        property bool hadAlias: false
        property bool saveFailed: false
        anchors.centerIn: Overlay.overlay
        width: Math.min(win.width - 28, 327)
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape
        padding: 16
        Overlay.modal: Rectangle { color: theme.light ? "#40000000" : "#99000000" }
        onOpened: {
            aliasField.forceActiveFocus()
            aliasField.selectAll()
        }
        onClosed: Qt.callLater(win.focusPage)

        function edit() {
            chatId = backend.chatId
            aliasField.text = backend.contactAlias(chatId)
            hadAlias = aliasField.text !== ""
            saveFailed = false
            open()
        }

        function save(alias) {
            if (backend.setContactAlias(chatId, alias.trim()))
                close()
            else
                saveFailed = true
        }

        background: Rectangle {
            color: theme.background
            border.color: win.divider
            radius: theme.radius
        }

        contentItem: ColumnLayout {
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            spacing: 12

            Ink {
                Layout.fillWidth: true
                text: qsTr("Edit contact alias")
                font.pixelSize: win.textSize + 3
                font.weight: Font.DemiBold
                wrapMode: Text.Wrap
            }

            Field {
                id: aliasField
                objectName: "contactAliasField"
                Layout.fillWidth: true
                maximumLength: 100
                placeholderText: qsTr("Alias")
                Accessible.name: placeholderText
                onTextEdited: aliasDialog.saveFailed = false
                onAccepted: if (saveAlias.enabled) aliasDialog.save(text)
            }

            Ink {
                Layout.fillWidth: true
                visible: aliasDialog.saveFailed
                text: qsTr("Could not save the alias.")
                wrapMode: Text.Wrap
            }

            Action {
                objectName: "removeAliasButton"
                visible: aliasDialog.hadAlias
                text: qsTr("Remove alias")
                onClicked: aliasDialog.save("")
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Item { Layout.fillWidth: true }
                Action {
                    text: qsTr("Cancel")
                    onClicked: aliasDialog.close()
                }
                Action {
                    id: saveAlias
                    objectName: "saveAliasButton"
                    text: qsTr("Save")
                    filled: true
                    enabled: aliasDialog.hadAlias || aliasField.text.trim() !== ""
                    onClicked: aliasDialog.save(aliasField.text)
                }
            }
        }
    }

    Popup {
        id: discardDialog
        objectName: "discardDialog"
        anchors.centerIn: Overlay.overlay
        width: Math.min(win.width - 28, 327)
        modal: true
        focus: true
        padding: 16
        Overlay.modal: Rectangle { color: theme.light ? "#40000000" : "#99000000" }
        onOpened: keepDraft.forceActiveFocus()
        onClosed: {
            if (win.quitting || !win.visible)
                return
            if (!win.inChat) {
                const chat = win.draftChat()
                if (chat) {
                    win.editingConnection = false
                    win.showChat(chat)
                    return
                }
            }
            win.focusPage()
        }
        background: Rectangle {
            color: theme.background
            border.color: win.divider
            radius: theme.radius
        }

        contentItem: ColumnLayout {
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            spacing: 12

            Ink {
                Layout.fillWidth: true
                text: qsTr("Discard unsent drafts?")
                font.pixelSize: win.textSize + 3
                font.weight: Font.DemiBold
                wrapMode: Text.Wrap
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Item { Layout.fillWidth: true }
                Action {
                    text: qsTr("Discard")
                    onClicked: win.quitApp()
                }
                Action {
                    id: keepDraft
                    text: qsTr("Keep writing")
                    filled: true
                    onClicked: discardDialog.close()
                }
            }
        }
    }
}
