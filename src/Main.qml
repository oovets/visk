pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import QtQuick.Shapes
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
    readonly property int textSize: Math.max(8, theme.textSize + backend.textZoom)
    readonly property color quiet: blend(theme.foreground, 0.69)
    readonly property color divider: blend(theme.foreground, 0.15)
    readonly property color raised: blend(theme.foreground, 0.065)
    readonly property color hovered: blend(theme.foreground, 0.105)
    readonly property color selectedFill: blend(theme.foreground, 0.15)
    readonly property var panes: backend.panes
    readonly property bool splitOpen: panes.length > 1
    readonly property bool inChat: backend.chatId !== "" && !setupVisible && !choosingSplit
    readonly property bool setupVisible: editingConnection || (!backend.configured && !connection.busy)
    readonly property bool popupOpen: help.visible || discardDialog.visible || settingsDialog.visible
                                      || connectionDialog.visible || palette.visible || mentionDialog.visible
    readonly property bool imageViewerOpen: fullImageWindow.visible
    readonly property bool mediaPlayerOpen: mediaWindow.visible
    readonly property bool rounded: theme.radius > 0
    readonly property int unreadCount: backend.chats.filter(chat => chat.unread).length
    readonly property bool bothNetworks: backend.chats.some(chat => chat.network === "telegram")
                                         && backend.chats.some(chat => chat.network !== "telegram")
    // Refreshed each half minute, for "Yesterday" labels and times still to come.
    property date now: new Date()
    property string chatFilter: "all"
    property bool catchingUp: false
    property var addedEvents: Object.create(null)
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

    function shortcutLabel(key) {
        return Qt.platform.os === "osx" ? key.replace("Ctrl+", "⌘").replace("Alt+", "⌥").replace("Shift+", "⇧") : key
    }

    // Command plus an arrow already moves the caret in the macOS composer.
    readonly property string resizeModifiers: Qt.platform.os === "osx" ? "Ctrl+Alt+" : "Ctrl+"

    // One or two letters for a conversation's avatar; a number or symbol gets "#".
    function initials(title) {
        const words = (title || "").trim().split(/\s+/).filter(word => word.length > 0)
        if (!words.length || /^[\d+(]/.test(words[0]))
            return "#"
        const first = word => String.fromCodePoint(word.codePointAt(0))
        return (words.length > 1 ? first(words[0]) + first(words[1]) : first(words[0])).toLocaleUpperCase()
    }

    // A steady theme color per conversation, so a face is easy to find again.
    function avatarColor(key) {
        const names = ["blue", "green", "magenta", "cyan", "yellow", "orange", "red"]
        let hash = 0
        for (let i = 0; i < (key || "").length; ++i)
            hash = (hash * 31 + key.charCodeAt(i)) >>> 0
        return theme.colors[names[hash % names.length]] || theme.accent
    }

    function daysAgo(time) {
        const today = new Date(win.now)
        today.setHours(0, 0, 0, 0)
        const day = new Date(time)
        day.setHours(0, 0, 0, 0)
        return Math.round((today - day) / 86400000)
    }

    function validTime(time) {
        return Boolean(time) && !isNaN(time.getTime())
    }

    // 18:10, Yesterday, Tue or a date, for the conversation list.
    function shortTime(time) {
        if (!win.validTime(time))
            return ""
        const locale = Qt.locale(translator.language)
        const days = win.daysAgo(time)
        if (days <= 0)
            return time.toLocaleTimeString(locale, Locale.ShortFormat)
        if (days === 1)
            return qsTr("Yesterday")
        if (days < 7)
            return locale.dayName(time.getDay(), Locale.ShortFormat)
        return time.toLocaleDateString(locale, Locale.ShortFormat)
    }

    // "Today 18:08" and the like, between messages far apart in time.
    function separatorTime(time) {
        if (!win.validTime(time))
            return ""
        const locale = Qt.locale(translator.language)
        const clock = time.toLocaleTimeString(locale, Locale.ShortFormat)
        const days = win.daysAgo(time)
        if (days <= 0)
            return qsTr("Today %1").arg(clock)
        if (days === 1)
            return qsTr("Yesterday %1").arg(clock)
        if (days < 7)
            return locale.dayName(time.getDay(), Locale.LongFormat) + " " + clock
        return time.toLocaleDateString(locale, Locale.ShortFormat) + " " + clock
    }

    function eventTime(time) {
        return time.toLocaleString(Qt.locale(translator.language), "ddd HH:mm")
    }

    function addToCalendar(key, title, when, note) {
        if (!smartText.addToCalendar(title, when, note))
            return
        const next = Object.assign(Object.create(null), win.addedEvents)
        next[key] = true
        win.addedEvents = next
    }

    function previewLine(chat) {
        const text = (chat.preview || "").replace(/\s+/g, " ")
        return chat.sender && text ? qsTr("%1: %2").arg(chat.sender).arg(text) : text
    }

    function networkName(chat) {
        return chat.service || (chat.network === "telegram" ? qsTr("Telegram") : qsTr("iMessage"))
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
        else if (win.catchingUp)
            catchUpList.forceActiveFocus()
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
        win.catchingUp = false
        backend.openChat(id)
        if (backend.chatId === id)
            win.closeSearch()
        win.focusPage()
    }

    function showCatchUp() {
        win.editingConnection = false
        win.choosingSplit = false
        win.closeSearch()
        backend.closeChat()
        win.catchingUp = true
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

    // Ctrl+1 and Ctrl+2: write to the first or second pane of split view.
    function focusPane(index) {
        const pane = win.panes[index]
        if (win.splitOpen && pane && pane.id)
            win.showChat(pane.id)
    }

    function swapPanes() {
        if (!win.splitOpen)
            return
        backend.swapPanes()
        win.focusPage()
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
        settingsDialog.close()
        connectionDialog.close()
        win.showVisk()
        win.focusPage()
    }

    function showList() {
        win.closeSearch()
        win.editingConnection = false
        win.choosingSplit = false
        win.catchingUp = false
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
        settingsDialog.close()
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
            settingsDialog.close()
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
            settingsDialog.close()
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
        enabled: !settingsDialog.visible && !connectionDialog.visible
        onActivated: help.opened ? help.close() : help.open()
    }
    Shortcut {
        sequence: "Ctrl+?"
        enabled: !settingsDialog.visible && !connectionDialog.visible
        onActivated: help.opened ? help.close() : help.open()
    }
    Shortcut {
        sequence: "F2"
        enabled: win.inChat && backend.canAliasActiveContact && !win.popupOpen
        onActivated: settingsDialog.editAlias()
    }
    Shortcut { sequence: "Ctrl+Q"; enabled: !win.popupOpen; onActivated: win.requestQuit() }
    Shortcut { sequence: "Ctrl+W"; enabled: !win.popupOpen; onActivated: win.hide() }
    Shortcut { sequence: "Ctrl+T"; enabled: !win.popupOpen; onActivated: win.showTimestamps = !win.showTimestamps }
    Shortcut { sequence: "Ctrl+R"; enabled: !win.popupOpen; onActivated: win.showReactions = !win.showReactions }
    Shortcut {
        sequence: "Ctrl+Shift+A"
        enabled: !win.popupOpen
        onActivated: backend.showAvatars = !backend.showAvatars
    }
    // Spelled out rather than StandardKey, which already holds Ctrl+- and would
    // register it twice, so Qt reports it as ambiguous and never activates it.
    // Ctrl+= covers layouts where + needs Shift; on macOS Ctrl here is Cmd.
    Shortcut {
        sequences: ["Ctrl++", "Ctrl+="]
        enabled: !win.popupOpen
        onActivated: backend.textZoom += 1
    }
    Shortcut {
        sequence: "Ctrl+-"
        enabled: !win.popupOpen
        onActivated: backend.textZoom -= 1
    }
    Shortcut { sequence: "Ctrl+0"; enabled: !win.popupOpen; onActivated: backend.textZoom = 0 }
    Shortcut { sequence: win.resizeModifiers + "Up"; enabled: !win.popupOpen; onActivated: win.resizeWindow(1) }
    Shortcut { sequence: win.resizeModifiers + "Down"; enabled: !win.popupOpen; onActivated: win.resizeWindow(-1) }
    Shortcut {
        sequence: "Ctrl+D"
        enabled: !win.popupOpen && (win.inChat || win.choosingSplit)
        onActivated: win.toggleSplit()
    }
    Shortcut { sequence: "Ctrl+1"; enabled: !win.popupOpen && win.inChat && win.splitOpen; onActivated: win.focusPane(0) }
    Shortcut { sequence: "Ctrl+2"; enabled: !win.popupOpen && win.inChat && win.splitOpen; onActivated: win.focusPane(1) }
    Shortcut {
        sequence: "Ctrl+Shift+D"
        enabled: !win.popupOpen && win.inChat && win.splitOpen
        onActivated: win.swapPanes()
    }
    Shortcut {
        sequence: "Ctrl+F"
        enabled: backend.configured && !win.popupOpen
        onActivated: win.openSearch()
    }
    Shortcut {
        sequence: "Ctrl+K"
        enabled: backend.configured && !win.setupVisible && !settingsDialog.visible
                 && !connectionDialog.visible && !discardDialog.visible && !mentionDialog.visible
        onActivated: palette.visible ? palette.close() : palette.show()
    }
    Timer {
        interval: 30000
        running: win.visible
        repeat: true
        triggeredOnStart: true
        onTriggered: win.now = new Date()
    }
    Shortcut {
        sequence: "Ctrl+Shift+R"
        enabled: backend.configured && !win.setupVisible && !win.popupOpen
        onActivated: backend.refresh()
    }
    Shortcut {
        sequence: "Escape"
        onActivated: {
            if (palette.visible)
                palette.close()
            else if (mentionDialog.visible)
                mentionDialog.close()
            else if (connectionDialog.visible)
                connectionDialog.close()
            else if (settingsDialog.visible)
                settingsDialog.close()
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
            else if (win.inChat || win.catchingUp || (win.editingConnection && backend.configured))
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

        property bool round: false

        background: Rectangle {
            radius: action.round && win.rounded ? height / 2 : Math.min(theme.radius, 8)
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

    // A speech bubble for iMessage and SMS, a paper plane for Telegram.
    component NetworkIcon: Item {
        id: networkIcon
        property string network
        property color color: win.quiet

        Shape {
            width: 24
            height: 24
            scale: networkIcon.width / 24
            transformOrigin: Item.TopLeft
            preferredRendererType: Shape.CurveRenderer

            ShapePath {
                strokeColor: networkIcon.color
                strokeWidth: 2.6
                fillColor: "transparent"
                joinStyle: ShapePath.RoundJoin
                capStyle: ShapePath.RoundCap
                PathSvg {
                    path: networkIcon.network === "telegram"
                          ? "M22 3 2 11l7 2 2 7 4-5 5 4z"
                          : "M12 4c5 0 9 3.1 9 7s-4 7-9 7c-1 0-2-.1-2.9-.4L4 20l1.3-3.9C3.9 14.8 3 13 3 11c0-3.9 4-7 9-7z"
                }
            }
        }
    }

    component Avatar: Rectangle {
        id: avatar
        property string title
        property string key
        property string network
        // A contact photo, already round; the initials show until it loads.
        property string source
        property int size: 34
        readonly property color hue: win.avatarColor(key)
        readonly property bool hasPhoto: photo.status === Image.Ready
        implicitWidth: size
        implicitHeight: size
        radius: size / 2
        color: hasPhoto ? "transparent" : win.blend(hue, theme.light ? 0.16 : 0.2)
        Accessible.ignored: true

        Ink {
            visible: !avatar.hasPhoto
            anchors.centerIn: parent
            text: win.initials(avatar.title)
            color: avatar.hue
            font.pixelSize: Math.max(10, Math.round(avatar.size * 0.36))
            font.weight: Font.DemiBold
        }

        Image {
            id: photo
            objectName: "avatarPhoto"
            anchors.fill: parent
            source: avatar.source
            sourceSize.width: Math.ceil(avatar.size * Screen.devicePixelRatio)
            sourceSize.height: Math.ceil(avatar.size * Screen.devicePixelRatio)
            fillMode: Image.PreserveAspectFit
            asynchronous: true
            smooth: true
            visible: avatar.hasPhoto
        }

        Rectangle {
            visible: avatar.network !== ""
            width: Math.max(13, Math.round(avatar.size * 0.46))
            height: width
            radius: width / 2
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.rightMargin: -3
            anchors.bottomMargin: -3
            color: theme.background

            NetworkIcon {
                anchors.centerIn: parent
                width: parent.width - 5
                height: width
                network: avatar.network
            }
        }
    }

    // A small rounded button: filters, suggested replies, calendar offers.
    component Chip: AbstractButton {
        id: chip
        property bool selected: false
        property bool accented: false
        implicitHeight: Math.max(26, win.textSize + 12)
        implicitWidth: chipLabel.implicitWidth + 22
        hoverEnabled: true
        focusPolicy: Qt.TabFocus
        Accessible.name: text
        Keys.onReturnPressed: clicked()
        Keys.onEnterPressed: clicked()

        background: Rectangle {
            radius: win.rounded ? height / 2 : 0
            color: chip.selected ? win.selectedFill
                   : chip.accented ? win.blend(theme.accent, chip.hovered ? 0.16 : 0.08)
                   : chip.hovered ? win.hovered : win.raised
            // Only Tab focus and accented chips get a frame; selection is the lighter fill.
            border.width: chip.activeFocus || chip.accented ? 1 : 0
            border.color: chip.activeFocus ? win.quiet : win.blend(theme.accent, 0.5)
        }

        contentItem: Ink {
            id: chipLabel
            text: chip.text
            color: chip.accented ? theme.accent : chip.selected ? theme.foreground : win.quiet
            font.pixelSize: Math.max(10, win.textSize - 1)
            font.weight: chip.selected || chip.accented ? Font.DemiBold : Font.Normal
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }
    }

    component ConversationPane: ColumnLayout {
        id: pane
        required property var paneData
        property bool second: false
        // Room the floating composer covers at the bottom, when it is over this pane.
        property real reserve: 0
        readonly property string chatId: paneData.id || ""
        readonly property bool active: chatId !== "" && backend.chatId === chatId
        property var displayedMessages: []
        property string displayedId: ""
        property double displayedRevision: -1
        // Each upcoming time is offered once, on the newest message that names it.
        readonly property var events: {
            const offers = Object.create(null)
            const taken = Object.create(null)
            for (const message of pane.displayedMessages) {
                const event = smartText.findTime(message.text || "", message.time, win.now)
                if (!event.when || taken[event.when.getTime()])
                    continue
                taken[event.when.getTime()] = true
                offers[message.id] = event
            }
            return offers
        }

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
                messageList.showNewest()
        }

        onPaneDataChanged: updateMessages()
        Component.onCompleted: updateMessages()
        // Switching to a pane shows its newest message, clear of the composer.
        onActiveChanged: {
            if (active)
                Qt.callLater(messageList.showNewest)
        }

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
                font.weight: pane.active ? Font.Bold : Font.DemiBold
                verticalAlignment: Text.AlignVCenter
                elide: Text.ElideRight
                Behavior on color { ColorAnimation { duration: 180 } }
            }

            background: Rectangle {
                color: pane.active ? win.selectedFill : paneHeader.hovered ? win.hovered : win.raised
                border.width: paneHeader.activeFocus ? 1 : 0
                border.color: win.quiet
                Behavior on color { ColorAnimation { duration: 180 } }

                // A thin neutral rule under the active pane's name.
                Rectangle {
                    objectName: "activePaneMark"
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: 2
                    color: theme.foreground
                    opacity: pane.active ? 0.45 : 0
                    Behavior on opacity { NumberAnimation { duration: 180 } }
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
            clip: true
            spacing: 0
            topMargin: 4
            // Messages scroll on under the composer; the newest stops above it.
            bottomMargin: Math.max(win.splitOpen ? 4 : 7, pane.reserve)
            cacheBuffer: 150
            verticalLayoutDirection: ListView.BottomToTop
            model: pane.displayedMessages
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AlwaysOff }
            // The pane you aren't writing to steps back a little.
            opacity: win.splitOpen && !pane.active ? 0.8 : 1
            Behavior on opacity { NumberAnimation { duration: 180 } }

            // Whether the newest message should stay in view, above the composer,
            // as the composer grows, shrinks or moves here. Only scrolling by hand
            // changes it: the view itself shifts when its margin changes.
            property bool followsNewest: true
            onMovementEnded: followsNewest = atYEnd
            onBottomMarginChanged: {
                if (followsNewest)
                    scrollToNewest()
            }

            // positionViewAtBeginning() leaves out bottomMargin in a list that runs
            // bottom to top, which would put the newest message under the composer.
            function scrollToNewest() {
                positionViewAtBeginning()
                contentY = originY + contentHeight + bottomMargin - height
            }

            function showNewest() {
                followsNewest = true
                scrollToNewest()
            }

            TapHandler {
                enabled: win.splitOpen && !pane.active
                gesturePolicy: TapHandler.DragThreshold
                onTapped: win.showChat(pane.chatId)
            }

            delegate: Item {
                id: messageRow
                required property var modelData
                required property int index
                readonly property bool outgoing: modelData.mine
                readonly property var images: modelData.images || []
                readonly property var files: modelData.files || []
                readonly property var videos: files.filter(file => file.kind === "video" && file.playable)
                readonly property var otherFiles: files.filter(file => !(file.kind === "video" && file.playable))
                readonly property var reactions: (modelData.reactions || []).slice(0, 6)
                readonly property string styledBody: modelData.styledText || ""
                readonly property var reply: modelData.reply || ({})
                readonly property bool canReply: modelData.canReply === true
                readonly property bool canCopy: (modelData.text || "") !== ""
                // Room beside the bubble for its Reply and Copy buttons.
                readonly property int actionGutter: replyButton.width + 6
                                                    + (canCopy && canReply ? copyButton.width + 2 : 0)
                readonly property real bubbleWidthLimit: Math.min(width * 0.86, width - actionGutter)
                // The buttons stay beside the part of a tall bubble that is in view.
                readonly property real actionY: {
                    const top = messageBody.y + bubbleBlock.y + messageBubble.y
                    const viewTop = messageList.contentY - y + 2
                    return Math.max(top, Math.min(viewTop, top + messageBubble.height - replyButton.height))
                }
                // The list runs newest first: the message before this one is the next row.
                readonly property var previous: pane.displayedMessages[index + 1] || null
                readonly property var following: index > 0 ? pane.displayedMessages[index - 1] : null
                readonly property bool startsSection: !previous || win.validTime(modelData.time) && win.validTime(previous.time)
                    && (modelData.time - previous.time > 3600000 || win.daysAgo(modelData.time) !== win.daysAgo(previous.time))
                readonly property bool joinsPrevious: !startsSection && sameRun(previous, modelData)
                readonly property bool joinsNext: sameRun(modelData, following)
                readonly property bool senderRight: outgoing !== win.rightToLeft
                readonly property var event: pane.events[modelData.id] || ({})
                readonly property string eventKey: (modelData.id || "") + "@" + (event.when ? event.when.getTime() : "")
                readonly property bool eventAdded: win.addedEvents[eventKey] === true
                width: messageList.width
                height: messageBody.y + messageBody.height

                // Messages from one sender a few minutes apart read as one run.
                function sameRun(first, second) {
                    return Boolean(first) && Boolean(second) && first.mine === second.mine
                        && (first.sender || "") === (second.sender || "")
                        && win.validTime(first.time) && win.validTime(second.time)
                        && second.time - first.time < 300000
                }

                HoverHandler { id: rowHover }

                Item {
                    id: sectionTime
                    width: parent.width
                    visible: messageRow.startsSection && sectionLabel.text !== ""
                    height: visible ? sectionLabel.implicitHeight + 6
                                      + (messageRow.index === pane.displayedMessages.length - 1 ? 0 : 10) : 0

                    Ink {
                        id: sectionLabel
                        objectName: "messageSectionTime"
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        anchors.bottomMargin: 6
                        text: win.separatorTime(messageRow.modelData.time)
                        color: win.quiet
                        font.pixelSize: Math.max(10, win.textSize - 2)
                        font.weight: Font.DemiBold
                        horizontalAlignment: Text.AlignHCenter
                    }
                }

                Column {
                    id: messageBody
                    anchors.left: messageRow.outgoing ? undefined : parent.left
                    anchors.right: messageRow.outgoing ? parent.right : undefined
                    y: sectionTime.height
                    width: Math.max(messageBubble.width, messageQuote.width,
                                    calendarChip.visible ? calendarChip.implicitWidth : 0)
                    topPadding: messageRow.joinsPrevious ? 2 : sectionTime.visible ? 0 : win.splitOpen ? 6 : 10
                    spacing: 4

                    Ink {
                        width: parent.width
                        text: messageRow.modelData.sender || ""
                        visible: text !== "" && !messageRow.outgoing && !messageRow.joinsPrevious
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

                    Item {
                        id: bubbleBlock
                        width: parent.width
                        height: messageBubble.height + (reactionRow.visible ? reactionRow.height - 6 : 0)

                    Rectangle {
                        id: messageBubble
                        objectName: "messageBubble"
                        readonly property real round: win.rounded ? 16 : 8
                        readonly property real tight: win.rounded ? 5 : 3
                        // The corners on the sender's side tighten where a run continues.
                        readonly property real senderTop: messageRow.joinsPrevious ? tight : round
                        width: Math.min(messageRow.bubbleWidthLimit,
                                        Math.max(messageRow.images.length || messageRow.videos.length ? 248
                                                 : messageRow.files.length ? 220 : 54,
                                                 bubbleText.implicitWidth + 24))
                        x: messageRow.senderRight ? messageBody.width - width : 0
                        implicitHeight: bubbleContent.implicitHeight + 17
                        // A message that names you is outlined in the accent.
                        color: messageRow.outgoing ? win.selectedFill
                               : messageRow.modelData.mentionsMe ? win.blend(theme.accent, 0.12) : win.raised
                        border.width: messageRow.modelData.mentionsMe ? 1 : 0
                        border.color: theme.accent
                        radius: round
                        topLeftRadius: messageRow.senderRight ? round : senderTop
                        topRightRadius: messageRow.senderRight ? senderTop : round
                        bottomLeftRadius: messageRow.senderRight ? round : tight
                        bottomRightRadius: messageRow.senderRight ? tight : round

                        Column {
                            id: bubbleContent
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.top: parent.top
                            anchors.margins: 12
                            anchors.topMargin: 8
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
                                        if (!messageRow || !messageBody || !bubbleBlock || !messageBubble
                                             || !bubbleContent || !tileDelegate || !messageList)
                                            return false
                                        const top = messageRow.y + messageBody.y + bubbleBlock.y + messageBubble.y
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
                                        if (!messageRow || !messageBody || !bubbleBlock || !messageBubble
                                             || !bubbleContent || !videoDelegate || !messageList)
                                            return false
                                        const top = messageRow.y + messageBody.y + bubbleBlock.y + messageBubble.y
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

                    // Reactions hang on the bubble's far corner, as on a phone.
                    Row {
                        id: reactionRow
                        objectName: "messageReactions"
                        visible: win.showReactions && messageRow.reactions.length > 0
                        z: 1
                        y: messageBubble.height - 6
                        x: messageRow.senderRight ? messageBubble.x - 6
                                                  : messageBubble.x + messageBubble.width - width + 6
                        layoutDirection: messageRow.senderRight ? Qt.LeftToRight : Qt.RightToLeft
                        spacing: 3
                        Accessible.name: qsTr("Reactions")
                        Accessible.role: Accessible.Grouping

                        Repeater {
                            model: win.showReactions ? messageRow.reactions : []
                            delegate: Rectangle {
                                id: reactionChip
                                required property var modelData
                                implicitWidth: reactionText.implicitWidth + 14
                                implicitHeight: Math.max(22, reactionText.implicitHeight + 6)
                                radius: win.rounded ? height / 2 : 3
                                color: win.blend(theme.foreground, 0.12)
                                border.width: 2
                                border.color: theme.background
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
                    }

                    Ink {
                        objectName: "messageReadReceipt"
                        width: parent.width
                        visible: text !== ""
                        text: win.validTime(messageRow.modelData.readAt)
                              ? qsTr("Read %1").arg(messageRow.modelData.readAt.toLocaleTimeString(
                                    Qt.locale(translator.language), Locale.ShortFormat))
                              : ""
                        color: win.quiet
                        font.pixelSize: Math.max(10, win.textSize - 2)
                        horizontalAlignment: messageRow.senderRight ? Text.AlignRight : Text.AlignLeft
                    }

                    Chip {
                        id: calendarChip
                        objectName: "calendarChip"
                        visible: Boolean(messageRow.event.when)
                        x: messageRow.senderRight ? messageBody.width - width : 0
                        width: Math.min(implicitWidth, messageRow.bubbleWidthLimit)
                        accented: !messageRow.eventAdded
                        selected: messageRow.eventAdded
                        text: !visible ? ""
                              : messageRow.eventAdded ? qsTr("Added to calendar")
                              : qsTr("Add to calendar · %1").arg(win.eventTime(messageRow.event.when))
                        onClicked: if (!messageRow.eventAdded)
                            win.addToCalendar(messageRow.eventKey, pane.paneData.title || "",
                                              messageRow.event.when, messageRow.modelData.text || "")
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
                        + (messageRow.senderRight ? -width - 3 : messageBubble.width + 3)
                    y: messageRow.actionY
                    opacity: rowHover.hovered || hovered || activeFocus ? 1 : 0
                    text: win.rightToLeft ? "↪" : "↩"
                    description: qsTr("Reply")
                    focusPolicy: Qt.StrongFocus
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                    onClicked: win.startReply(pane.chatId, pane.paneData.title || "", messageRow.modelData)
                }

                // Copies the message's text; a check mark shows it worked.
                Action {
                    id: copyButton
                    objectName: "messageCopyButton"
                    property bool copied: false
                    visible: messageRow.canCopy
                    width: 27
                    height: 26
                    readonly property real offset: replyButton.visible ? replyButton.width + 2 : 0
                    x: messageBody.x + messageBubble.x
                        + (messageRow.senderRight ? -width - 3 - offset : messageBubble.width + 3 + offset)
                    y: messageRow.actionY
                    opacity: rowHover.hovered || hovered || activeFocus || copied ? 1 : 0
                    description: copied ? qsTr("Copied") : qsTr("Copy text")
                    // Tab reaches it; a click leaves the focus where it was, in the composer.
                    focusPolicy: Qt.TabFocus
                    Keys.onReturnPressed: clicked()
                    Keys.onEnterPressed: clicked()
                    onClicked: {
                        backend.copyText(messageRow.modelData.text || "")
                        copied = true
                        copiedTimer.restart()
                    }

                    contentItem: Item {
                        implicitWidth: 14
                        implicitHeight: 14

                        CopyIcon {
                            anchors.centerIn: parent
                            size: 13
                            done: copyButton.copied
                            color: copyButton.copied ? theme.accent : theme.foreground
                        }
                    }

                    Timer {
                        id: copiedTimer
                        interval: 1500
                        onTriggered: copyButton.copied = false
                    }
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
            Layout.preferredHeight: 44
            Layout.leftMargin: 9
            Layout.rightMargin: 8
            spacing: 4

            Action {
                visible: win.inChat || win.choosingSplit || win.catchingUp
                         || (win.editingConnection && backend.configured)
                text: win.rightToLeft ? "›" : "‹"
                description: qsTr("Conversations")
                iconSize: win.textSize + 10
                onClicked: win.choosingSplit ? win.cancelSplitChoice() : win.showList()
            }

            Avatar {
                objectName: "chatAvatar"
                visible: backend.showAvatars && win.inChat && !win.splitOpen
                title: backend.chatTitle
                source: (backend.chats.find(row => row.id === backend.chatId) || {}).avatar || ""
                key: backend.chatId
                size: Math.max(26, win.textSize + 13)
            }

            ColumnLayout {
                Layout.fillWidth: true
                Layout.leftMargin: win.inChat && !win.splitOpen ? 3 : 0
                spacing: 0

                Ink {
                    Layout.fillWidth: true
                    text: win.choosingSplit ? qsTr("Choose a second conversation")
                          : win.catchingUp ? qsTr("Catch up")
                          : win.inChat && !win.splitOpen ? backend.chatTitle : ""
                    font.weight: Font.DemiBold
                    font.pixelSize: win.textSize + 1
                    elide: Text.ElideRight
                }
            }

            Action {
                objectName: "catchUpButton"
                visible: backend.configured && !win.setupVisible && !win.inChat && !win.choosingSplit
                         && !win.catchingUp && win.unreadCount > 0
                text: qsTr("Catch up")
                iconSize: Math.max(10, win.textSize - 1)
                onClicked: win.showCatchUp()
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
                        border.color: theme.foreground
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
                visible: backend.configured && !win.setupVisible && !win.choosingSplit && !win.catchingUp
                description: qsTr("Settings")
                onClicked: settingsDialog.show()

                contentItem: Item {
                    implicitWidth: 16
                    implicitHeight: 16

                    GearIcon {
                        anchors.centerIn: parent
                        size: 16
                    }
                }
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
            currentIndex: win.setupVisible ? 0 : win.inChat ? 2 : win.catchingUp ? 3 : 1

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

                    Flow {
                        objectName: "chatFilters"
                        Layout.fillWidth: true
                        visible: backend.chats.length > 0 && !win.choosingSplit
                        spacing: 6
                        Accessible.name: qsTr("Show")
                        Accessible.role: Accessible.Grouping

                        Repeater {
                            model: [
                                { key: "all", label: qsTr("All") },
                                { key: "unread", label: win.unreadCount
                                      ? qsTr("Unread %1").arg(win.unreadCount.toLocaleString(Qt.locale(translator.language), "f", 0))
                                      : qsTr("Unread") },
                                { key: "imessage", label: qsTr("iMessage"), both: true },
                                { key: "telegram", label: qsTr("Telegram"), both: true }
                            ].filter(filter => !filter.both || win.bothNetworks)
                            delegate: Chip {
                                required property var modelData
                                objectName: "chatFilter_" + modelData.key
                                text: modelData.label
                                selected: win.chatFilter === modelData.key
                                Accessible.checkable: true
                                Accessible.checked: selected
                                onClicked: {
                                    win.chatFilter = modelData.key
                                    chatList.currentIndex = 0
                                }
                            }
                        }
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
                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AlwaysOff }

                        // Questions you have not answered in the last three days come
                        // first, under their own heading, unless you are searching.
                        readonly property var visibleChats: {
                            const term = search.text.trim().toLocaleLowerCase()
                            const filter = win.choosingSplit ? "all" : win.chatFilter
                            const rows = backend.chats.filter(chat =>
                                (!win.choosingSplit || chat.id !== backend.chatId)
                                && (!term || chat.title.toLocaleLowerCase().includes(term))
                                && (filter === "all" || (filter === "unread" ? chat.unread
                                    : (chat.network === "telegram") === (filter === "telegram"))))
                            const recent = chat => chat.awaitingReply && win.validTime(chat.time)
                                && win.now - chat.time < 3 * 86400000
                            if (term || win.choosingSplit || !rows.some(recent))
                                return rows
                            const waiting = rows.filter(recent)
                            const rest = rows.filter(chat => !recent(chat))
                            const head = (title, chat, i, waits) =>
                                Object.assign({}, chat, { heading: i === 0 ? title : "", waiting: waits })
                            return waiting.map((chat, i) => head(qsTr("Needs a reply"), chat, i, true))
                                .concat(rest.map((chat, i) => head(qsTr("Recent"), chat, i, false)))
                        }
                        model: visibleChats
                        Keys.onReturnPressed: chatList.openSelection()
                        Keys.onEnterPressed: chatList.openSelection()
                        // Delete takes the selected chat out of "Needs a reply".
                        Keys.onDeletePressed: {
                            const chat = visibleChats[Math.max(0, currentIndex)]
                            if (chat && chat.waiting)
                                backend.dismissReply(chat.id)
                        }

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
                            readonly property string heading: modelData.heading || ""
                            readonly property int headingHeight: heading ? Math.max(24, win.textSize + 14) : 0
                            width: chatList.width
                            height: Math.max(56, win.textSize * 2 + 26) + headingHeight
                            topPadding: headingHeight
                            leftPadding: 10
                            rightPadding: 10
                            hoverEnabled: true
                            focusPolicy: Qt.ClickFocus
                            Accessible.name: modelData.title
                            Accessible.description: [win.networkName(modelData),
                                                     unread ? qsTr("Unread") : "",
                                                     modelData.mentioned ? qsTr("Mentions you") : "",
                                                     modelData.awaitingReply ? qsTr("Needs a reply") : "",
                                                     win.shortTime(modelData.time)].filter(Boolean).join(" · ")
                            onClicked: {
                                chatList.currentIndex = index
                                win.selectChat(modelData.id)
                            }
                            background: Item {
                                Ink {
                                    objectName: "chatListHeading"
                                    visible: chatRow.heading !== ""
                                    x: 6
                                    width: parent.width - 12
                                    height: chatRow.headingHeight
                                    verticalAlignment: Text.AlignVCenter
                                    text: chatRow.heading.toLocaleUpperCase()
                                    color: win.quiet
                                    font.pixelSize: Math.max(10, win.textSize - 2)
                                    font.weight: Font.DemiBold
                                    font.letterSpacing: 0.6
                                    Accessible.role: Accessible.Heading
                                }

                                Rectangle {
                                    anchors.fill: parent
                                    anchors.topMargin: chatRow.headingHeight
                                    radius: Math.min(theme.radius, 10)
                                    color: chatRow.ListView.isCurrentItem ? win.selectedFill
                                           : chatRow.hovered ? win.hovered : "transparent"
                                }
                            }
                            contentItem: RowLayout {
                                spacing: 11

                                Avatar {
                                    objectName: "chatRowAvatar"
                                    visible: backend.showAvatars
                                    title: chatRow.modelData.title
                                    key: chatRow.modelData.id
                                    network: chatRow.modelData.network || ""
                                    source: chatRow.modelData.avatar || ""
                                    size: Math.max(34, win.textSize * 2 + 10)
                                }

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 3

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 8

                                        Ink {
                                            Layout.fillWidth: true
                                            text: chatRow.modelData.title
                                            font.weight: chatRow.unread ? Font.Bold : Font.DemiBold
                                            elide: Text.ElideRight
                                            maximumLineCount: 1
                                        }
                                        Ink {
                                            visible: text !== ""
                                            text: chatRow.service
                                            color: win.quiet
                                            font.pixelSize: Math.max(10, win.textSize - 2)
                                        }
                                        Ink {
                                            objectName: "chatTime"
                                            visible: text !== ""
                                            text: win.shortTime(chatRow.modelData.time)
                                            color: chatRow.unread ? theme.accent : win.quiet
                                            font.pixelSize: Math.max(10, win.textSize - 2)
                                        }
                                    }

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 8

                                        Ink {
                                            Layout.fillWidth: true
                                            text: win.previewLine(chatRow.modelData)
                                            color: chatRow.unread ? theme.foreground : win.quiet
                                            font.pixelSize: Math.max(10, win.textSize - 1)
                                            elide: Text.ElideRight
                                            maximumLineCount: 1
                                            visible: text !== ""
                                        }
                                        Item {
                                            Layout.fillWidth: true
                                            visible: !chatRow.modelData.preview
                                        }
                                        Action {
                                            objectName: "dismissReplyButton"
                                            visible: chatRow.modelData.waiting === true
                                                     && (chatRow.hovered || chatRow.ListView.isCurrentItem)
                                            Layout.preferredWidth: 24
                                            Layout.preferredHeight: 22
                                            text: "×"
                                            description: qsTr("Doesn't need a reply")
                                            iconSize: win.textSize + 2
                                            focusPolicy: Qt.NoFocus
                                            onClicked: backend.dismissReply(chatRow.modelData.id)
                                        }
                                        Ink {
                                            objectName: "mentionBadge"
                                            visible: chatRow.modelData.mentioned === true
                                            text: "@"
                                            color: theme.accent
                                            font.weight: Font.Bold
                                            Accessible.name: qsTr("Mentions you")
                                        }
                                        Rectangle {
                                            objectName: "unreadDot"
                                            visible: chatRow.unread
                                            Layout.preferredHeight: 8
                                            Layout.preferredWidth: 8
                                            radius: 4
                                            color: theme.accent
                                        }
                                    }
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
                id: conversationArea
                objectName: "conversationArea"
                // Wide windows put the panes side by side; narrow ones stack them.
                readonly property bool sideBySide: width >= 720
                readonly property string layoutKey: sideBySide ? "sideBySide" : "stacked"
                readonly property real extent: sideBySide ? width : height
                // The first pane's share of split view, remembered per layout.
                property real ratio: 0.5
                property bool dragging: false
                // Fades the second pane and the divider in. The panes take their
                // places at once, so what you click is where it is drawn.
                property real splitProgress: win.splitOpen ? 1 : 0
                readonly property real paneHeaderHeight: Math.max(26, win.textSize + 10)
                // The least a pane needs: stacked, its header, the composer at its
                // tallest (a reply, the recipient and three lines) and a little of
                // the conversation; side by side, a readable width. Fixed per text
                // size, so the split doesn't shift while you type.
                readonly property real minimumPane: {
                    if (sideBySide)
                        return 260
                    const line = Math.ceil(win.textSize * 1.4)
                    const composerTallest = (line * 3 + 18) + (win.textSize + 6) + 2 * line + 44
                    return paneHeaderHeight + composerTallest + 48
                }
                readonly property real firstExtent: {
                    if (!win.splitOpen)
                        return extent
                    if (extent < 2 * minimumPane)
                        return Math.round(extent / 2)
                    return Math.round(Math.min(extent - minimumPane, Math.max(minimumPane, extent * ratio)))
                }
                readonly property int activeIndex: win.splitOpen && win.panes.length > 1
                                                   && win.panes[1].id === backend.chatId ? 1 : 0
                readonly property real composerReserve: composerCard.height + 2 * composerCard.gap
                property int shownIndex: 0

                // Where the composer sits over a pane.
                function composerBox(index) {
                    const pane = index === 1 ? secondPane : firstPane
                    const gap = composerCard.gap
                    const top = pane.y + (win.splitOpen ? conversationArea.paneHeaderHeight : 0)
                    return Qt.rect(pane.x + gap, Math.max(top, pane.y + pane.height - composerCard.height - gap),
                                   Math.max(0, pane.width - 2 * gap), composerCard.height)
                }

                // The composer moves at once, so it is clicked where it is drawn;
                // a pane of glass slides over from where it was, while it fades in.
                onActiveIndexChanged: {
                    const from = composerBox(shownIndex)
                    shownIndex = activeIndex
                    composerGlide.stop()
                    if (!win.splitOpen || !win.visible)
                        return
                    composerGhost.x = from.x
                    composerGhost.y = from.y
                    composerGhost.width = from.width
                    composerGhost.height = from.height
                    const to = composerBox(activeIndex)
                    ghostX.to = to.x
                    ghostY.to = to.y
                    ghostWidth.to = to.width
                    ghostHeight.to = to.height
                    composerGlide.start()
                }

                function loadRatio() {
                    conversationArea.ratio = backend.splitRatio(conversationArea.layoutKey)
                }

                onLayoutKeyChanged: loadRatio()
                Component.onCompleted: loadRatio()

                Behavior on ratio {
                    enabled: !conversationArea.dragging
                    NumberAnimation { duration: 200; easing.type: Easing.OutCubic }
                }
                Behavior on splitProgress { NumberAnimation { duration: 220; easing.type: Easing.OutCubic } }

                ConversationPane {
                    id: firstPane
                    x: 0
                    y: 0
                    width: conversationArea.sideBySide ? conversationArea.firstExtent : conversationArea.width
                    height: conversationArea.sideBySide ? conversationArea.height : conversationArea.firstExtent
                    paneData: win.panes[0] || ({})
                    reserve: conversationArea.activeIndex === 0 ? conversationArea.composerReserve : 0
                }

                ConversationPane {
                    id: secondPane
                    visible: win.splitOpen
                    opacity: conversationArea.splitProgress
                    x: conversationArea.sideBySide ? conversationArea.firstExtent : 0
                    y: conversationArea.sideBySide ? 0 : conversationArea.firstExtent
                    width: conversationArea.sideBySide ? conversationArea.width - conversationArea.firstExtent
                                                       : conversationArea.width
                    height: conversationArea.sideBySide ? conversationArea.height
                                                        : conversationArea.height - conversationArea.firstExtent
                    second: true
                    paneData: win.panes[1] || ({})
                    reserve: conversationArea.activeIndex === 1 ? conversationArea.composerReserve : 0
                }

                SplitDivider {
                    visible: win.splitOpen
                    opacity: conversationArea.splitProgress
                    orientation: conversationArea.sideBySide ? Qt.Horizontal : Qt.Vertical
                    x: conversationArea.sideBySide ? conversationArea.firstExtent - width / 2 : 0
                    y: conversationArea.sideBySide ? 0 : conversationArea.firstExtent - height / 2
                    color: win.divider
                    activeColor: theme.foreground
                    onMoved: function(position) {
                        conversationArea.dragging = true
                        conversationArea.ratio = Math.min(0.8, Math.max(0.2, position / conversationArea.extent))
                    }
                    onReleased: {
                        conversationArea.dragging = false
                        backend.setSplitRatio(conversationArea.layoutKey, conversationArea.ratio)
                    }
                    onReset: {
                        conversationArea.dragging = false
                        conversationArea.ratio = 0.5
                        backend.setSplitRatio(conversationArea.layoutKey, 0.5)
                    }
                }

                GlassCard {
                    id: composerGhost
                    z: 3
                    visible: composerGlide.running
                    radius: Math.min(composerCard.radius, height / 2)
                    borderColor: win.divider
                    solid: composerCard.solid
                }

                ParallelAnimation {
                    id: composerGlide
                    onRunningChanged: {
                        if (!running)
                            composerCard.opacity = 1
                    }
                    NumberAnimation { id: ghostX; target: composerGhost; property: "x"; duration: 240; easing.type: Easing.OutCubic }
                    NumberAnimation { id: ghostY; target: composerGhost; property: "y"; duration: 240; easing.type: Easing.OutCubic }
                    NumberAnimation { id: ghostWidth; target: composerGhost; property: "width"; duration: 240; easing.type: Easing.OutCubic }
                    NumberAnimation { id: ghostHeight; target: composerGhost; property: "height"; duration: 240; easing.type: Easing.OutCubic }
                    NumberAnimation { target: composerGhost; property: "opacity"; from: 1; to: 0; duration: 240; easing.type: Easing.InQuad }
                    NumberAnimation { target: composerCard; property: "opacity"; from: 0; to: 1; duration: 240; easing.type: Easing.InQuad }
                }

                // One composer, over the bottom of whichever pane is active.
                FloatingComposer {
                    id: composerCard
                    objectName: "floatingComposer"
                    readonly property real gap: 10
                    readonly property var pane: conversationArea.activeIndex === 1 ? secondPane : firstPane
                    z: 4
                    x: pane.x + gap
                    // Never above the pane's own header, however small the pane.
                    y: Math.max(pane.y + (win.splitOpen ? conversationArea.paneHeaderHeight : 0),
                                pane.y + pane.height - height - gap)
                    width: Math.max(0, pane.width - 2 * gap)
                    expanded: composer.activeFocus || composer.text !== "" || Boolean(win.activeReply.id)
                    solid: composer.activeFocus || composer.text !== ""
                    radius: win.rounded ? 22 : Math.min(theme.radius, 8)
                    borderColor: win.divider
                    backgroundName: "composerBackground"
                    onBackgroundPressed: composer.forceActiveFocus()

                    // Who the message goes to, when split view leaves room for doubt.
                    RowLayout {
                        objectName: "composerRecipient"
                        visible: win.splitOpen && composerCard.expanded
                        Layout.fillWidth: true
                        Layout.leftMargin: win.rounded ? 10 : 6
                        Layout.rightMargin: 6
                        Layout.topMargin: 2
                        spacing: 6

                        Avatar {
                            visible: backend.showAvatars
                            title: backend.chatTitle
                            source: (backend.chats.find(row => row.id === backend.chatId) || {}).avatar || ""
                            key: backend.chatId
                            size: Math.max(16, win.textSize + 4)
                        }

                        Ink {
                            Layout.fillWidth: true
                            text: qsTr("To %1").arg(backend.chatTitle)
                            color: win.quiet
                            font.pixelSize: Math.max(10, win.textSize - 2)
                            font.weight: Font.DemiBold
                            elide: Text.ElideRight
                        }
                    }

                    RowLayout {
                        objectName: "replyDraftPreview"
                        visible: Boolean(win.activeReply.id)
                        Layout.fillWidth: true
                        Layout.leftMargin: win.rounded ? 10 : 6
                        Layout.rightMargin: 2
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

                    // Short answers when the newest message asks you something.
                    Flow {
                        id: quickReplies
                        objectName: "quickReplies"
                        readonly property var latest: backend.messages.length
                                                      ? backend.messages[backend.messages.length - 1] : null
                        readonly property var suggestions: latest && !latest.mine && !win.activeReply.id
                                                           ? smartText.quickReplies(latest.text || "") : []
                        visible: suggestions.length > 0 && composer.text === ""
                        Layout.fillWidth: true
                        Layout.leftMargin: 4
                        Layout.rightMargin: 4
                        Layout.topMargin: 2
                        spacing: 6
                        Accessible.name: qsTr("Suggested replies")
                        Accessible.role: Accessible.Grouping

                        Repeater {
                            model: quickReplies.suggestions
                            delegate: Chip {
                                required property string modelData
                                text: modelData
                                onClicked: {
                                    composer.text = modelData
                                    composer.cursorPosition = composer.length
                                    composer.forceActiveFocus()
                                }
                            }
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 4

                        ScrollView {
                            id: composerScroll
                            // Room for three or four lines before the text scrolls inside.
                            readonly property real lineHeight: Math.ceil(win.textSize * 1.4)
                            readonly property real maxHeight: lineHeight * (win.splitOpen ? 3 : 4) + 18
                            Layout.fillWidth: true
                            Layout.preferredHeight: composerCard.expanded
                                ? Math.max(38, Math.min(maxHeight, composer.contentHeight + 18))
                                : Math.max(32, lineHeight + 14)
                            clip: true
                            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                            ScrollBar.vertical.policy: ScrollBar.AlwaysOff
                            background: null

                            TextArea {
                                id: composer
                                objectName: "composer"
                                leftPadding: win.rounded ? 12 : 8
                                rightPadding: win.rounded ? 8 : 6
                                topPadding: composerCard.expanded ? 9 : 7
                                bottomPadding: composerCard.expanded ? 9 : 7
                                wrapMode: TextEdit.Wrap
                                textFormat: TextEdit.PlainText
                                font.pixelSize: win.textSize
                                placeholderText: qsTr("Write a message…")
                                placeholderTextColor: win.quiet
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
                            Layout.preferredHeight: 36
                            Layout.preferredWidth: composerCard.expanded ? 36 : 0
                            Behavior on Layout.preferredWidth { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }
                            Layout.alignment: Qt.AlignBottom
                            Layout.bottomMargin: 1
                            visible: Layout.preferredWidth > 0
                            filled: true
                            round: true
                            text: "↑"
                            description: qsTr("Send")
                            iconSize: win.textSize + 6
                            enabled: composer.text.trim() !== ""
                            onClicked: win.sendDraft()
                        }
                    }
                }
            }

            // Catch up: the newest message of each unread conversation, at a glance.
            Item {
                ColumnLayout {
                    anchors.fill: parent
                    anchors.margins: 12
                    spacing: 10

                    Ink {
                        Layout.fillWidth: true
                        Layout.leftMargin: 2
                        text: qsTr("The newest message in each unread conversation.")
                        color: win.quiet
                        font.pixelSize: Math.max(10, win.textSize - 1)
                        wrapMode: Text.Wrap
                    }

                    ListView {
                        id: catchUpList
                        objectName: "catchUpList"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        clip: true
                        spacing: 8
                        keyNavigationWraps: true
                        model: win.catchingUp ? backend.chats.filter(chat => chat.unread) : []
                        Accessible.name: qsTr("Catch up")
                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AlwaysOff }
                        Keys.onReturnPressed: if (currentItem) currentItem.clicked()
                        Keys.onEnterPressed: if (currentItem) currentItem.clicked()

                        delegate: AbstractButton {
                            id: card
                            required property var modelData
                            required property int index
                            readonly property var event: smartText.findTime(modelData.preview || "", modelData.time, win.now)
                            readonly property string eventKey: modelData.id + "@" + (event.when ? event.when.getTime() : "")
                            readonly property bool eventAdded: win.addedEvents[eventKey] === true
                            width: catchUpList.width
                            padding: 13
                            hoverEnabled: true
                            focusPolicy: Qt.NoFocus
                            Accessible.name: modelData.title
                            Accessible.description: win.previewLine(modelData)
                            onClicked: win.showChat(modelData.id)

                            background: Rectangle {
                                radius: win.rounded ? 12 : 0
                                color: card.hovered ? win.hovered : win.raised
                                border.width: 1
                                border.color: card.ListView.isCurrentItem && catchUpList.activeFocus
                                              ? theme.accent : win.divider
                            }

                            contentItem: ColumnLayout {
                                spacing: 9

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 10

                                    Avatar {
                                        visible: backend.showAvatars
                                        title: card.modelData.title
                                        key: card.modelData.id
                                        network: card.modelData.network || ""
                                        source: card.modelData.avatar || ""
                                        size: Math.max(28, win.textSize + 16)
                                    }
                                    Ink {
                                        Layout.fillWidth: true
                                        text: card.modelData.title
                                        font.weight: Font.DemiBold
                                        elide: Text.ElideRight
                                    }
                                    Ink {
                                        visible: card.modelData.mentioned === true
                                        text: "@"
                                        color: theme.accent
                                        font.weight: Font.Bold
                                        Accessible.name: qsTr("Mentions you")
                                    }
                                    Rectangle {
                                        objectName: "awaitingReplyBadge"
                                        visible: card.modelData.awaitingReply === true
                                        implicitWidth: awaitingLabel.implicitWidth + 14
                                        implicitHeight: awaitingLabel.implicitHeight + 5
                                        radius: win.rounded ? height / 2 : 2
                                        color: theme.accent

                                        Ink {
                                            id: awaitingLabel
                                            anchors.centerIn: parent
                                            text: qsTr("Needs a reply")
                                            color: theme.accentForeground
                                            font.pixelSize: Math.max(10, win.textSize - 2)
                                            font.weight: Font.DemiBold
                                        }
                                    }
                                    Ink {
                                        visible: !card.modelData.awaitingReply && text !== ""
                                        text: win.shortTime(card.modelData.time)
                                        color: win.quiet
                                        font.pixelSize: Math.max(10, win.textSize - 2)
                                    }
                                }

                                Ink {
                                    Layout.fillWidth: true
                                    visible: text !== ""
                                    text: win.previewLine(card.modelData)
                                    wrapMode: Text.Wrap
                                    maximumLineCount: 3
                                    elide: Text.ElideRight
                                    lineHeight: 1.15
                                }

                                Chip {
                                    visible: Boolean(card.event.when)
                                    accented: !card.eventAdded
                                    selected: card.eventAdded
                                    text: !visible ? ""
                                          : card.eventAdded ? qsTr("Added to calendar")
                                          : qsTr("Add to calendar · %1").arg(win.eventTime(card.event.when))
                                    onClicked: if (!card.eventAdded)
                                        win.addToCalendar(card.eventKey, card.modelData.title,
                                                          card.event.when, card.modelData.preview || "")
                                }
                            }
                        }

                        Ink {
                            visible: catchUpList.count === 0
                            anchors.centerIn: parent
                            width: parent.width - 22
                            text: qsTr("You're all caught up.")
                            color: win.quiet
                            wrapMode: Text.Wrap
                            horizontalAlignment: Text.AlignHCenter
                        }
                    }

                    Action {
                        objectName: "markAllReadButton"
                        Layout.alignment: Qt.AlignRight
                        visible: win.unreadCount > 0
                        filled: true
                        text: qsTr("Mark all as read")
                        onClicked: {
                            backend.markAllRead()
                            win.showList()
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
                    ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AlwaysOff }
                    ScrollBar.vertical: ScrollBar { policy: ScrollBar.AlwaysOff }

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
                text: Qt.platform.os === "osx"
                      ? qsTr("Run the login command in Terminal, then select Connect here.")
                      : qsTr("Run visk-telegram login in a terminal, then select Connect here.")
                wrapMode: Text.Wrap
            }

            Action {
                objectName: "telegramCopyLoginCommand"
                visible: Qt.platform.os === "osx" && connectionDialog.showingTelegram
                         && !backend.telegramConnected && !backend.telegramConnecting
                Layout.fillWidth: true
                text: qsTr("Copy login command")
                onClicked: backend.copyTelegramLoginCommand()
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

    // Ctrl+K: one field for conversations, the messages Visk holds, and commands.
    Popup {
        id: palette
        objectName: "palette"
        parent: Overlay.overlay
        x: 10
        y: 10
        width: Math.max(0, win.width - 20)
        height: Math.max(0, Math.min(win.height - 20, 440))
        modal: true
        focus: true
        padding: 0
        onOpened: paletteField.forceActiveFocus()
        onClosed: Qt.callLater(win.focusPage)
        Overlay.modal: Rectangle { color: theme.light ? "#40000000" : "#99000000" }
        background: Rectangle {
            color: theme.background
            border.color: win.divider
            radius: theme.radius
        }

        function show() {
            paletteField.clear()
            paletteList.currentIndex = 0
            open()
        }

        function activate(row) {
            if (!row)
                return
            close()
            if (row.kind === "command")
                row.command.run()
            else
                win.selectChat(row.id)
        }

        // Plain text with every match of term marked, for StyledText.
        function highlight(text, term) {
            const escape = value => value.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
            if (!term)
                return escape(text)
            const lower = text.toLocaleLowerCase()
            let result = ""
            let start = 0
            for (let found = lower.indexOf(term); found >= 0; found = lower.indexOf(term, start)) {
                result += escape(text.slice(start, found)) + "<b><font color=\"" + theme.accent + "\">"
                          + escape(text.slice(found, found + term.length)) + "</font></b>"
                start = found + term.length
            }
            return result + escape(text.slice(start))
        }

        readonly property var commands: [
            { label: qsTr("Catch up"), when: win.unreadCount > 0, run: () => win.showCatchUp() },
            { label: qsTr("Mark all as read"), when: win.unreadCount > 0, run: () => backend.markAllRead() },
            { label: qsTr("Doesn't need a reply"),
              when: win.inChat && backend.chats.some(chat => chat.id === backend.chatId && chat.awaitingReply),
              run: () => backend.dismissReply(backend.chatId) },
            { label: win.splitOpen ? qsTr("Close split view") : qsTr("Split view"), key: "Ctrl+D",
              when: win.inChat, run: () => win.toggleSplit() },
            { label: qsTr("Swap split view panes"), key: "Ctrl+Shift+D", when: win.inChat && win.splitOpen,
              run: () => win.swapPanes() },
            { label: qsTr("Edit contact alias"), key: "F2", when: win.inChat && backend.canAliasActiveContact,
              run: () => settingsDialog.editAlias() },
            { label: qsTr("Settings"), when: true, run: () => settingsDialog.show() },
            { label: qsTr("Toggle timestamps"), key: "Ctrl+T", when: true,
              run: () => win.showTimestamps = !win.showTimestamps },
            { label: qsTr("Toggle reactions"), key: "Ctrl+R", when: true,
              run: () => win.showReactions = !win.showReactions },
            { label: backend.showAvatars ? qsTr("Hide avatars") : qsTr("Show avatars"), key: "Ctrl+Shift+A",
              when: true, run: () => backend.showAvatars = !backend.showAvatars },
            { label: qsTr("Refresh"), key: "Ctrl+Shift+R", when: true, run: () => backend.refresh() },
            { label: qsTr("Larger text"), key: "Ctrl++", when: backend.textZoom < 12, run: () => backend.textZoom += 1 },
            { label: qsTr("Smaller text"), key: "Ctrl+−", when: backend.textZoom > -4, run: () => backend.textZoom -= 1 },
            { label: qsTr("Reset text size"), key: "Ctrl+0", when: backend.textZoom !== 0, run: () => backend.textZoom = 0 },
            { label: qsTr("Connection settings"), when: !backend.sending, run: () => connectionDialog.openProvider(false) },
            { label: qsTr("Keyboard shortcuts"), key: "F1", when: true, run: () => help.open() },
            { label: qsTr("Mention names"), when: true, run: () => mentionDialog.edit() }
        ]

        readonly property var results: {
            if (!palette.visible)
                return []
            const term = paletteField.text.trim().toLocaleLowerCase()
            const rows = []
            backend.chats.filter(chat => !term || chat.title.toLocaleLowerCase().includes(term))
                .slice(0, term ? 6 : 4)
                .forEach((chat, i) => rows.push({
                    kind: "chat", id: chat.id, chat: chat,
                    heading: i === 0 ? qsTr("Conversations") : "",
                    label: palette.highlight(chat.title, term), detail: win.previewLine(chat)
                }))
            if (term.length >= 2)
                backend.searchMessages(term, 8).forEach((hit, i) => rows.push({
                    kind: "message", id: hit.chatId,
                    heading: i === 0 ? qsTr("Messages") : "",
                    label: palette.highlight(hit.text, term),
                    detail: [hit.title, win.shortTime(hit.time)].filter(Boolean).join(" · ")
                }))
            palette.commands.filter(command => command.when && (!term || command.label.toLocaleLowerCase().includes(term)))
                .forEach((command, i) => rows.push({
                    kind: "command", command: command, key: command.key || "",
                    heading: i === 0 ? qsTr("Commands") : "",
                    label: palette.highlight(command.label, term), detail: ""
                }))
            return rows
        }

        contentItem: ColumnLayout {
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true
            spacing: 0

            RowLayout {
                Layout.fillWidth: true
                Layout.margins: 8
                spacing: 6

                Field {
                    id: paletteField
                    objectName: "paletteField"
                    Layout.fillWidth: true
                    placeholderText: qsTr("Search or run a command")
                    Accessible.name: placeholderText
                    onTextChanged: paletteList.currentIndex = 0
                    onAccepted: palette.activate(palette.results[Math.max(0, paletteList.currentIndex)])
                    Keys.onUpPressed: paletteList.decrementCurrentIndex()
                    Keys.onDownPressed: paletteList.incrementCurrentIndex()
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 1
                color: win.divider
            }

            ListView {
                id: paletteList
                objectName: "paletteList"
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.margins: 6
                clip: true
                keyNavigationWraps: true
                model: palette.results
                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AlwaysOff }

                delegate: AbstractButton {
                    id: paletteRow
                    required property var modelData
                    required property int index
                    readonly property int headingHeight: modelData.heading ? Math.max(24, win.textSize + 14) : 0
                    width: paletteList.width
                    height: Math.max(40, win.textSize * (modelData.detail ? 2 : 1) + 24) + headingHeight
                    topPadding: headingHeight + 4
                    bottomPadding: 4
                    leftPadding: 10
                    rightPadding: 10
                    hoverEnabled: true
                    focusPolicy: Qt.NoFocus
                    Accessible.name: modelData.kind === "command" ? modelData.command.label : labelText.text
                    Accessible.description: modelData.detail
                    onClicked: palette.activate(modelData)
                    onHoveredChanged: if (hovered) paletteList.currentIndex = index

                    background: Item {
                        Ink {
                            visible: paletteRow.modelData.heading !== ""
                            x: 8
                            width: parent.width - 16
                            height: paletteRow.headingHeight
                            verticalAlignment: Text.AlignVCenter
                            text: (paletteRow.modelData.heading || "").toLocaleUpperCase()
                            color: win.quiet
                            font.pixelSize: Math.max(10, win.textSize - 2)
                            font.weight: Font.DemiBold
                            font.letterSpacing: 0.6
                        }

                        Rectangle {
                            anchors.fill: parent
                            anchors.topMargin: paletteRow.headingHeight
                            radius: Math.min(theme.radius, 8)
                            color: paletteRow.ListView.isCurrentItem ? win.raised : "transparent"

                            Rectangle {
                                visible: paletteRow.ListView.isCurrentItem
                                anchors.left: parent.left
                                anchors.top: parent.top
                                anchors.bottom: parent.bottom
                                anchors.topMargin: 6
                                anchors.bottomMargin: 6
                                width: 2
                                color: theme.accent
                            }
                        }
                    }

                    contentItem: RowLayout {
                        spacing: 10

                        Avatar {
                            visible: backend.showAvatars && paletteRow.modelData.kind === "chat"
                            title: paletteRow.modelData.chat ? paletteRow.modelData.chat.title : ""
                            source: paletteRow.modelData.chat ? paletteRow.modelData.chat.avatar || "" : ""
                            key: paletteRow.modelData.id || ""
                            size: Math.max(26, win.textSize + 14)
                        }

                        Rectangle {
                            visible: paletteRow.modelData.kind !== "chat"
                            implicitWidth: Math.max(26, win.textSize + 14)
                            implicitHeight: implicitWidth
                            radius: win.rounded ? 7 : 0
                            color: win.raised

                            NetworkIcon {
                                visible: paletteRow.modelData.kind === "message"
                                anchors.centerIn: parent
                                width: parent.width * 0.55
                                height: width
                            }
                            Ink {
                                visible: paletteRow.modelData.kind === "command"
                                anchors.centerIn: parent
                                text: win.rightToLeft ? "‹" : "›"
                                color: win.quiet
                                font.pixelSize: win.textSize + 4
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2

                            Ink {
                                id: labelText
                                Layout.fillWidth: true
                                textFormat: Text.StyledText
                                text: paletteRow.modelData.label
                                elide: Text.ElideRight
                                maximumLineCount: 1
                            }
                            Ink {
                                Layout.fillWidth: true
                                visible: text !== ""
                                text: paletteRow.modelData.detail || ""
                                color: win.quiet
                                font.pixelSize: Math.max(10, win.textSize - 2)
                                elide: Text.ElideRight
                                maximumLineCount: 1
                            }
                        }

                        Ink {
                            visible: text !== ""
                            text: win.shortcutLabel(paletteRow.modelData.key || "")
                            color: win.quiet
                            font.pixelSize: Math.max(10, win.textSize - 2)
                        }
                    }
                }

                Ink {
                    visible: paletteList.count === 0
                    anchors.centerIn: parent
                    width: parent.width - 22
                    text: qsTr("Nothing found")
                    color: win.quiet
                    wrapMode: Text.Wrap
                    horizontalAlignment: Text.AlignHCenter
                }
            }

            Ink {
                Layout.fillWidth: true
                Layout.leftMargin: 14
                Layout.rightMargin: 14
                Layout.bottomMargin: 9
                Layout.topMargin: 2
                text: qsTr("↑ ↓ to choose · Enter to open · Esc to close")
                color: win.quiet
                font.pixelSize: Math.max(10, win.textSize - 2)
                elide: Text.ElideRight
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
                    { key: "Ctrl+K", label: qsTr("Search and commands") },
                    { key: "Ctrl+F", label: qsTr("Find a conversation") },
                    { key: "F2", label: qsTr("Edit contact alias") },
                    { key: win.resizeModifiers + "↑ / ↓", label: qsTr("Resize window") },
                    { key: "Ctrl++ / −", label: qsTr("Text size") },
                    { key: "Ctrl+0", label: qsTr("Reset text size") },
                    { key: "Ctrl+D", label: qsTr("Split view") },
                    { key: "Ctrl+1 / 2", label: qsTr("Go to the first or second pane") },
                    { key: "Ctrl+Shift+D", label: qsTr("Swap split view panes") },
                    { key: "Ctrl+R", label: qsTr("Toggle reactions") },
                    { key: "Ctrl+Shift+A", label: qsTr("Toggle avatars") },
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
                        text: win.shortcutLabel(helpRow.modelData.key)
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

    // Settings: the open contact's alias, the connection and the names that
    // mention you, with room for more.
    Popup {
        id: settingsDialog
        objectName: "settingsDialog"
        property string chatId: ""
        // Whether the open conversation is a contact that can have an alias.
        property bool showsAlias: false
        property bool hadAlias: false
        property bool saveFailed: false
        anchors.centerIn: Overlay.overlay
        width: Math.min(win.width - 28, 327)
        height: Math.min(implicitHeight, win.height - 28)
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        padding: 16
        Overlay.modal: Rectangle { color: theme.light ? "#40000000" : "#99000000" }
        onOpened: {
            if (showsAlias) {
                aliasField.forceActiveFocus()
                aliasField.selectAll()
            } else {
                closeSettings.forceActiveFocus()
            }
        }
        onClosed: Qt.callLater(win.focusPage)

        function show() {
            chatId = backend.chatId
            showsAlias = win.inChat && backend.canAliasActiveContact
            aliasField.text = showsAlias ? backend.contactAlias(chatId) : ""
            hadAlias = aliasField.text !== ""
            saveFailed = false
            open()
        }

        function editAlias() {
            if (win.inChat && backend.canAliasActiveContact)
                show()
        }

        function save(alias) {
            if (backend.setContactAlias(chatId, alias.trim()))
                close()
            else
                saveFailed = true
        }

        // Closes settings before opening the next dialog, which takes the focus.
        function openFrom(next) {
            close()
            next()
        }

        background: Rectangle {
            color: theme.background
            border.color: win.divider
            radius: theme.radius
        }

        // Scrolls when the window is too short to show every setting.
        contentItem: Flickable {
            id: settingsScroll
            clip: true
            implicitHeight: settingsColumn.implicitHeight
            contentWidth: width
            contentHeight: settingsColumn.implicitHeight
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            ColumnLayout {
                id: settingsColumn
                width: settingsScroll.width
                LayoutMirroring.enabled: win.rightToLeft
                LayoutMirroring.childrenInherit: true
                spacing: 10

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6

                    Ink {
                        Layout.fillWidth: true
                        text: qsTr("Settings")
                        font.pixelSize: win.textSize + 3
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                    }

                    Action {
                        id: closeSettings
                        objectName: "closeSettingsButton"
                        text: "×"
                        description: qsTr("Close")
                        iconSize: win.textSize + 6
                        onClicked: settingsDialog.close()
                    }
                }

                ColumnLayout {
                    objectName: "aliasSettings"
                    visible: settingsDialog.showsAlias
                    Layout.fillWidth: true
                    spacing: 6

                    Ink {
                        Layout.fillWidth: true
                        text: qsTr("Contact alias")
                        color: win.quiet
                        font.pixelSize: Math.max(10, win.textSize - 2)
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6

                        Field {
                            id: aliasField
                            objectName: "contactAliasField"
                            Layout.fillWidth: true
                            maximumLength: 100
                            placeholderText: qsTr("Alias")
                            Accessible.name: placeholderText
                            onTextEdited: settingsDialog.saveFailed = false
                            onAccepted: if (saveAlias.enabled) settingsDialog.save(text)
                        }

                        Action {
                            id: saveAlias
                            objectName: "saveAliasButton"
                            text: qsTr("Save")
                            filled: true
                            enabled: settingsDialog.hadAlias || aliasField.text.trim() !== ""
                            onClicked: settingsDialog.save(aliasField.text)
                        }
                    }

                    Ink {
                        Layout.fillWidth: true
                        visible: settingsDialog.saveFailed
                        text: qsTr("Could not save the alias.")
                        wrapMode: Text.Wrap
                    }

                    Action {
                        objectName: "removeAliasButton"
                        visible: settingsDialog.hadAlias
                        text: qsTr("Remove alias")
                        onClicked: settingsDialog.save("")
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.topMargin: 4
                        Layout.preferredHeight: 1
                        color: win.divider
                    }
                }

                Ink {
                    Layout.fillWidth: true
                    text: qsTr("Connection")
                    color: win.quiet
                    font.pixelSize: Math.max(10, win.textSize - 2)
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    LiveDot {
                        objectName: "liveStatus"
                        Layout.preferredWidth: 8
                        Layout.preferredHeight: 8
                        Layout.leftMargin: 2
                    }

                    Ink {
                        Layout.fillWidth: true
                        text: backend.live ? qsTr("Live") : qsTr("Live updates unavailable")
                        elide: Text.ElideRight
                    }
                }

                Action {
                    objectName: "connectionSettingsButton"
                    Layout.fillWidth: true
                    enabled: !backend.sending
                    text: qsTr("Connection settings")
                    onClicked: settingsDialog.openFrom(() => connectionDialog.openProvider(false))
                }

                Action {
                    Layout.fillWidth: true
                    text: qsTr("Mention names")
                    onClicked: settingsDialog.openFrom(() => mentionDialog.edit())
                }

                Action {
                    Layout.fillWidth: true
                    text: qsTr("Keyboard shortcuts")
                    onClicked: settingsDialog.openFrom(() => help.open())
                }
            }
        }
    }

    // Your names or nicknames: messages that name one are outlined, and their
    // chats get an @ in the list until read.
    Popup {
        id: mentionDialog
        objectName: "mentionDialog"
        anchors.centerIn: Overlay.overlay
        width: Math.min(win.width - 28, 327)
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape
        padding: 16
        Overlay.modal: Rectangle { color: theme.light ? "#40000000" : "#99000000" }
        onOpened: {
            mentionField.forceActiveFocus()
            mentionField.selectAll()
        }
        onClosed: Qt.callLater(win.focusPage)

        function edit() {
            mentionField.text = backend.mentionNames.join(", ")
            open()
        }

        function save() {
            backend.mentionNames = mentionField.text.split(/[\s,;]+/)
            close()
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
                text: qsTr("Mention names")
                font.pixelSize: win.textSize + 3
                font.weight: Font.DemiBold
                wrapMode: Text.Wrap
            }

            Ink {
                Layout.fillWidth: true
                text: qsTr("Messages that name you, with or without @, are outlined, and their chats get an @ until you read them. Separate names with commas.")
                color: win.quiet
                wrapMode: Text.Wrap
            }

            Field {
                id: mentionField
                objectName: "mentionNamesField"
                Layout.fillWidth: true
                maximumLength: 400
                placeholderText: "@nickname"
                Accessible.name: qsTr("Mention names")
                onAccepted: mentionDialog.save()
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Item { Layout.fillWidth: true }
                Action {
                    text: qsTr("Cancel")
                    onClicked: mentionDialog.close()
                }
                Action {
                    objectName: "saveMentionNamesButton"
                    text: qsTr("Save")
                    filled: true
                    onClicked: mentionDialog.save()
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
