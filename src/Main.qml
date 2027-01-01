import QtCore
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import Orex

ApplicationWindow {
    id: window
    width: 1280
    height: 800
    visible: true
    // Where you are, for the window list: session, then tab.
    title: {
        const session = sessionRow?.label ?? ""
        const tab = backend.windows.find(w => w.window_id === backend.activeWindow)?.label ?? ""
        return [tab, session, "orex"].filter(x => x.length > 0).join(" · ")
    }
    // Behind the panes, the tab bar, and the list: a step darker than the
    // panes' own background, so each pane reads as a card, as in Rex.
    readonly property color fg: Qt.color(theme.foreground)
    readonly property bool lightTheme: Qt.color(theme.background).hslLightness > 0.5
    readonly property color chrome: Qt.darker(theme.background, lightTheme ? 1.06 : 1.45)
    readonly property color hairline: Qt.rgba(fg.r, fg.g, fg.b, 0.12)
    // One measure lines everything up: the space around and between panes
    // (Workspace's kGap matches), the tab track's inset, and the height both
    // top rows share, so the list's header and the tab bar sit on one line.
    readonly property int gutter: 8
    readonly property int topRow: 48
    // Text in the list starts here; each level under it 16 further in.
    readonly property int listInset: 14
    readonly property var sessionRow: backend.sessionChoices.find(r => r.kind === "session" && r.session_id === backend.currentSession
                                                                   && r.host === backend.currentHost) ?? null
    color: chrome
    Material.theme: lightTheme ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground
    Material.roundedScale: theme.radius

    // The action whose new keys Settings is waiting for, if any.
    property string recordingShortcut: ""
    // What the last new shortcut took from another action, shown in Settings.
    property string shortcutNotice: ""

    function esc(t) { return (t ?? "").replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;") }
    // A title the way Rex shows one: the program, then its directory dimmed.
    function titleMarkup(name, detail, raw) {
        const dim = Qt.rgba(fg.r, fg.g, fg.b, 0.5).toString()
        return (raw ? name : esc(name)) + ((detail ?? "").length > 0 ? " <font color=\"" + dim + "\">" + esc(detail) + "</font>" : "")
    }

    // Actions that need a dialog or only change this window run here; the
    // rest go to the backend, which turns them into Rex API calls.
    function run(id) {
        if (id === "palette") picker.show("actions")
        else if (id === "session.switch") picker.show("sessions")
        else if (id === "activity") picker.show("activity")
        else if (id === "overview") backend.overview = !backend.overview
        else if (id === "forward.close") picker.show("forwards")
        else if (id === "help") help.open()
        else if (id === "sidebar.toggle") sidebar.open = !sidebar.open
        else if (id === "sidebar.activity") { sidebar.open = true; backend.activityOnly = !backend.activityOnly }
        else if (id === "sidebar.activity.by_priority" || id === "sidebar.activity.by_session") {
            sidebar.open = true
            backend.activityOnly = true
            backend.activityBySession = id === "sidebar.activity.by_session"
        }
        else if (id === "sidebar.activity.idle") backend.activityIdle = !backend.activityIdle
        else if (id === "sidebar.filter") { sidebar.open = true; filterField.forceActiveFocus() }
        else if (id === "host.add") addHost.begin()
        else if (id === "settings") settingsPanel.open()
        else if (id === "pair") pairDialog.begin()
        else if (id === "undo.close") { undoToast.shown = false; backend.undoClose() }
        else if (id === "tab.rename") rename.ask(id, qsTr("Rename Tab"), backend.windows.find(w => w.window_id === backend.activeWindow)?.label ?? "")
        else if (id === "session.rename") rename.ask(id, qsTr("Rename Session"), backend.sessions.find(s => s.session_id === backend.currentSession)?.label ?? "")
        else if (!backend.overview || !overview.run(id)) backend.perform(id)
    }

    // One shortcut per action that has one, so the help, the palette, and
    // the keys can't disagree. Shortcuts see keys before the terminal does.
    Instantiator {
        model: backend.actions.filter(a => a.shortcut.length > 0)
        delegate: Shortcut {
            required property var modelData
            sequences: [modelData.shortcut]
            context: Qt.ApplicationShortcut
            enabled: window.recordingShortcut.length === 0  // Settings is listening for new keys
            onActivated: window.run(modelData.id)
        }
    }
    Shortcut { sequence: "Ctrl+Shift+]"; context: Qt.ApplicationShortcut; onActivated: backend.stepWindow(1) }
    Shortcut { sequence: "Ctrl+Shift+["; context: Qt.ApplicationShortcut; onActivated: backend.stepWindow(-1) }
    Instantiator {
        model: 9
        delegate: Shortcut {
            required property int index
            sequence: "Alt+" + (index + 1)
            context: Qt.ApplicationShortcut
            onActivated: backend.perform("tab.goto", index + 1)
        }
    }
    // Sessions by number, as Rex's ⌘1…9 (Cmd is Ctrl+Shift here), counted
    // down the switcher: each host's sessions in turn.
    readonly property var numberedSessions: backend.sessionChoices.filter(r => r.kind === "session")
    Instantiator {
        model: 9
        delegate: Shortcut {
            required property int index
            sequence: "Ctrl+Shift+" + (index + 1)
            context: Qt.ApplicationShortcut
            onActivated: if (index < window.numberedSessions.length) backend.selectSession(window.numberedSessions[index].session_id)
        }
    }

    // While the sidebar is hidden: a thin strip on the left edge that only
    // watches the pointer (clicks pass through to the panes), and the tab it
    // brings out to open the sidebar again.
    Item {
        id: edge
        visible: !sidebar.open
        z: 3000
        width: 6
        height: parent.height
        HoverHandler {
            id: edgeHover
            // Remember where along the edge the pointer is, so the tab comes
            // out right there. It stops following once the pointer is on the
            // tab itself, so it holds still to be clicked.
            onPointChanged: if (hovered && !tabHover.hovered) revealTab.pointerY = point.position.y
        }
    }
    Rectangle {
        id: revealTab
        readonly property bool shown: !sidebar.open && (edgeHover.hovered || tabHover.hovered)
        property real pointerY: 8
        z: 3001
        width: 26
        height: 40
        x: shown ? 0 : -width
        // Centered on the pointer, kept inside the window.
        y: Math.round(Math.max(4, Math.min(window.height - height - 4, pointerY - height / 2)))
        radius: Math.min(6, theme.radius)
        color: tabHover.hovered ? Material.accent : Qt.lighter(theme.surface, 1.3)
        border.color: Material.accent
        Behavior on x { NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }
        Label {
            anchors.centerIn: parent
            text: "›"
            font.pixelSize: 18
            color: tabHover.hovered ? theme.accentForeground : theme.foreground
        }
        HoverHandler { id: tabHover; cursorShape: Qt.PointingHandCursor }
        TapHandler { onTapped: sidebar.open = true }
        ToolTip.visible: tabHover.hovered
        ToolTip.text: qsTr("Show sessions") + "  (Ctrl+Shift+B)"
        ToolTip.delay: 400
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        Rectangle {
            id: sidebar
            // Collapsed, the sidebar takes no room at all; pointing at the
            // window's left edge brings out a tab that opens it again.
            property bool open: true
            // How wide it is when open; dragging its right edge changes it,
            // and orex remembers it.
            property real openWidth: 200
            visible: open
            Layout.preferredWidth: open ? openWidth : 0
            Layout.fillHeight: true
            color: window.chrome
            clip: true

            Settings {
                category: "sidebar"
                property alias width: sidebar.openWidth
            }

            // The right edge: drag it to make the list wider or narrower.
            Item {
                id: sidebarEdge
                z: 10
                anchors.right: parent.right
                width: 6
                height: parent.height
                HoverHandler { id: edgeGrip; cursorShape: Qt.SplitHCursor }
                DragHandler {
                    id: edgeDrag
                    target: null
                    xAxis.enabled: true
                    yAxis.enabled: false
                    onCentroidChanged: if (active) {
                        const x = sidebarEdge.mapToItem(window.contentItem, centroid.position).x
                        sidebar.openWidth = Math.round(Math.max(160, Math.min(520, x)))
                    }
                }
                Rectangle {
                    anchors.right: parent.right
                    width: 2
                    height: parent.height
                    color: Material.accent
                    visible: edgeGrip.hovered || edgeDrag.active
                    opacity: edgeDrag.active ? 1 : 0.6
                }
            }

            // The title row, as tall as the tab bar beside it.
            Item {
                id: sidebarHeader
                width: parent.width
                height: window.topRow
                IconButton {
                    id: hideButton
                    anchors.right: parent.right
                    anchors.rightMargin: 6
                    anchors.verticalCenter: parent.verticalCenter
                    glyph: "sidebar"
                    tip: qsTr("Hide sidebar") + "  (Ctrl+Shift+B)"
                    onClicked: sidebar.open = false
                }
                IconButton {
                    anchors.right: hideButton.left
                    anchors.verticalCenter: parent.verticalCenter
                    glyph: "grid"
                    checked: backend.overview
                    tip: qsTr("Overview of pinned tabs and sessions") + "  (Ctrl+Shift+G)"
                    onClicked: backend.overview = !backend.overview
                }
            }

            // Rex's sidebar: each host, its sessions as headings, and each
            // session's tabs on one rounded card, a row per tab.
            ListView {
                id: sessionList
                anchors.fill: parent
                anchors.topMargin: sidebarHeader.height
                anchors.bottomMargin: sidebarFooter.height
                visible: sidebar.open
                clip: true
                model: backend.sessions
                boundsBehavior: Flickable.StopAtBounds
                delegate: Item {
                    id: row
                    required property var modelData
                    required property int index
                    readonly property string kind: modelData.kind ?? "session"
                    readonly property bool isHost: kind === "host"
                    readonly property bool isSession: kind === "session" || isGroup
                    // In Activity: a priority group's heading, and a pane under it.
                    readonly property bool isGroup: kind === "group"
                    readonly property bool isPane: kind === "pane"
                    readonly property bool isTab: kind === "tab" || isPane
                    readonly property bool placeholder: kind === "placeholder"
                    readonly property bool current: modelData.session_id === backend.currentSession
                                                    && modelData.host === backend.currentHost
                    readonly property string status: modelData.status ?? ""
                    readonly property color statusColor: status === "blocked" || status === "error" ? theme.red
                                                       : status === "done" ? theme.green : Material.accent
                    width: ListView.view.width
                    readonly property bool hasWhere: (modelData.where ?? "").length > 0
                    readonly property bool hasMsg: (modelData.msg ?? "").length > 0
                    height: isHost ? (index === 0 ? 40 : 52) : isSession ? 32
                          : isPane ? 22 + 17 + (hasWhere ? 15 : 0) + (hasMsg ? 24 : 0) : isTab ? 38 : 30

                    HoverHandler { id: hover }

                    // A host: its icon, its name, and its menu.
                    Item {
                        visible: row.isHost
                        anchors.fill: parent
                        Image {
                            id: hostIcon
                            x: window.listInset
                            anchors.bottom: parent.bottom
                            anchors.bottomMargin: 10
                            source: "qrc:/icons/ui/host.svg"
                            width: 16; height: 16
                            sourceSize: Qt.size(32, 32)
                        }
                        Label {
                            anchors.left: hostIcon.right
                            anchors.leftMargin: 8
                            anchors.right: hostMore.left
                            anchors.verticalCenter: hostIcon.verticalCenter
                            elide: Text.ElideRight
                            text: row.modelData.host_label ?? ""
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                        }
                        IconButton {
                            id: hostMore
                            anchors.right: parent.right
                            anchors.rightMargin: 6
                            anchors.verticalCenter: hostIcon.verticalCenter
                            glyph: "more"
                            tip: qsTr("Host")
                            onClicked: {
                                hostMenu.hostKey = row.modelData.host
                                hostMenu.paused = row.modelData.paused ?? false
                                hostMenu.popup(hostMore, 0, hostMore.height)
                            }
                        }
                    }

                    // A session: a quiet heading with + for a tab and a fold.
                    Item {
                        visible: row.isSession
                        anchors.fill: parent
                        Label {
                            anchors.left: parent.left
                            anchors.leftMargin: window.listInset
                            anchors.right: sessionButtons.left
                            anchors.rightMargin: 6
                            anchors.verticalCenter: parent.verticalCenter
                            elide: Text.ElideRight
                            text: (row.modelData.muted ? "🔕 " : "") + (row.modelData.label ?? "")
                            font.pixelSize: 12
                            font.weight: Font.DemiBold
                            color: row.current ? Material.accent : theme.foreground
                            opacity: row.current ? 0.95 : 0.55
                        }
                        Row {
                            id: sessionButtons
                            anchors.right: parent.right
                            anchors.rightMargin: 6
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 0
                            // Folded, the session still says if a tab needs you.
                            Rectangle {
                                visible: (row.modelData.collapsed ?? false) && row.status.length > 0 && row.status !== "idle"
                                anchors.verticalCenter: parent.verticalCenter
                                width: 7; height: 7; radius: 3.5
                                color: row.statusColor
                            }
                            Image {
                                visible: !row.isGroup && backend.pinned.includes(row.modelData.session_id)
                                anchors.verticalCenter: parent.verticalCenter
                                source: "qrc:/icons/ui/pin.svg"
                                width: 12; height: 12
                                sourceSize: Qt.size(24, 24)
                                opacity: 0.75
                            }
                            IconButton {
                                visible: !row.isGroup
                                glyph: "plus"
                                tip: qsTr("New tab in %1").arg(row.modelData.label ?? "")
                                onClicked: backend.newTab(row.modelData.session_id)
                            }
                            IconButton {
                                glyph: row.modelData.collapsed ? "chevron-right" : "chevron-down"
                                tip: row.modelData.collapsed ? qsTr("Show tabs") : qsTr("Hide tabs")
                                onClicked: backend.toggleCollapsed(row.modelData.host, row.modelData.session_id)
                            }
                        }
                    }

                    // A tab: part of its session's card, rounded at the ends.
                    Item {
                        visible: row.isTab
                        anchors.fill: parent
                        anchors.leftMargin: 6
                        anchors.rightMargin: 6
                        clip: true
                        Rectangle {
                            readonly property bool first: row.modelData.first ?? true
                            readonly property bool last: row.modelData.last ?? true
                            width: parent.width
                            y: first ? 0 : -12
                            height: parent.height + (first ? 0 : 12) + (last ? 0 : 12)
                            radius: 10
                            color: Qt.rgba(window.fg.r, window.fg.g, window.fg.b, window.lightTheme ? 0.05 : 0.045)
                        }
                        // The tab on screen, or under the pointer.
                        Rectangle {
                            anchors.fill: parent
                            anchors.margins: 3
                            radius: 8
                            color: row.modelData.focused ? Qt.rgba(Material.accent.r, Material.accent.g, Material.accent.b, 0.2)
                                 : hover.hovered ? Qt.rgba(window.fg.r, window.fg.g, window.fg.b, 0.06) : "transparent"
                        }
                        Image {
                            id: tabPin
                            visible: backend.pinned.includes(row.modelData.window_id)
                            anchors.right: tabMore.visible ? tabMore.left : parent.right
                            anchors.rightMargin: tabMore.visible ? 2 : 10
                            anchors.verticalCenter: parent.verticalCenter
                            source: "qrc:/icons/ui/pin.svg"
                            width: 12; height: 12
                            sourceSize: Qt.size(24, 24)
                            opacity: 0.75
                        }
                        // The tab's panes, as up to three stacked icons, badged
                        // with its most urgent status.
                        Item {
                            id: stack
                            readonly property var icons: row.modelData.icons ?? []
                            x: window.listInset - 6
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.verticalCenterOffset: 1
                            width: 20; height: 20
                            Repeater {
                                model: Math.max(0, Math.min(stack.icons.length, 3) - 1)
                                Rectangle {
                                    required property int index
                                    x: 2 + index; y: -3 - index * 2.5
                                    width: 20 - 4 - index * 2; height: 6
                                    radius: 3
                                    color: Qt.rgba(window.fg.r, window.fg.g, window.fg.b, 0.18 - index * 0.06)
                                }
                            }
                            Rectangle {
                                anchors.fill: parent
                                radius: 6
                                color: Qt.tint(window.chrome, Qt.rgba(window.fg.r, window.fg.g, window.fg.b, 0.1))
                                Image {
                                    readonly property string url: stack.icons.length > 0 ? stack.icons[0] : ""
                                    anchors.centerIn: parent
                                    source: url.length > 0 ? url : "qrc:/icons/ui/terminal.svg"
                                    width: url.length > 0 ? 14 : 16
                                    height: width
                                    sourceSize: Qt.size(32, 32)
                                }
                            }
                            Rectangle {
                                id: listBadge
                                visible: row.status.length > 0 && row.status !== "idle"
                                x: parent.width - width + 3; y: -3
                                width: 9; height: 9; radius: 4.5
                                color: row.statusColor
                                border.width: 1.5
                                border.color: window.chrome
                            }
                        }
                        // Program and directory, the directory dimmed, as Rex
                        // names a tab nobody named; a blocked program's question.
                        Text {
                            anchors.left: stack.right
                            anchors.leftMargin: 10
                            anchors.right: tabPin.visible ? tabPin.left : tabMore.visible ? tabMore.left : parent.right
                            anchors.rightMargin: 8
                            anchors.verticalCenter: parent.verticalCenter
                            elide: Text.ElideRight
                            textFormat: Text.StyledText
                            font.pixelSize: 13
                            font.weight: row.modelData.focused ? Font.DemiBold : Font.Normal
                            color: theme.foreground
                            visible: !row.isPane
                            text: (row.modelData.rang ? "🔔 " : "") + window.titleMarkup(row.modelData.name ?? row.modelData.title, row.modelData.detail)
                        }
                        // In Activity: the pane's title, its session (when grouped
                        // by priority), and the program's message in a capsule
                        // that scrolls when it's too long, as Rex's rows show them.
                        Column {
                            visible: row.isPane
                            anchors.left: stack.right
                            anchors.leftMargin: 10
                            anchors.right: tabPin.visible ? tabPin.left : parent.right
                            anchors.rightMargin: 8
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 2
                            Text {
                                width: parent.width
                                elide: Text.ElideRight
                                textFormat: Text.StyledText
                                font.pixelSize: 13
                                font.weight: row.modelData.focused ? Font.DemiBold : Font.Normal
                                color: theme.foreground
                                text: (row.modelData.rang ? "🔔 " : "") + window.esc(row.modelData.title ?? "")
                            }
                            Label {
                                visible: row.hasWhere
                                width: parent.width
                                elide: Text.ElideRight
                                text: row.modelData.where ?? ""
                                font.pixelSize: 11
                                opacity: 0.55
                            }
                            Rectangle {
                                visible: row.hasMsg
                                width: Math.min(parent.width, msgText.implicitWidth + 16)
                                height: 20
                                radius: 10
                                clip: true
                                color: Qt.rgba(row.statusColor.r, row.statusColor.g, row.statusColor.b, 0.14)
                                Text {
                                    id: msgText
                                    readonly property real overflow: Math.max(0, implicitWidth + 16 - parent.width)
                                    x: 8
                                    // Not scrolling, a long message ends in an ellipsis.
                                    width: backend.scrollMessages ? implicitWidth : parent.width - 16
                                    elide: backend.scrollMessages ? Text.ElideNone : Text.ElideRight
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: row.modelData.msg ?? ""
                                    font.pixelSize: 11
                                    color: theme.foreground
                                    SequentialAnimation on x {
                                        running: backend.scrollMessages && msgText.overflow > 0 && row.hasMsg
                                        loops: Animation.Infinite
                                        PauseAnimation { duration: 1500 }
                                        NumberAnimation { from: 8; to: 8 - msgText.overflow; duration: msgText.overflow * 30 }
                                        PauseAnimation { duration: 1500 }
                                        NumberAnimation { to: 8; duration: 300 }
                                        onRunningChanged: if (!running) msgText.x = 8
                                    }
                                }
                            }
                        }
                        IconButton {
                            id: tabMore
                            visible: !row.isPane && (hover.hovered || (row.modelData.focused ?? false))
                            anchors.right: parent.right
                            anchors.rightMargin: 4
                            anchors.verticalCenter: parent.verticalCenter
                            glyph: "more"
                            tip: qsTr("Tab")
                            onClicked: {
                                listMenu.sessionId = row.modelData.session_id
                                listMenu.windowId = row.modelData.window_id
                                listMenu.label = row.modelData.label ?? ""
                                listMenu.popup(tabMore, 0, tabMore.height)
                            }
                        }
                        // Between tabs, a hairline that starts at the titles.
                        Rectangle {
                            visible: !(row.modelData.last ?? true)
                            anchors.bottom: parent.bottom
                            x: stack.x + stack.width + 10
                            width: parent.width - x
                            height: 1
                            color: window.hairline
                        }
                    }

                    Label {
                        visible: row.placeholder
                        x: window.listInset
                        anchors.verticalCenter: parent.verticalCenter
                        text: row.modelData.label ?? ""
                        font.italic: true
                        font.pixelSize: 12
                        opacity: 0.45
                    }

                    // Drag another tab of the session on screen onto a pane to
                    // split it in there, as with a pill in the tab bar.
                    opacity: rowDrag.active ? 0.5 : 1
                    DragHandler {
                        id: rowDrag
                        enabled: row.kind === "tab" && row.current && !(row.modelData.focused ?? false) && !backend.overview
                        target: null
                        onCentroidChanged: if (active)
                            paneArea.trackDrop(row.modelData.window_id, row.mapToItem(paneArea, centroid.position), true)
                        onActiveChanged: if (!active) paneArea.finishDrop()
                    }

                    ToolTip.visible: hover.hovered && row.isTab && (row.modelData.title ?? "").length > 28
                    ToolTip.text: row.modelData.title ?? ""
                    ToolTip.delay: 700
                    TapHandler {
                        enabled: row.isTab || row.isSession
                        onTapped: row.isPane ? backend.focusPane(row.modelData.session_id, row.modelData.block_id)
                                : row.isGroup ? backend.toggleCollapsed(row.modelData.host, row.modelData.session_id)
                                : row.isTab ? backend.focusTab(row.modelData.session_id, row.modelData.window_id)
                                : backend.selectSession(row.modelData.session_id)
                    }
                    TapHandler {
                        enabled: row.isTab && !row.isPane
                        acceptedButtons: Qt.MiddleButton
                        onTapped: backend.closeTab(row.modelData.session_id, row.modelData.window_id)
                    }
                    TapHandler {
                        id: rightTap
                        // A pane's row has its tab's menu, except in Activity.
                        enabled: (row.isSession || row.isTab) && !row.isGroup && (!row.isPane || row.modelData.window_id !== undefined)
                        acceptedButtons: Qt.RightButton
                        onTapped: {
                            listMenu.sessionId = row.modelData.session_id
                            listMenu.windowId = row.isTab ? row.modelData.window_id : ""
                            listMenu.label = row.modelData.label ?? ""
                            listMenu.host = row.modelData.host ?? ""
                            // Where the click was: Wayland gives no global cursor position.
                            listMenu.popup(row, rightTap.point.position.x, rightTap.point.position.y)
                        }
                    }
                }
            }

            // Lit while a pane dragged over the list would become a tab.
            Rectangle {
                anchors.fill: sessionList
                anchors.margins: 4
                z: 5
                visible: paneArea.toTabBar && sidebar.open
                radius: 10
                color: Qt.rgba(Material.accent.r, Material.accent.g, Material.accent.b, 0.12)
                border.color: Material.accent
                border.width: 2
            }

            // Settings, the tab filter, and the Activity view, along the
            // bottom as in Rex's sidebar.
            Item {
                id: sidebarFooter
                anchors.bottom: parent.bottom
                width: parent.width
                height: 48
                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 6
                    anchors.rightMargin: 6
                    spacing: 4
                    IconButton {
                        glyph: "gear"
                        tip: qsTr("Settings") + "  (Ctrl+,)"
                        onClicked: settingsPanel.open()
                    }
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 30
                        radius: 15
                        color: Qt.rgba(window.fg.r, window.fg.g, window.fg.b, 0.06)
                        border.color: filterField.activeFocus ? Material.accent : "transparent"
                        Image {
                            id: searchIcon
                            x: 9
                            anchors.verticalCenter: parent.verticalCenter
                            source: "qrc:/icons/ui/search.svg"
                            width: 14; height: 14
                            sourceSize: Qt.size(28, 28)
                            opacity: 0.7
                        }
                        TextInput {
                            id: filterField
                            anchors.left: searchIcon.right
                            anchors.leftMargin: 6
                            anchors.right: parent.right
                            anchors.rightMargin: 10
                            anchors.verticalCenter: parent.verticalCenter
                            color: theme.foreground
                            selectionColor: Material.accent
                            font.pixelSize: 12
                            clip: true
                            text: backend.sidebarFilter
                            onTextEdited: backend.sidebarFilter = text
                            Keys.onEscapePressed: { backend.sidebarFilter = ""; text = ""; focus = false }
                            Label {
                                visible: filterField.text.length === 0
                                anchors.verticalCenter: parent.verticalCenter
                                text: qsTr("Filter tabs")
                                font.pixelSize: 12
                                opacity: 0.45
                            }
                        }
                    }
                    // With Activity on: how it groups, and whether idle programs show.
                    IconButton {
                        id: activityMenuButton
                        visible: backend.activityOnly
                        glyph: "chevron-down"
                        tip: qsTr("Activity options")
                        onClicked: activityMenu.popup(activityMenuButton, 0, -activityMenu.implicitHeight)
                        Menu {
                            id: activityMenu
                            MenuItem {
                                text: qsTr("Group by Priority")
                                checkable: true
                                checked: !backend.activityBySession
                                // Clicking toggles checked itself; the binding is the truth.
                                onTriggered: { backend.activityBySession = false; checked = Qt.binding(() => !backend.activityBySession) }
                            }
                            MenuItem {
                                text: qsTr("Group by Session")
                                checkable: true
                                checked: backend.activityBySession
                                onTriggered: { backend.activityBySession = true; checked = Qt.binding(() => backend.activityBySession) }
                            }
                            MenuSeparator {}
                            MenuItem {
                                text: qsTr("Idle Processes")
                                checkable: true
                                checked: backend.activityIdle
                                onTriggered: { backend.activityIdle = checked; checked = Qt.binding(() => backend.activityIdle) }
                            }
                        }
                    }
                    IconButton {
                        glyph: "eye"
                        checked: backend.activityOnly
                        tip: (backend.activityOnly ? qsTr("Show every tab") : qsTr("Show activity only")) + "  (Ctrl+Shift+.)"
                        onClicked: backend.activityOnly = !backend.activityOnly
                    }
                }
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0

            // The session's tabs as pills in a track, then + for a new one, as
            // Rex lays them out. As in Rex, it shows only while the sidebar,
            // which lists the same tabs, is hidden.
            Item {
                id: topBar
                Layout.fillWidth: true
                implicitHeight: window.topRow
                visible: backend.currentSession.length > 0 && !sidebar.open

                RowLayout {
                    anchors.fill: parent
                    // The track's left edge lines up with the panes' cards.
                    anchors.leftMargin: window.gutter
                    anchors.rightMargin: window.gutter
                    spacing: window.gutter

                    // Brings the sidebar back, where its hide button was.
                    IconButton {
                        Layout.leftMargin: 24 // clear of the tab that brings the list back
                        glyph: "sidebar"
                        tip: qsTr("Show sidebar") + "  (Ctrl+Shift+B)"
                        onClicked: sidebar.open = true
                    }
                    IconButton {
                        glyph: "grid"
                        checked: backend.overview
                        tip: qsTr("Overview of pinned tabs and sessions") + "  (Ctrl+Shift+G)"
                        onClicked: backend.overview = !backend.overview
                    }

                    // With the list hidden: the session on screen and its machine,
                    // a button that switches sessions, as in Rex.
                    Row {
                        id: sessionButton
                        visible: !sidebar.open
                        spacing: 8
                        HoverHandler { id: sessionHover; cursorShape: Qt.PointingHandCursor }
                        TapHandler { onTapped: sessionMenu.show() }
                        ToolTip.text: qsTr("Change Session") + "  (Ctrl+Shift+K)"
                        ToolTip.visible: sessionHover.hovered && !sessionMenu.opened
                        ToolTip.delay: 600
                        Image {
                            anchors.verticalCenter: parent.verticalCenter
                            source: "qrc:/icons/ui/session.svg"
                            width: 16; height: 16
                            sourceSize: Qt.size(32, 32)
                        }
                        Column {
                            anchors.verticalCenter: parent.verticalCenter
                            Label { text: window.sessionRow?.label ?? ""; font.pixelSize: 13; font.weight: Font.DemiBold }
                            Label { text: window.sessionRow?.host_label ?? ""; font.pixelSize: 11; opacity: 0.55 }
                        }
                        Image {
                            anchors.verticalCenter: parent.verticalCenter
                            source: "qrc:/icons/ui/chevron-down.svg"
                            width: 12; height: 12
                            sourceSize: Qt.size(24, 24)
                            opacity: sessionHover.hovered ? 1 : 0.6
                        }
                    }

                    Rectangle {
                        id: track
                        // As wide as its tabs, and narrower only when the window is;
                        // the spare room goes to the spacer after +.
                        Layout.fillWidth: true
                        Layout.minimumWidth: 120
                        Layout.preferredWidth: tabRow.implicitWidth + 8
                        Layout.maximumWidth: tabRow.implicitWidth + 8
                        Layout.preferredHeight: 36
                        radius: height / 2
                        // Lit while a pane dragged over it would become a tab.
                        color: paneArea.toTabBar ? Qt.rgba(Material.accent.r, Material.accent.g, Material.accent.b, 0.22)
                             : Qt.rgba(window.fg.r, window.fg.g, window.fg.b, window.lightTheme ? 0.06 : 0.05)
                        border.color: paneArea.toTabBar ? Material.accent : Qt.rgba(window.fg.r, window.fg.g, window.fg.b, 0.06)
                        border.width: paneArea.toTabBar ? 2 : 1

                        Flickable {
                            anchors.fill: parent
                            anchors.margins: 4
                            contentWidth: tabRow.implicitWidth
                            interactive: contentWidth > width
                            boundsBehavior: Flickable.StopAtBounds
                            clip: true
                            Row {
                                id: tabRow
                                height: parent.height
                                spacing: 2
                                Repeater {
                                    model: backend.windows
                                    delegate: Rectangle {
                                        id: pill
                                        required property var modelData
                                        readonly property bool active: modelData.window_id === backend.activeWindow
                                        readonly property string status: modelData.status ?? ""
                                        readonly property bool hasIcon: (modelData.icon ?? "").length > 0
                                        height: tabRow.height
                                        width: Math.min(230, pillRow.implicitWidth + 22)
                                        radius: height / 2
                                        color: active ? (window.lightTheme ? theme.background : Qt.tint(theme.background, Qt.rgba(window.fg.r, window.fg.g, window.fg.b, 0.12)))
                                             : pillHover.hovered ? Qt.rgba(window.fg.r, window.fg.g, window.fg.b, 0.06) : "transparent"
                                        border.color: active ? window.hairline : "transparent"
                                        Behavior on color { ColorAnimation { duration: 90 } }

                                        RowLayout {
                                            id: pillRow
                                            anchors.verticalCenter: parent.verticalCenter
                                            x: 11
                                            width: parent.width - 16
                                            spacing: 7
                                            // The tab's agent, badged with its most urgent
                                            // status; a plain dot when it has no agent.
                                            Item {
                                                visible: pill.hasIcon || (pill.status.length > 0 && pill.status !== "idle")
                                                Layout.preferredWidth: pill.hasIcon ? 16 : 8
                                                Layout.preferredHeight: 16
                                                Image {
                                                    visible: pill.hasIcon
                                                    anchors.centerIn: parent
                                                    source: pill.modelData.icon ?? ""
                                                    width: 15; height: 15
                                                    sourceSize: Qt.size(30, 30)
                                                }
                                                Rectangle {
                                                    id: badge
                                                    visible: pill.status.length > 0 && pill.status !== "idle"
                                                    width: pill.status === "blocked" ? 8 : 7
                                                    height: width
                                                    radius: width / 2
                                                    x: pill.hasIcon ? parent.width - width + 2 : (parent.width - width) / 2
                                                    y: pill.hasIcon ? -2 : (parent.height - height) / 2
                                                    color: pill.status === "blocked" ? theme.red : pill.status === "done" ? theme.green : Material.accent
                                                    border.width: pill.hasIcon ? 1.5 : 0
                                                    border.color: pill.color.a > 0 ? pill.color : window.chrome
                                                }
                                            }
                                            Text {
                                                Layout.fillWidth: true
                                                textFormat: Text.StyledText
                                                text: window.titleMarkup(pill.modelData.name ?? pill.modelData.label, pill.modelData.detail)
                                                elide: Text.ElideRight
                                                font.pixelSize: 13
                                                color: theme.foreground
                                                opacity: pill.active ? 1 : 0.62
                                            }
                                            // Close: on the tab in front and the one under the pointer.
                                            Rectangle {
                                                Layout.preferredWidth: 18
                                                Layout.preferredHeight: 18
                                                radius: 9
                                                opacity: pill.active || pillHover.hovered ? 1 : 0
                                                color: closeHover.hovered ? Qt.rgba(window.fg.r, window.fg.g, window.fg.b, 0.12) : "transparent"
                                                Image {
                                                    anchors.centerIn: parent
                                                    source: "qrc:/icons/ui/close.svg"
                                                    width: 12; height: 12
                                                    sourceSize: Qt.size(24, 24)
                                                    opacity: closeHover.hovered ? 1 : 0.7
                                                }
                                                HoverHandler { id: closeHover; enabled: parent.opacity > 0 }
                                                TapHandler {
                                                    enabled: parent.opacity > 0
                                                    onTapped: backend.closeTab(backend.currentSession, pill.modelData.window_id)
                                                }
                                                ToolTip.text: qsTr("Close Tab")
                                                ToolTip.visible: closeHover.hovered
                                                ToolTip.delay: 600
                                            }
                                        }
                                        HoverHandler { id: pillHover }
                                        TapHandler {
                                            onTapped: if (!closeHover.hovered) backend.selectWindow(pill.modelData.window_id)
                                        }
                                        // Drag another tab onto a pane to split it in there.
                                        // The tab on screen is the panes, so it stays put.
                                        opacity: pillDrag.active ? 0.5 : 1
                                        DragHandler {
                                            id: pillDrag
                                            enabled: !pill.active && !backend.overview
                                            target: null
                                            onCentroidChanged: if (active)
                                                paneArea.trackDrop(pill.modelData.window_id, pill.mapToItem(paneArea, centroid.position), true)
                                            onActiveChanged: if (!active) paneArea.finishDrop()
                                        }
                                        TapHandler {
                                            acceptedButtons: Qt.MiddleButton
                                            onTapped: backend.closeTab(backend.currentSession, pill.modelData.window_id)
                                        }
                                        TapHandler {
                                            id: pillRightTap
                                            acceptedButtons: Qt.RightButton
                                            onTapped: {
                                                listMenu.sessionId = backend.currentSession
                                                listMenu.windowId = pill.modelData.window_id
                                                listMenu.label = pill.modelData.label ?? ""
                                                listMenu.popup(pill, pillRightTap.point.position.x, pillRightTap.point.position.y)
                                            }
                                        }
                                        ToolTip.text: modelData.label
                                        ToolTip.visible: pillHover.hovered && pillRow.implicitWidth + 22 > 230
                                        ToolTip.delay: 600
                                    }
                                }
                            }
                        }
                    }

                    // A new tab, round like the pills.
                    Rectangle {
                        Layout.preferredWidth: 32
                        Layout.preferredHeight: 32
                        radius: 16
                        color: plusHover.hovered ? Qt.rgba(window.fg.r, window.fg.g, window.fg.b, 0.08) : "transparent"
                        Label {
                            anchors.centerIn: parent
                            anchors.verticalCenterOffset: -1
                            text: "+"
                            font.pixelSize: 20
                            opacity: plusHover.hovered ? 1 : 0.7
                        }
                        HoverHandler { id: plusHover; cursorShape: Qt.PointingHandCursor }
                        TapHandler { onTapped: backend.newTab(backend.currentSession) }
                        ToolTip.text: qsTr("New Tab") + "  (Ctrl+Shift+T)"
                        ToolTip.visible: plusHover.hovered
                        ToolTip.delay: 400
                    }
                    Item { Layout.fillWidth: true }
                }
            }

            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                Rectangle {
                    anchors.fill: parent
                    color: window.chrome // panes are cards on it; the gaps show it
                }

                // Zooming: the pane is already at its new size underneath (one
                // resize, so the program redraws once); a live picture of it
                // grows from its old slot, or shrinks back into it, on top.
                Item {
                    id: zoomer
                    anchors.fill: paneArea
                    z: 10
                    visible: false
                    property bool zoomingIn

                    Rectangle {
                        anchors.fill: parent
                        visible: zoomer.zoomingIn // the other panes go at once
                        color: theme.background
                    }
                    ShaderEffectSource {
                        id: zoomPicture
                        sourceItem: paneArea
                        smooth: true
                    }
                    ParallelAnimation {
                        id: zoomAnimation
                        property rect from
                        property rect to
                        onFinished: zoomer.visible = false
                        NumberAnimation { target: zoomPicture; property: "x"; from: zoomAnimation.from.x; to: zoomAnimation.to.x; duration: 150; easing.type: Easing.OutCubic }
                        NumberAnimation { target: zoomPicture; property: "y"; from: zoomAnimation.from.y; to: zoomAnimation.to.y; duration: 150; easing.type: Easing.OutCubic }
                        NumberAnimation { target: zoomPicture; property: "width"; from: zoomAnimation.from.width; to: zoomAnimation.to.width; duration: 150; easing.type: Easing.OutCubic }
                        NumberAnimation { target: zoomPicture; property: "height"; from: zoomAnimation.from.height; to: zoomAnimation.to.height; duration: 150; easing.type: Easing.OutCubic }
                    }
                    Connections {
                        target: backend
                        function onPaneZoomed(blockId, from, to, zoomingIn) {
                            zoomAnimation.stop()
                            zoomer.zoomingIn = zoomingIn
                            zoomPicture.sourceRect = to
                            zoomAnimation.from = from
                            zoomAnimation.to = to
                            zoomer.visible = true
                            zoomAnimation.start()
                        }
                    }
                }

                Item {
                    id: paneArea
                    objectName: "paneArea"
                    visible: !backend.overview
                    anchors.fill: parent
                    anchors.margins: window.gutter
                    anchors.topMargin: topBar.visible ? 0 : window.gutter

                    // Dragging a pane by its handle, or a tab by its pill: the
                    // pane under the pointer and the part of it the drag would
                    // go to. A pane dropped on the tab bar, or on the sidebar
                    // while it shows instead, becomes a tab.
                    property string dragFrom: ""
                    property bool dragIsTab: false
                    property bool toTabBar: false

                    function trackDrop(from, p, isTab) {
                        dragFrom = from
                        dragIsTab = isTab ?? false
                        dropMarker.over(backend.paneSlots, from, p, dragIsTab)
                    }
                    function finishDrop() {
                        if (toTabBar)
                            backend.paneToTab(dragFrom)
                        else if (dropMarker.target.length > 0 && dragIsTab)
                            backend.dropTab(dragFrom, dropMarker.target, dropMarker.zone)
                        else if (dropMarker.target.length > 0)
                            backend.dropPane(dragFrom, dropMarker.target, dropMarker.zone)
                        dragFrom = ""
                        dropMarker.target = ""
                        toTabBar = false
                    }

                    // A pane orex has no way to draw, such as a kind newer than
                    // it: a card in its place that says so.
                    Repeater {
                        model: backend.paneSlots.filter(s => (s.placeholder ?? "").length > 0)
                        delegate: Rectangle {
                            required property var modelData
                            readonly property color fg: Qt.color(theme.foreground)
                            x: modelData.x
                            y: modelData.y
                            width: modelData.width
                            height: modelData.height
                            z: modelData.z
                            radius: 10
                            color: Qt.rgba(fg.r, fg.g, fg.b, 0.03)
                            border.color: modelData.focused ? Material.accent : Qt.rgba(fg.r, fg.g, fg.b, 0.12)
                            Label {
                                anchors.centerIn: parent
                                width: parent.width - 32
                                horizontalAlignment: Text.AlignHCenter
                                wrapMode: Text.Wrap
                                text: parent.modelData.placeholder
                                color: theme.foreground
                                opacity: 0.6
                            }
                        }
                    }

                    // Each pane's title bar: its agent's icon and the title the
                    // program set, such as Claude Code's summary of the task. With
                    // more than one pane the whole bar is the handle you move the
                    // pane by: it lights up under the pointer, and the dots in the
                    // middle say it can be dragged.
                    Repeater {
                        model: backend.paneSlots
                        delegate: Item {
                            id: bar
                            required property var modelData
                            readonly property bool draggable: backend.paneSlots.length > 1
                            readonly property bool lit: draggable && (barHover.hovered || barDrag.active)
                            readonly property color fg: Qt.color(theme.foreground)
                            readonly property color accent: Material.accent
                            // Inside the border at its widest, the 2px of a pane
                            // showing its program's status, so it never covers it.
                            // Inside the card's 1px border; kHeader (32) less the border.
                            x: modelData.x + 1
                            y: modelData.y + 1
                            width: modelData.width - 2
                            height: 31
                            // The pane's actions, as Rex puts them on its pane headers:
                            // on the focused pane, or the one under the pointer.
                            readonly property bool showActions: (barHover.hovered || (modelData.focused ?? false)) && width > 300
                            // Above the dividers, so a press on the bar moves the
                            // pane rather than the border next to it.
                            z: modelData.z + 0.9

                            // Plain on the card; tinted while it's a handle under the
                            // pointer, rounded at the top to follow the card.
                            Item {
                                anchors.fill: parent
                                clip: true
                                Rectangle {
                                    width: parent.width
                                    height: parent.height + 10
                                    radius: 9
                                    color: barDrag.active ? Qt.rgba(bar.accent.r, bar.accent.g, bar.accent.b, 0.3)
                                         : bar.lit ? Qt.rgba(bar.fg.r, bar.fg.g, bar.fg.b, 0.06) : "transparent"
                                    Behavior on color { ColorAnimation { duration: 90 } }
                                }
                            }
                            // Progress a program reports with OSC 9;4, along the
                            // bottom of the bar.
                            Rectangle {
                                id: progressBar
                                readonly property var report: bar.modelData.progress ?? ({})
                                readonly property string state: report.state ?? ""
                                visible: state.length > 0
                                anchors.bottom: parent.bottom
                                height: 2
                                width: state === "indeterminate" ? parent.width / 4
                                     : parent.width * Math.min(100, report.progress ?? 0) / 100
                                color: state === "error" ? theme.red : Material.accent
                                opacity: state === "pause" ? 0.4 : 1
                                SequentialAnimation on x {
                                    running: progressBar.visible && progressBar.state === "indeterminate"
                                    loops: Animation.Infinite
                                    NumberAnimation { from: 0; to: bar.width * 3 / 4; duration: 900; easing.type: Easing.InOutSine }
                                    NumberAnimation { from: bar.width * 3 / 4; to: 0; duration: 900; easing.type: Easing.InOutSine }
                                    onRunningChanged: if (!running) progressBar.x = 0
                                }
                            }
                            Image {
                                id: headerIcon
                                visible: (bar.modelData.icon ?? "").length > 0
                                source: bar.modelData.icon ?? ""
                                x: 8 // the terminal's first column: border 1 + padding 8
                                anchors.verticalCenter: parent.verticalCenter
                                width: 14
                                height: 14
                                sourceSize: Qt.size(28, 28)
                            }
                            Label {
                                anchors.verticalCenter: parent.verticalCenter
                                x: headerIcon.visible ? 28 : 8
                                // Stops short of the grip in the middle, the uploads, and the actions.
                                width: Math.min(bar.draggable ? parent.width / 2 - x - 16 : parent.width - x - 8,
                                                uploadsButton.visible ? uploadsButton.x - x - 8
                                                : bar.showActions ? actions.x - x - 8 : parent.width)
                                elide: Text.ElideRight
                                textFormat: Text.StyledText
                                // A pane that runs on another machine than its
                                // session's server starts with that machine's name.
                                text: (bar.modelData.rang ? "🔔 " : "")
                                      + ((bar.modelData.host ?? "").length > 0
                                         ? "<font color=\"" + bar.accent + "\">" + window.esc(bar.modelData.host) + "</font> " : "")
                                      + window.titleMarkup("<b>" + window.esc(bar.modelData.name || bar.modelData.title || "") + "</b>", bar.modelData.detail, true)
                                font.pixelSize: 13
                                color: theme.foreground
                                opacity: (bar.modelData.focused ?? false) ? 0.95 : 0.6
                            }
                            // The grip, part of the bar.
                            DragGrip {
                                visible: bar.draggable && bar.lit
                                anchors.centerIn: parent
                            }

                            // Files on their way to the pane's machine, as Rex's
                            // uploads button shows them: how far along, and a
                            // menu to cancel each.
                            Rectangle {
                                id: uploadsButton
                                readonly property var list: bar.modelData.uploads ?? []
                                // Bytes, not a share: a folder's size isn't known up front.
                                readonly property real sent: list.reduce((n, u) => n + u.sent, 0)
                                visible: list.length > 0
                                anchors.right: bar.showActions ? actions.left : parent.right
                                anchors.rightMargin: 6
                                anchors.verticalCenter: parent.verticalCenter
                                width: uploadsLabel.implicitWidth + 16
                                height: 20
                                radius: 10
                                color: Qt.rgba(bar.accent.r, bar.accent.g, bar.accent.b, uploadsHover.hovered ? 0.3 : 0.18)
                                Label {
                                    id: uploadsLabel
                                    anchors.centerIn: parent
                                    font.pixelSize: 11
                                    color: theme.foreground
                                    text: "↑ " + (uploadsButton.list.length > 1 ? uploadsButton.list.length + " · " : "")
                                          + Qt.locale().formattedDataSize(uploadsButton.sent)
                                }
                                HoverHandler { id: uploadsHover; cursorShape: Qt.PointingHandCursor }
                                TapHandler {
                                    onTapped: {
                                        // Not on the button itself: every slot change
                                        // rebuilds the title bars, which would take the
                                        // menu with them.
                                        const p = uploadsButton.mapToItem(paneArea, 0, uploadsButton.height + 4)
                                        uploadsMenu.blockId = bar.modelData.block_id
                                        uploadsMenu.popup(paneArea, p.x, p.y)
                                    }
                                }
                                ToolTip.text: qsTr("Uploads")
                                ToolTip.visible: uploadsHover.hovered
                                ToolTip.delay: 500
                            }

                            Row {
                                id: actions
                                visible: bar.showActions
                                anchors.right: parent.right
                                anchors.rightMargin: 4
                                anchors.verticalCenter: parent.verticalCenter
                                spacing: 2
                                Repeater {
                                    model: [
                                        { icon: "split-right", action: "pane.split.right", tip: qsTr("Split Right") },
                                        { icon: "split-down", action: "pane.split.down", tip: qsTr("Split Down") },
                                        { icon: "float", action: "pane.float", tip: qsTr("Float or Dock") },
                                        { icon: "zoom", action: "pane.zoom", tip: qsTr("Zoom") },
                                        { icon: "close", action: "pane.close", tip: qsTr("Close Pane") }
                                    ]
                                    delegate: Rectangle {
                                        required property var modelData
                                        width: 24
                                        height: 22
                                        radius: 6
                                        color: actionHover.hovered ? Qt.rgba(bar.fg.r, bar.fg.g, bar.fg.b, 0.1) : "transparent"
                                        Image {
                                            anchors.centerIn: parent
                                            source: "qrc:/icons/ui/" + parent.modelData.icon + ".svg"
                                            width: 15; height: 15
                                            sourceSize: Qt.size(30, 30)
                                            opacity: actionHover.hovered ? 1 : 0.65
                                        }
                                        HoverHandler { id: actionHover; cursorShape: Qt.PointingHandCursor }
                                        TapHandler { onTapped: backend.performOnPane(bar.modelData.block_id, parent.modelData.action) }
                                        ToolTip.text: modelData.tip
                                        ToolTip.visible: actionHover.hovered
                                        ToolTip.delay: 500
                                    }
                                }
                            }

                            HoverHandler {
                                id: barHover
                                cursorShape: !bar.draggable ? Qt.ArrowCursor : barDrag.active ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                            }
                            TapHandler {
                                onTapped: backend.focusPane(backend.currentSession, bar.modelData.block_id)
                            }
                            DragHandler {
                                id: barDrag
                                enabled: bar.draggable
                                target: null
                                onCentroidChanged: if (active) {
                                    const p = bar.mapToItem(paneArea, centroid.position)
                                    paneArea.toTabBar = (topBar.visible && topBar.contains(bar.mapToItem(topBar, centroid.position)))
                                        || (sidebar.open && sessionList.contains(bar.mapToItem(sessionList, centroid.position)))
                                    paneArea.trackDrop(bar.modelData.block_id, p)
                                    dragGhost.follow(p)
                                }
                                onActiveChanged: {
                                    const pane = backend.paneItem(bar.modelData.block_id)
                                    if (pane) pane.opacity = active ? 0.4 : 1
                                    if (active)
                                        dragGhost.begin(pane, bar.mapToItem(paneArea, centroid.position))
                                    else {
                                        dragGhost.end()
                                        paneArea.finishDrop()
                                    }
                                }
                            }
                        }
                    }

                    // The borders between split panes: drag one to give either
                    // side more room. A line shows where it will go, and the
                    // server hears about it once, on release.
                    Repeater {
                        model: backend.dividers
                        delegate: SplitDivider {
                            area: paneArea
                            onMoved: ratio => backend.resizeSplit(modelData.before, modelData.after, vertical, ratio)
                        }
                    }

                    // A file path under the pointer: its name, and for an image, a
                    // look at it. A plain item, not a popup, so it never takes the
                    // pointer from the terminal under it.
                    Rectangle {
                        id: pathPeek
                        property string name
                        property string image
                        property bool shift // the program takes a plain click
                        visible: false
                        z: 50
                        width: peekColumn.width + 16
                        height: peekColumn.height + 16
                        radius: 8
                        color: theme.surface
                        border.color: Qt.lighter(theme.surface, 1.5)
                        Column {
                            id: peekColumn
                            x: 8
                            y: 8
                            spacing: 6
                            Image {
                                visible: pathPeek.image !== ""
                                source: pathPeek.image
                                asynchronous: true
                                cache: false
                                fillMode: Image.PreserveAspectFit
                                sourceSize.width: 360
                                sourceSize.height: 240
                            }
                            Label {
                                text: (pathPeek.shift ? qsTr("%1 · Shift+click to open") : qsTr("%1 · click to open")).arg(pathPeek.name)
                                color: theme.foreground
                                font.pixelSize: 12
                            }
                        }
                        Connections {
                            target: backend
                            function onPathPreview(name, image, shift, x, y) {
                                pathPeek.name = name
                                pathPeek.shift = shift
                                pathPeek.image = image
                                pathPeek.x = Math.max(4, Math.min(x + 12, paneArea.width - 384))
                                // Below the pointer, or above it near the bottom.
                                pathPeek.y = y + 280 < paneArea.height ? y + 18 : Math.max(4, y - 280)
                                pathPeek.visible = true
                            }
                            function onPathPreviewHidden() { pathPeek.visible = false }
                        }
                    }

                    // A pane's right-click menu. Its actions go to the pane it was
                    // opened on, not to whichever pane had focus.
                    Menu {
                        id: paneMenu
                        property string blockId
                        property bool hasSelection
                        property bool floating
                        property bool zoomed
                        property bool muted
                        // Splits and tabs on the other machines the session's server knows.
                        property var elsewhere: []
                        property bool browser
                        z: 6000
                        background: Rectangle {
                            implicitWidth: 240  // room for "New Tab on This machine"
                            color: Qt.lighter(theme.background, 1.6)
                            border.color: theme.surface
                            radius: Math.min(6, theme.radius)
                        }
                        Connections {
                            target: backend
                            function onPaneMenuRequested(blockId, x, y, hasSelection, floating, zoomed) {
                                paneMenu.blockId = blockId
                                paneMenu.hasSelection = hasSelection
                                paneMenu.floating = floating
                                paneMenu.zoomed = zoomed
                                paneMenu.muted = backend.isPaneMuted(blockId)
                                paneMenu.browser = backend.hasFileBrowser()
                                const hosts = backend.paneHosts(blockId)
                                paneMenu.elsewhere = hosts.map(h => ({text: qsTr("Split Right on %1").arg(h.label), action: "pane.split.right", host: h.id}))
                                    .concat(hosts.map(h => ({text: qsTr("New Tab on %1").arg(h.label), action: "tab.new", host: h.id})))
                                paneMenu.popup(paneArea, x, y)
                            }
                        }
                        function run(id) { backend.performOnPane(blockId, id) }
                        MenuItem { text: qsTr("Copy"); visible: paneMenu.hasSelection; height: visible ? implicitHeight : 0; onTriggered: paneMenu.run("pane.copy") }
                        MenuItem { text: qsTr("Paste"); onTriggered: paneMenu.run("pane.paste") }
                        MenuSeparator {}
                        MenuItem { text: qsTr("Split Right"); onTriggered: paneMenu.run("pane.split.right") }
                        MenuItem { text: qsTr("Split Left"); onTriggered: paneMenu.run("pane.split.left") }
                        MenuItem { text: qsTr("Split Down"); onTriggered: paneMenu.run("pane.split.down") }
                        MenuItem { text: qsTr("Split Up"); onTriggered: paneMenu.run("pane.split.up") }
                        MenuItem {
                            text: qsTr("Open File Browser")
                            visible: paneMenu.browser
                            height: visible ? implicitHeight : 0
                            onTriggered: paneMenu.run("pane.file_browser")
                        }
                        Instantiator {
                            model: paneMenu.elsewhere
                            delegate: MenuItem {
                                required property var modelData
                                text: modelData.text
                                onTriggered: backend.openOnHost(paneMenu.blockId, modelData.action, modelData.host)
                            }
                            // Right after Open File Browser, the eighth item.
                            onObjectAdded: (index, object) => paneMenu.insertItem(8 + index, object)
                            onObjectRemoved: (index, object) => paneMenu.removeItem(object)
                        }
                        MenuSeparator {}
                        MenuItem { text: paneMenu.floating ? qsTr("Dock") : qsTr("Float"); onTriggered: paneMenu.run("pane.float") }
                        MenuItem { text: paneMenu.zoomed ? qsTr("Unzoom") : qsTr("Zoom"); onTriggered: paneMenu.run("pane.zoom") }
                        MenuSeparator {}
                        MenuItem {
                            text: paneMenu.muted ? qsTr("Unmute Notifications") : qsTr("Mute Notifications")
                            onTriggered: backend.togglePaneMute(paneMenu.blockId)
                        }
                        MenuSeparator {}
                        MenuItem { text: qsTr("Close Pane"); onTriggered: paneMenu.run("pane.close") }
                    }

                    // A pane's uploads, each with how far along it is; pick one
                    // to cancel it.
                    Menu {
                        id: uploadsMenu
                        property string blockId
                        readonly property var list: (backend.paneSlots.find(s => s.block_id === blockId) ?? {}).uploads ?? []
                        z: 6000
                        margins: 8  // pushed back inside the window at the right edge
                        onListChanged: if (list.length === 0) close()
                        background: Rectangle {
                            implicitWidth: 300
                            color: Qt.lighter(theme.background, 1.6)
                            border.color: theme.surface
                            radius: Math.min(6, theme.radius)
                        }
                        Instantiator {
                            model: uploadsMenu.list
                            delegate: MenuItem {
                                required property var modelData
                                text: qsTr("Cancel %1 (%2 sent)").arg(modelData.name)
                                      .arg(Qt.locale().formattedDataSize(modelData.sent))
                                onTriggered: backend.cancelUpload(uploadsMenu.blockId, modelData.id)
                            }
                            onObjectAdded: (index, object) => uploadsMenu.insertItem(index, object)
                            onObjectRemoved: (index, object) => uploadsMenu.removeItem(object)
                        }
                    }

                    DragGhost { id: dragGhost }

                    DropMarker { id: dropMarker }

                    // Frames of floating layers. They share this parent with
                    // the terminals, so their z interleaves with the panes'.
                    Repeater {
                        model: backend.frames
                        delegate: Rectangle {
                            id: frame
                            required property var modelData
                            x: modelData.x
                            y: modelData.y
                            width: modelData.width
                            height: modelData.height
                            z: modelData.z
                            color: theme.background
                            border.width: 1
                            // The panes inside draw their own borders, and the
                            // focused one shows the accent, so the frame stays quiet.
                            border.color: window.hairline
                            radius: 12
                            // The terminals aren't children of the frame, so
                            // carry them along while it's dragged.
                            onXChanged: if (drag.active) backend.dragLayer(modelData.layer_id, x, y)
                            onYChanged: if (drag.active) backend.dragLayer(modelData.layer_id, x, y)

                            Item {
                                width: parent.width
                                height: 30

                                Label {
                                    anchors.verticalCenter: parent.verticalCenter
                                    x: 8
                                    width: parent.width - 70
                                    elide: Text.ElideRight
                                    text: frame.modelData.title
                                    font.pixelSize: 12
                                    opacity: 0.8
                                }
                                Row {
                                    anchors.right: parent.right
                                    anchors.rightMargin: 4
                                    anchors.verticalCenter: parent.verticalCenter
                                    spacing: 2
                                    ToolButton {
                                        implicitWidth: 22; implicitHeight: 20
                                        text: "–"
                                        ToolTip.text: qsTr("Minimize")
                                        ToolTip.visible: hovered
                                        onClicked: backend.setLayerMinimized(frame.modelData.layer_id, true)
                                    }
                                    ToolButton {
                                        implicitWidth: 22; implicitHeight: 20
                                        text: "⊟"
                                        ToolTip.text: qsTr("Dock into the layout")
                                        ToolTip.visible: hovered
                                        onClicked: backend.dockLayer(frame.modelData.layer_id)
                                    }
                                }
                                // Drag by the title bar; the server gets the new
                                // place once, on release.
                                DragHandler {
                                    id: drag
                                    target: frame
                                    // Rex keeps floating layers inside the window,
                                    // so the drag stops at the edges too.
                                    xAxis.minimum: 0
                                    xAxis.maximum: paneArea.width - frame.width
                                    yAxis.minimum: 0
                                    yAxis.maximum: paneArea.height - frame.height
                                    onActiveChanged: if (!active) backend.moveLayer(frame.modelData.layer_id, frame.x, frame.y)
                                }
                                TapHandler { onTapped: backend.raiseLayer(frame.modelData.layer_id) }
                            }
                        }
                    }
                }

                // The overview: every pinned tab and session, from any host, on a card
                // with one of its panes, live, to type in. Cards move and
                // resize as the panes of a tab do.
                FocusScope {
                    id: overview
                    anchors.fill: paneArea
                    visible: backend.overview
                    // The pin whose card is being typed in, or that the arrow keys are on.
                    property string current: ""
                    // On no card at first, so that Esc closes a quick look
                    // rather than interrupt an agent.
                    onVisibleChanged: if (visible) leaveCards()
                    function leaveCards() { current = ""; idle.forceActiveFocus() }
                    function card(pin) {
                        for (let i = 0; i < cards.count; ++i)
                            if (cards.itemAt(i)?.pin === pin) return cards.itemAt(i)
                        return null
                    }
                    function step(direction) {
                        if (backend.cardSlots.length > 0)
                            current = (current.length > 0 ? backend.cardNeighbor(current, direction) : backend.cardSlots[0].block_id) || current
                    }
                    // The pane keys, on cards. Returns whether it was one.
                    function run(id) {
                        const places = backend.cardSlots, n = places.length
                        const at = places.findIndex(s => s.block_id === current)
                        if (n === 0) return false
                        if (id === "pane.zoom" && at >= 0) card(current)?.open()
                        else if (id.startsWith("pane.focus.")) { step(id.split(".")[2]); card(current)?.type() }
                        else if (id === "pane.focus_next") { current = places[(at + 1) % n].block_id; card(current)?.type() }
                        else if (id === "pane.focus_previous") { current = places[(at > 0 ? at : n) - 1].block_id; card(current)?.type() }
                        else if (id.startsWith("pane.move.") || id.startsWith("pane.resize.")) backend.arrangeCard(current, id)
                        else return false
                        return true
                    }
                    Item { id: idle; focus: true }
                    Keys.onLeftPressed: step("left")
                    Keys.onRightPressed: step("right")
                    Keys.onUpPressed: step("up")
                    Keys.onDownPressed: step("down")
                    Keys.onReturnPressed: card(current)?.type()
                    Keys.onEnterPressed: card(current)?.type()
                    Keys.onEscapePressed: backend.overview = false

                    // The pins, kept in step rather than replaced, so pinning
                    // another leaves the cards there as they are.
                    ListModel { id: pins }
                    function sync() {
                        for (let i = pins.count - 1; i >= 0; --i)
                            if (!backend.pinned.includes(pins.get(i).pin)) pins.remove(i)
                        for (let i = pins.count; i < backend.pinned.length; ++i)
                            pins.append({ pin: backend.pinned[i] })
                        if (visible && !backend.pinned.includes(current)) leaveCards()
                    }
                    Component.onCompleted: sync()
                    Connections { target: backend; function onPinnedChanged() { overview.sync() } }

                    DropMarker { id: cardMarker }
                    DragGhost { id: cardGhost }
                    Repeater {
                        model: backend.cardDividers
                        delegate: SplitDivider {
                            area: overview
                            onMoved: ratio => backend.resizeCards(modelData.before, modelData.after, ratio)
                        }
                    }

                    Repeater {
                        id: cards
                        model: pins
                        delegate: Rectangle {
                            id: card
                            required property string pin
                            readonly property var info: backend.overviewCards[pin] ?? ({})
                            readonly property var place: backend.cardSlots.find(s => s.block_id === pin)
                            readonly property var panes: info.panes ?? []
                            // The pane picked on this card, while it's there;
                            // else the one the session has in front.
                            property string picked: ""
                            readonly property string session: info.session_id ?? ""
                            readonly property string shown: panes.some(p => p.block_id === picked) ? picked : info.front ?? ""
                            readonly property var pane: panes.find(p => p.block_id === shown)
                            readonly property string msg: pane?.msg ?? ""
                            property bool ready: false

                            function colorOf(status) {
                                return status === "blocked" || status === "error" ? theme.red
                                     : status === "done" ? theme.green : Material.accent
                            }
                            function reports(status) { return (status ?? "").length > 0 && status !== "idle" }
                            function open() { if (shown.length > 0) backend.focusPane(session, shown) }
                            function type() { (shown.length > 0 ? picture : idle).forceActiveFocus() }
                            function watch() { if (ready) backend.watchPane(picture, session, shown) }
                            onShownChanged: watch()
                            onSessionChanged: watch()  // a tab can move to another session
                            Component.onCompleted: { ready = true; watch() }

                            x: place?.x ?? 0
                            y: place?.y ?? 0
                            width: place?.width ?? 0
                            height: place?.height ?? 0
                            radius: 10
                            color: theme.background
                            border.width: reports(info.status) || overview.current === pin ? 2 : 1
                            border.color: overview.current === pin ? theme.foreground
                                        : reports(info.status) ? colorOf(info.status)
                                        : cardHover.hovered ? Qt.rgba(window.fg.r, window.fg.g, window.fg.b, 0.35) : window.hairline

                            HoverHandler { id: cardHover }
                            TapHandler { onTapped: { overview.current = card.pin; card.type() } }

                            // The title bar is the handle to move the card by.
                            Item {
                                id: cardBar
                                readonly property bool draggable: backend.cardSlots.length > 1
                                readonly property bool lit: draggable && (cardBarHover.hovered || cardDrag.active)
                                x: 2
                                y: 2
                                width: parent.width - 4
                                height: 32
                                clip: true
                                Rectangle {
                                    width: parent.width
                                    height: parent.height + 10
                                    radius: 8
                                    color: cardDrag.active ? Qt.rgba(Material.accent.r, Material.accent.g, Material.accent.b, 0.3)
                                         : cardBar.lit ? Qt.rgba(window.fg.r, window.fg.g, window.fg.b, 0.06) : "transparent"
                                    Behavior on color { ColorAnimation { duration: 90 } }
                                }
                                HoverHandler {
                                    id: cardBarHover
                                    cursorShape: !cardBar.draggable ? Qt.ArrowCursor : cardDrag.active ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                                }
                                DragHandler {
                                    id: cardDrag
                                    enabled: cardBar.draggable
                                    target: null
                                    onCentroidChanged: if (active) {
                                        const p = cardBar.mapToItem(overview, centroid.position)
                                        cardMarker.over(backend.cardSlots, card.pin, p)
                                        cardGhost.follow(p)
                                    }
                                    onActiveChanged: {
                                        if (active)
                                            return cardGhost.begin(picture, cardBar.mapToItem(overview, centroid.position))
                                        cardGhost.end()
                                        const target = cardMarker.target
                                        cardMarker.target = ""
                                        if (target.length > 0) backend.dropCard(card.pin, target, cardMarker.zone)
                                    }
                                }
                            }

                            // The tab or session, where it is, and what its program says.
                            RowLayout {
                                id: cardTitle
                                x: 12
                                width: parent.width - 18
                                height: 34
                                spacing: 8
                                Label {
                                    Layout.maximumWidth: cardTitle.width * 0.5
                                    elide: Text.ElideRight
                                    text: card.info.label ?? ""
                                    font.pixelSize: 13
                                    font.weight: Font.DemiBold
                                }
                                Label {
                                    Layout.maximumWidth: cardTitle.width * 0.3
                                    elide: Text.ElideRight
                                    text: card.info.host_label ?? ""
                                    font.pixelSize: 12
                                    opacity: 0.55
                                }
                                Label {
                                    Layout.fillWidth: true
                                    elide: Text.ElideRight
                                    text: card.info.away ? qsTr("Reconnecting…") : card.msg
                                    font.pixelSize: 12
                                    color: card.info.away ? theme.foreground : card.colorOf(card.pane?.status)
                                }
                                DragGrip { opacity: cardBar.lit ? 1 : 0 }
                                IconButton {
                                    visible: card.shown.length > 0
                                    focusPolicy: Qt.NoFocus
                                    glyph: "zoom"
                                    tip: qsTr("Go to This Pane")
                                    onClicked: card.open()
                                }
                                IconButton {
                                    focusPolicy: Qt.NoFocus
                                    glyph: "close"
                                    tip: qsTr("Unpin from Overview")
                                    onClicked: backend.togglePinned(card.pin)
                                }
                            }

                            // Its panes, from every tab: click one to see it here.
                            // A pinned tab's only pane is already in the title.
                            ListView {
                                id: chips
                                anchors.top: cardTitle.bottom
                                x: 8
                                width: parent.width - 16
                                height: count > 0 ? 24 : 0
                                orientation: ListView.Horizontal
                                spacing: 4
                                clip: true
                                boundsBehavior: Flickable.StopAtBounds
                                model: card.info.tab && card.panes.length < 2 ? [] : card.panes
                                delegate: Rectangle {
                                    id: paneChip
                                    required property var modelData
                                    readonly property bool lit: modelData.block_id === card.shown
                                    width: chipRow.implicitWidth + 16
                                    height: 24
                                    radius: 8
                                    color: lit && card.panes.length > 1 ? Qt.rgba(Material.accent.r, Material.accent.g, Material.accent.b, 0.2)
                                         : paneChipHover.hovered ? Qt.rgba(window.fg.r, window.fg.g, window.fg.b, 0.08) : "transparent"
                                    Row {
                                        id: chipRow
                                        x: 8
                                        anchors.verticalCenter: parent.verticalCenter
                                        spacing: 6
                                        Rectangle {
                                            visible: card.reports(paneChip.modelData.status)
                                            anchors.verticalCenter: parent.verticalCenter
                                            width: 7; height: 7; radius: 3.5
                                            color: card.colorOf(paneChip.modelData.status)
                                        }
                                        Image {
                                            visible: paneChip.modelData.icon.length > 0
                                            anchors.verticalCenter: parent.verticalCenter
                                            source: paneChip.modelData.icon
                                            width: 14; height: 14
                                            sourceSize: Qt.size(28, 28)
                                        }
                                        Label {
                                            anchors.verticalCenter: parent.verticalCenter
                                            width: Math.min(implicitWidth, card.panes.length > 1 ? 150 : card.width - 70)
                                            elide: Text.ElideRight
                                            text: paneChip.modelData.title
                                            font.pixelSize: 12
                                            opacity: paneChip.lit ? 1 : 0.6
                                        }
                                    }
                                    HoverHandler { id: paneChipHover; cursorShape: Qt.PointingHandCursor }
                                    TapHandler {
                                        gesturePolicy: TapHandler.ReleaseWithinBounds  // the card's own tap stays out of it
                                        onTapped: card.picked = paneChip.modelData.block_id
                                    }
                                }
                            }

                            TerminalItem {
                                id: picture
                                anchors.fill: parent
                                anchors.margins: 9
                                anchors.topMargin: cardTitle.height + chips.height + 6
                                visible: card.shown.length > 0
                                // The card stays on the pane you type in, even
                                // if the session's tab changes elsewhere.
                                onActiveFocusChanged: if (activeFocus) { overview.current = card.pin; card.picked = card.shown }
                                opacity: card.info.away || cardDrag.active ? 0.4 : 1
                                fontSize: backend.fontSize
                                lineHeight: backend.lineHeight
                            }
                            Label {
                                anchors.centerIn: parent
                                width: parent.width - 32
                                visible: card.shown.length === 0
                                horizontalAlignment: Text.AlignHCenter
                                wrapMode: Text.Wrap
                                text: card.info.problem ?? ""
                                opacity: 0.6
                            }
                        }
                    }

                    Column {
                        anchors.centerIn: parent
                        visible: pins.count === 0
                        spacing: 14
                        Label {
                            anchors.horizontalCenter: parent.horizontalCenter
                            text: qsTr("Nothing pinned")
                            font.pixelSize: 18
                            opacity: 0.8
                        }
                        Label {
                            anchors.horizontalCenter: parent.horizontalCenter
                            text: qsTr("Right-click a tab or session in the list and pick Pin to Overview.")
                            opacity: 0.5
                        }
                    }
                }

                // Minimized floating layers, to bring them back.
                Row {
                    visible: !backend.overview
                    anchors.bottom: parent.bottom
                    anchors.horizontalCenter: parent.horizontalCenter
                    anchors.bottomMargin: 10
                    spacing: 6
                    z: 1000
                    Repeater {
                        model: backend.minimized
                        delegate: Rectangle {
                            required property var modelData
                            width: chipLabel.implicitWidth + 24
                            height: 28
                            radius: Math.min(6, theme.radius)
                            color: chipHover.hovered ? Qt.lighter(theme.surface, 1.4) : theme.surface
                            border.color: Material.accent
                            Label {
                                id: chipLabel
                                anchors.centerIn: parent
                                text: "▴ " + (parent.modelData.title || qsTr("Floating pane"))
                            }
                            HoverHandler { id: chipHover; cursorShape: Qt.PointingHandCursor }
                            TapHandler { onTapped: backend.setLayerMinimized(parent.modelData.layer_id, false) }
                        }
                    }
                }

                // Nothing to show yet: say so, with the one thing to do about it.
                Column {
                    anchors.centerIn: parent
                    z: 999
                    spacing: 14
                    readonly property bool noSession: backend.currentSession.length === 0
                    visible: !backend.overview && backend.status.length === 0 && (noSession || backend.windows.length === 0)
                    Label {
                        anchors.horizontalCenter: parent.horizontalCenter
                        text: parent.noSession ? qsTr("No session open") : qsTr("This session has no tabs")
                        font.pixelSize: 18
                        opacity: 0.8
                    }
                    Label {
                        anchors.horizontalCenter: parent.horizontalCenter
                        text: parent.noSession ? qsTr("Pick one in the list, or start a new one.") : qsTr("Open a tab to get a shell.")
                        opacity: 0.5
                    }
                    Button {
                        anchors.horizontalCenter: parent.horizontalCenter
                        highlighted: true
                        text: parent.noSession ? qsTr("New Session") + "   Ctrl+Shift+N" : qsTr("New Tab") + "   Ctrl+Shift+T"
                        onClicked: parent.noSession ? backend.newSession("") : backend.newTab(backend.currentSession)
                    }
                }

                // After a close: what went, and a way to take it back.
                Rectangle {
                    id: undoToast
                    property string message
                    z: 1002
                    anchors.horizontalCenter: parent.horizontalCenter
                    anchors.bottom: parent.bottom
                    anchors.bottomMargin: shown ? 48 : -height
                    property bool shown: false
                    visible: anchors.bottomMargin > -height
                    width: undoRow.implicitWidth + 28
                    height: 40
                    radius: Math.min(8, theme.radius)
                    color: Qt.lighter(theme.background, 1.6)
                    border.color: theme.surface
                    Behavior on anchors.bottomMargin { NumberAnimation { duration: 160; easing.type: Easing.OutCubic } }
                    Timer { id: undoTimer; interval: 8000; onTriggered: undoToast.shown = false }
                    Connections {
                        target: backend
                        function onClosedForUndo(message) {
                            undoToast.message = message
                            undoToast.shown = true
                            undoTimer.restart()
                        }
                    }
                    RowLayout {
                        id: undoRow
                        anchors.centerIn: parent
                        spacing: 10
                        Label { text: undoToast.message }
                        Button {
                            flat: true
                            text: qsTr("Undo") + "  Ctrl+Shift+Z"
                            Material.foreground: Material.accent
                            onClicked: { undoToast.shown = false; backend.undoClose() }
                        }
                        ToolButton {
                            implicitWidth: 24; implicitHeight: 24
                            text: "×"
                            onClicked: undoToast.shown = false
                        }
                    }
                }

                Label {
                    anchors.centerIn: parent
                    // Clear of the overview's cards.
                    anchors.verticalCenterOffset: backend.overview ? parent.height / 2 - height : 0
                    z: 1001
                    visible: backend.status.length > 0
                    text: backend.status
                    color: theme.foreground
                    padding: 12
                    background: Rectangle { color: Qt.lighter(theme.background, 1.4); radius: Math.min(4, theme.radius) }
                }
            }
        }
    }

    // The command palette and the session switcher: type to filter, Enter
    // to run, Esc to close.
    Popup {
        id: picker
        property string mode: "actions"
        property var items: mode === "actions"
            ? backend.actions.filter(a => a.id !== "palette")
            : mode === "activity" ? backend.activity
            : mode === "forwards" ? backend.forwards
            : backend.sessionChoices.filter(s => s.kind === "session")
                .map(s => ({ id: s.session_id, title: s.label, shortcut: s.host === "local" ? "" : s.host_label }))
        readonly property var shown: items.filter(i => (i.title + " " + i.shortcut).toLowerCase().includes(query.text.toLowerCase()))

        function show(m) { mode = m; query.text = ""; list.currentIndex = 0; open(); query.forceActiveFocus() }
        function choose(item) {
            close()
            if (!item) return
            if (mode === "actions") window.run(item.id)
            else if (mode === "activity") backend.focusPane(item.session_id, item.id)
            else if (mode === "forwards") backend.closeForward(item.id)
            else backend.selectSession(item.id)
        }

        anchors.centerIn: Overlay.overlay
        width: Math.min(560, window.width - 80)
        height: Math.min(440, window.height - 120)
        modal: true
        Overlay.modal: Rectangle { color: "#99000000" }
        padding: 8
        background: Rectangle { color: Qt.lighter(theme.background, 1.2); radius: Math.min(8, theme.radius); border.color: theme.surface }

        ColumnLayout {
            anchors.fill: parent
            TextField {
                id: query
                Layout.fillWidth: true
                placeholderText: picker.mode === "actions" ? qsTr("Run an action")
                               : picker.mode === "activity" ? qsTr("Go to an agent")
                               : picker.mode === "forwards" ? qsTr("Close a port forward") : qsTr("Go to a session")
                Keys.onDownPressed: list.incrementCurrentIndex()
                Keys.onUpPressed: list.decrementCurrentIndex()
                onAccepted: picker.choose(picker.shown[list.currentIndex])
                onTextChanged: list.currentIndex = 0
            }
            ListView {
                id: list
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                model: picker.shown
                highlightMoveDuration: 0
                delegate: ItemDelegate {
                    required property var modelData
                    width: ListView.view.width
                    highlighted: ListView.isCurrentItem
                    contentItem: RowLayout {
                        // Activity rows: the status, as in the session list.
                        Rectangle {
                            readonly property string status: modelData.status ?? ""
                            visible: picker.mode === "activity"
                            Layout.preferredWidth: 9
                            Layout.preferredHeight: 9
                            radius: 4.5
                            color: status === "blocked" ? theme.red : status === "done" ? theme.green
                                 : status === "working" ? Material.accent : "transparent"
                            border.width: status === "" || status === "idle" ? 1 : 0
                            border.color: theme.surface
                        }
                        Image {
                            visible: (modelData.icon ?? "").length > 0
                            source: modelData.icon ?? ""
                            Layout.preferredWidth: 14
                            Layout.preferredHeight: 14
                            sourceSize: Qt.size(28, 28)
                        }
                        Label { text: modelData.title; Layout.fillWidth: true; elide: Text.ElideRight }
                        Label { text: modelData.shortcut; opacity: 0.6; font.pixelSize: 12 }
                    }
                    onClicked: picker.choose(modelData)
                }
                Label {
                    anchors.centerIn: parent
                    visible: (picker.mode === "activity" || picker.mode === "forwards") && list.count === 0
                    text: picker.mode === "forwards" ? qsTr("orex has no port forwards open") : qsTr("No agents are running")
                    opacity: 0.6
                }
            }
        }
    }

    // Two rows of three dots: what's under them can be dragged.
    component DragGrip: Grid {
        rows: 2
        columns: 3
        spacing: 2
        Repeater {
            model: 6
            Rectangle { width: 2; height: 2; radius: 1; color: Material.accent }
        }
    }

    // Where a dragged pane or card would land: the one under the pointer, and
    // the part of it the drag would go to.
    component DropMarker: Rectangle {
        property string target: ""
        property string zone: ""
        visible: target.length > 0
        z: 5000
        radius: Math.min(4, theme.radius)
        color: Qt.rgba(Material.accent.r, Material.accent.g, Material.accent.b, 0.22)
        border.color: Material.accent
        border.width: 2

        function over(places, from, p, edgesOnly) {
            let best = null
            for (const s of places) {
                if (s.block_id === from) continue
                const inside = p.x >= s.x && p.x < s.x + s.width && p.y >= s.y && p.y < s.y + s.height
                if (inside && (!best || s.z > best.z)) best = s
            }
            if (!best) { target = ""; return }
            // The middle swaps the two; elsewhere the nearest edge says which
            // side the dragged one goes on. A tab has nothing to swap with,
            // so it always takes an edge.
            const fx = (p.x - best.x) / best.width, fy = (p.y - best.y) / best.height
            zone = "center"
            if (edgesOnly || fx < 0.3 || fx > 0.7 || fy < 0.3 || fy > 0.7) {
                const d = { left: fx, right: 1 - fx, up: fy, down: 1 - fy }
                zone = Object.keys(d).reduce((a, b) => d[a] <= d[b] ? a : b)
            }
            target = best.block_id
            x = best.x + (zone === "right" ? best.width / 2 : 0)
            y = best.y + (zone === "down" ? best.height / 2 : 0)
            width = zone === "left" || zone === "right" ? best.width / 2 : best.width
            height = zone === "up" || zone === "down" ? best.height / 2 : best.height
        }
    }

    // A small picture of the terminal being dragged, under the pointer.
    component DragGhost: Rectangle {
        id: ghost
        visible: false
        z: 5001
        radius: Math.min(4, theme.radius)
        color: theme.background
        border.color: Material.accent
        border.width: 2
        opacity: 0.85

        function begin(source, at) {
            if (!source) return
            // At most 360 wide, keeping its shape.
            const scaleTo = Math.min(1, 360 / source.width)
            width = Math.round(source.width * scaleTo) + 4
            height = Math.round(source.height * scaleTo) + 4
            source.grabToImage(result => { ghostImage.source = result.url }, Qt.size(width - 4, height - 4))
            follow(at)
            visible = true
        }
        // The picture sits just below and right of the pointer, so the drop
        // marker under the pointer stays in view.
        function follow(at) {
            x = Math.round(at.x + 14)
            y = Math.round(at.y + 14)
        }
        function end() {
            visible = false
            ghostImage.source = ""
        }

        Image {
            id: ghostImage
            anchors.fill: parent
            anchors.margins: 2
            smooth: true
        }
    }

    // The border between two panes or cards, to give either side more room.
    // A line shows where it will go, and `moved` comes once, on release.
    component SplitDivider: Item {
        id: divider
        required property var modelData
        property Item area
        signal moved(real ratio)
        readonly property bool vertical: modelData.vertical
        property real dragAt: modelData.at
        x: vertical ? Math.round(modelData.at - 4) : modelData.from
        y: vertical ? modelData.from : Math.round(modelData.at - 4)
        width: vertical ? 8 : modelData.length
        height: vertical ? modelData.length : 8
        z: modelData.z

        HoverHandler {
            id: borderHover
            cursorShape: divider.vertical ? Qt.SplitHCursor : Qt.SplitVCursor
        }
        DragHandler {
            id: borderDrag
            target: null
            xAxis.enabled: divider.vertical
            yAxis.enabled: !divider.vertical
            onCentroidChanged: if (active) {
                const p = divider.mapToItem(divider.area, centroid.position)
                const lo = divider.modelData.start + divider.modelData.size * 0.1
                const hi = divider.modelData.start + divider.modelData.size * 0.9
                divider.dragAt = Math.max(lo, Math.min(hi, divider.vertical ? p.x : p.y))
            }
            onActiveChanged: if (!active) divider.moved((divider.dragAt - divider.modelData.start) / divider.modelData.size)
        }
        // Hover shows the border is grabbable; a drag shows where it's going.
        Rectangle {
            visible: borderHover.hovered || borderDrag.active
            color: Material.accent
            opacity: borderDrag.active ? 1 : 0.6
            x: divider.vertical ? (borderDrag.active ? divider.dragAt - divider.x : 4) - 1 : 0
            y: divider.vertical ? 0 : (borderDrag.active ? divider.dragAt - divider.y : 4) - 1
            width: divider.vertical ? 2 : parent.width
            height: divider.vertical ? parent.height : 2
        }
    }

    // A small round button holding one of the ui icons.
    component IconButton: ToolButton {
        property string glyph
        property string tip
        implicitWidth: 28
        implicitHeight: 28
        padding: 0
        contentItem: Item {
            Image {
                anchors.centerIn: parent
                source: "qrc:/icons/ui/" + parent.parent.glyph + ".svg"
                width: 16; height: 16
                sourceSize: Qt.size(32, 32)
                opacity: parent.parent.hovered || parent.parent.checked ? 1 : 0.75
            }
        }
        background: Rectangle {
            radius: 14
            color: parent.checked ? Qt.rgba(Material.accent.r, Material.accent.g, Material.accent.b, 0.22)
                 : parent.hovered ? Qt.rgba(window.fg.r, window.fg.g, window.fg.b, 0.08) : "transparent"
        }
        ToolTip.text: tip
        ToolTip.visible: hovered && tip.length > 0
        ToolTip.delay: 400
    }

    // A host's menu in the list.
    // One per menu: an Item has one parent, so menus can't share a background instance.
    component MenuBackground: Rectangle {
        implicitWidth: 200
        color: Qt.lighter(theme.background, 1.6)
        border.color: theme.surface
        radius: Math.min(6, theme.radius)
    }

    Menu {
        id: hostMenu
        property string hostKey
        property bool paused
        background: MenuBackground {}
        MenuItem {
            text: qsTr("New Session") + "  (Ctrl+Shift+N)"
            enabled: !hostMenu.paused
            onTriggered: backend.newSession(hostMenu.hostKey)
        }
        // This machine's own server can't be hung up on.
        MenuItem {
            visible: hostMenu.hostKey !== "local"
            height: visible ? implicitHeight : 0
            text: hostMenu.paused ? qsTr("Connect") : qsTr("Disconnect")
            onTriggered: backend.setHostConnected(hostMenu.hostKey, hostMenu.paused)
        }
    }

    // The tab bar's session switcher, as Rex's: type to filter, or a new
    // name and Enter to start a session with it; each host, with + for a
    // session there, and its sessions, the one on screen ticked.
    Popup {
        id: sessionMenu
        readonly property string typed: sessionFilter.text.trim()
        readonly property var rows: {
            const q = typed.toLowerCase()
            const out = []
            let host = null
            for (const r of backend.sessionChoices) {
                if (r.kind === "host") { host = r; if (!q) out.push(r); continue }
                if (q && !(r.label ?? "").toLowerCase().includes(q)) continue
                if (q && !out.includes(host)) out.push(host)
                out.push(r)
            }
            return out
        }
        property int sel: -1   // the highlighted session's row, or -1 to create one
        function show() {
            sessionFilter.text = ""
            sel = rows.findIndex(r => r.kind === "session" && r.session_id === backend.currentSession && r.host === backend.currentHost)
            open()
            sessionFilter.forceActiveFocus()
        }
        function step(d) {
            for (let i = sel + d; i >= 0 && i < rows.length; i += d)
                if (rows[i].kind === "session") { sel = i; return }
        }
        function choose() {
            const r = rows[sel]
            close()
            if (r) backend.selectSession(r.session_id)
            else if (typed.length > 0) backend.newSession(backend.currentHost, typed)
        }

        parent: sessionButton
        y: sessionButton.height + 6
        x: -8
        width: 300
        padding: 6
        background: MenuBackground {}

        contentItem: ColumnLayout {
            spacing: 2
            // A search field like the sidebar's filter.
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 32
                Layout.bottomMargin: 4
                radius: 8
                color: Qt.rgba(window.fg.r, window.fg.g, window.fg.b, 0.06)
                border.color: Material.accent
                Image {
                    id: sessionSearchIcon
                    x: 10
                    anchors.verticalCenter: parent.verticalCenter
                    source: "qrc:/icons/ui/search.svg"
                    width: 14; height: 14
                    sourceSize: Qt.size(28, 28)
                    opacity: 0.7
                }
                TextInput {
                    id: sessionFilter
                    anchors.left: sessionSearchIcon.right
                    anchors.leftMargin: 8
                    anchors.right: parent.right
                    anchors.rightMargin: 10
                    anchors.verticalCenter: parent.verticalCenter
                    color: theme.foreground
                    selectionColor: Material.accent
                    font.pixelSize: 13
                    clip: true
                    Keys.onDownPressed: sessionMenu.step(1)
                    Keys.onUpPressed: sessionMenu.step(-1)
                    Keys.onReturnPressed: sessionMenu.choose()
                    Keys.onEnterPressed: sessionMenu.choose()
                    onTextChanged: { sessionMenu.sel = -1; sessionMenu.step(1) }
                    Label {
                        visible: sessionFilter.text.length === 0
                        anchors.verticalCenter: parent.verticalCenter
                        text: qsTr("Filter or create…")
                        font.pixelSize: 13
                        opacity: 0.45
                    }
                }
            }
            ListView {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(contentHeight, 380)
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                model: sessionMenu.rows
                delegate: ItemDelegate {
                    id: choice
                    required property var modelData
                    required property int index
                    readonly property bool isHost: modelData.kind === "host"
                    readonly property bool here: modelData.session_id === backend.currentSession && modelData.host === backend.currentHost
                    // The list's status for it: a dot when it needs you or is working.
                    readonly property string status: backend.sessions.find(r => r.kind === "session" && r.session_id === modelData.session_id)?.status ?? ""
                    width: ListView.view.width
                    height: isHost ? 32 : 34
                    // A host's row is a heading: only its + takes a click.
                    hoverEnabled: !isHost
                    background.visible: !isHost
                    highlighted: index === sessionMenu.sel
                    leftPadding: 10
                    onHoveredChanged: if (hovered && !isHost) sessionMenu.sel = index
                    onClicked: if (!isHost) { sessionMenu.sel = index; sessionMenu.choose() }
                    contentItem: RowLayout {
                        spacing: 8
                        Image {
                            visible: choice.isHost
                            source: "qrc:/icons/ui/host.svg"
                            Layout.preferredWidth: 16; Layout.preferredHeight: 16
                            sourceSize: Qt.size(32, 32)
                            opacity: 0.55
                        }
                        Label {
                            visible: !choice.isHost
                            text: choice.here ? "✓" : ""
                            Layout.preferredWidth: 16
                            horizontalAlignment: Text.AlignHCenter
                        }
                        Label {
                            text: choice.isHost ? choice.modelData.host_label : (choice.modelData.label ?? "")
                            elide: Text.ElideRight
                            font.pixelSize: 13
                            opacity: choice.isHost ? 0.55 : 1
                        }
                        Rectangle {
                            visible: !choice.isHost && choice.status.length > 0 && choice.status !== "idle"
                            width: 7; height: 7; radius: 3.5
                            color: choice.status === "blocked" || choice.status === "error" ? theme.red
                                 : choice.status === "done" ? theme.green : Material.accent
                        }
                        Item { Layout.fillWidth: true }
                        Label {
                            readonly property int number: window.numberedSessions.findIndex(r => r.session_id === choice.modelData.session_id) + 1
                            visible: !choice.isHost && number >= 1 && number <= 9
                            text: "Ctrl+Shift+" + number
                            font.pixelSize: 11
                            opacity: 0.45
                        }
                        IconButton {
                            visible: choice.isHost
                            glyph: "plus"
                            tip: qsTr("New session on %1").arg(choice.modelData.host_label)
                            onClicked: { sessionMenu.close(); backend.newSession(choice.modelData.host, sessionMenu.typed) }
                        }
                    }
                }
            }
            // Typed a name no session has: Enter starts one with it.
            ItemDelegate {
                visible: sessionMenu.sel === -1 && sessionMenu.typed.length > 0
                Layout.fillWidth: true
                Layout.preferredHeight: 34
                font.pixelSize: 13
                highlighted: true
                text: qsTr("New session “%1”").arg(sessionMenu.typed)
                onClicked: sessionMenu.choose()
            }
            MenuSeparator { Layout.fillWidth: true }
            ItemDelegate {
                Layout.fillWidth: true
                Layout.preferredHeight: 34
                font.pixelSize: 13
                text: qsTr("New Session") + "  (Ctrl+Shift+N)"
                onClicked: { sessionMenu.close(); window.run("session.new") }
            }
            ItemDelegate {
                Layout.fillWidth: true
                Layout.preferredHeight: 34
                font.pixelSize: 13
                text: qsTr("Add Remote Host…")
                onClicked: { sessionMenu.close(); window.run("host.add") }
            }
        }
    }

    // Right-click menu for a session or tab in the list or the tab bar.
    Menu {
        id: listMenu
        property string sessionId
        property string windowId
        property string label
        property string host
        background: MenuBackground {}
        MenuItem {
            text: qsTr("New Tab")
            onTriggered: backend.newTab(listMenu.sessionId)
        }
        MenuItem {
            text: listMenu.windowId ? qsTr("Rename Tab…") : qsTr("Rename Session…")
            onTriggered: rename.ask("", listMenu.windowId ? qsTr("Rename Tab") : qsTr("Rename Session"),
                                    listMenu.label, listMenu.sessionId, listMenu.windowId)
        }
        MenuItem {
            readonly property string pin: listMenu.windowId || listMenu.sessionId
            text: backend.pinned.includes(pin) ? qsTr("Unpin from Overview") : qsTr("Pin to Overview")
            onTriggered: backend.togglePinned(pin)
        }
        MenuSeparator {}
        MenuItem {
            text: listMenu.windowId ? qsTr("Close Tab") : qsTr("Close Session")
            onTriggered: listMenu.windowId ? backend.closeTab(listMenu.sessionId, listMenu.windowId)
                                           : backend.closeSession(listMenu.sessionId)
        }
    }

    // Asks for a new name for a tab or session.
    Dialog {
        id: rename
        property string action
        // Set when the list asked: rename that session or tab, not the current one.
        property string sessionId
        property string windowId
        function ask(id, heading, current, session, tab) {
            action = id; sessionId = session ?? ""; windowId = tab ?? ""
            title = heading; field.text = current; open(); field.selectAll(); field.forceActiveFocus()
        }
        anchors.centerIn: Overlay.overlay
        width: 380
        modal: true
        Overlay.modal: Rectangle { color: "#99000000" }
        standardButtons: Dialog.Ok | Dialog.Cancel
        onAccepted: sessionId ? backend.rename(sessionId, windowId, field.text) : backend.perform(action, field.text)
        TextField {
            id: field
            width: parent.width
            onAccepted: rename.accept()
        }
    }

    // Every setting in one place, in grouped cards. Changes apply as they're made.
    Popup {
        id: settingsPanel
        anchors.centerIn: Overlay.overlay
        onOpened: backend.refreshPairing()
        width: Math.min(600, window.width - 80)
        height: Math.min(700, window.height - 80)
        modal: true
        Overlay.modal: Rectangle { color: "#99000000" }
        padding: 0
        background: Rectangle { color: window.chrome; radius: 14; border.color: window.hairline }

        // A heading, then its rows on one rounded card.
        component Group: ColumnLayout {
            property alias title: groupTitle.text
            default property alias rows: groupRows.data
            Layout.fillWidth: true
            Layout.topMargin: 10
            spacing: 6
            Label { id: groupTitle; Layout.leftMargin: 4; font.pixelSize: 12; font.weight: Font.DemiBold; opacity: 0.55 }
            Rectangle {
                Layout.fillWidth: true
                implicitHeight: groupRows.implicitHeight
                radius: 10
                color: theme.background
                border.color: window.hairline
                ColumnLayout {
                    id: groupRows
                    anchors.left: parent.left
                    anchors.right: parent.right
                    spacing: 0
                }
            }
        }
        // What it is on the left, with a line of explanation; its control on
        // the right; a hairline under it.
        component SettingRow: Item {
            property alias text: rowLabel.text
            property alias note: rowNote.text
            default property alias control: controlSlot.data
            Layout.fillWidth: true
            implicitHeight: Math.max(46, texts.implicitHeight + 22)
            ColumnLayout {
                id: texts
                anchors.left: parent.left
                anchors.leftMargin: 14
                anchors.right: controlSlot.left
                anchors.rightMargin: 14
                anchors.verticalCenter: parent.verticalCenter
                spacing: 2
                Label { id: rowLabel; Layout.fillWidth: true; elide: Text.ElideRight; font.pixelSize: 14 }
                Label { id: rowNote; Layout.fillWidth: true; visible: text.length > 0; wrapMode: Text.Wrap; font.pixelSize: 12; opacity: 0.55 }
            }
            Row {
                id: controlSlot
                anchors.right: parent.right
                anchors.rightMargin: 12
                anchors.verticalCenter: parent.verticalCenter
                spacing: 8
            }
            Rectangle {
                anchors.bottom: parent.bottom
                anchors.left: parent.left
                anchors.leftMargin: 14
                anchors.right: parent.right
                height: 1
                color: window.hairline
            }
        }
        component StepButton: Rectangle {
            property Item stepper
            property string glyph
            property int delta
            width: 30; height: 30; radius: 15
            color: stepHover.hovered ? Qt.rgba(window.fg.r, window.fg.g, window.fg.b, 0.1) : "transparent"
            Label { anchors.centerIn: parent; text: parent.glyph; font.pixelSize: 16 }
            HoverHandler { id: stepHover; cursorShape: Qt.PointingHandCursor }
            TapHandler { onTapped: parent.stepper.moved(Math.max(parent.stepper.from, Math.min(parent.stepper.to, parent.stepper.value + parent.delta))) }
        }
        // − value +, compact, in place of the large Material spin box.
        component Stepper: Rectangle {
            id: stepper
            property int value
            property int from
            property int to
            property int step: 1
            // How the value reads, such as "Off" for 0.
            property var format: v => v
            signal moved(int value)
            anchors.verticalCenter: parent ? parent.verticalCenter : undefined
            width: 108
            height: 30
            radius: 15
            color: Qt.rgba(window.fg.r, window.fg.g, window.fg.b, 0.06)
            border.color: window.hairline
            StepButton { stepper: stepper; anchors.left: parent.left; glyph: "−"; delta: -stepper.step }
            Label { anchors.centerIn: parent; text: stepper.format(stepper.value); font.pixelSize: 13; font.weight: Font.DemiBold }
            StepButton { stepper: stepper; anchors.right: parent.right; glyph: "+"; delta: stepper.step }
        }
        component SmallButton: Button {
            flat: true
            anchors.verticalCenter: parent ? parent.verticalCenter : undefined
            topInset: 0; bottomInset: 0
            implicitHeight: 30
            font.pixelSize: 13
            font.capitalization: Font.MixedCase
        }

        ColumnLayout {
            anchors.fill: parent
            spacing: 0
            RowLayout {
                Layout.fillWidth: true
                Layout.leftMargin: 22
                Layout.rightMargin: 14
                Layout.topMargin: 16
                Layout.bottomMargin: 4
                Label { text: qsTr("Settings"); font.pixelSize: 18; font.weight: Font.DemiBold; Layout.fillWidth: true }
                Rectangle {
                    width: 28; height: 28; radius: 14
                    color: closeSettingsHover.hovered ? Qt.rgba(window.fg.r, window.fg.g, window.fg.b, 0.1) : "transparent"
                    Image { anchors.centerIn: parent; source: "qrc:/icons/ui/close.svg"; width: 14; height: 14; sourceSize: Qt.size(28, 28) }
                    HoverHandler { id: closeSettingsHover; cursorShape: Qt.PointingHandCursor }
                    TapHandler { onTapped: settingsPanel.close() }
                }
            }
            ScrollView {
                id: settingsScroll
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: availableWidth
                clip: true
                ColumnLayout {
                    width: settingsScroll.availableWidth - 36
                    x: 18
                    spacing: 6

                    Group {
                        title: qsTr("Appearance")
                        SettingRow {
                            text: qsTr("Text size")
                            note: qsTr("Ctrl+= and Ctrl+- change it too; Ctrl+0 goes back to 12.")
                            Stepper { from: 6; to: 36; value: backend.fontSize; onMoved: v => backend.fontSize = v }
                        }
                        SettingRow {
                            text: qsTr("Line height")
                            note: qsTr("Vertical space for each terminal line, as a percentage of the font height.")
                            Stepper {
                                from: 100; to: 200; step: 5
                                value: Math.round(backend.lineHeight * 100)
                                format: v => qsTr("%1%").arg(v)
                                onMoved: v => backend.lineHeight = v / 100
                            }
                        }
                        SettingRow {
                            text: qsTr("Session list width")
                            note: qsTr("You can also drag the list's right edge.")
                            Stepper { from: 160; to: 520; step: 10; value: sidebar.openWidth; onMoved: v => sidebar.openWidth = v }
                        }
                        SettingRow {
                            text: qsTr("Cursor thickness")
                            note: qsTr("For bar and underline cursors. Auto follows the text size.")
                            Stepper {
                                from: 0; to: 6
                                value: backend.cursorThickness
                                format: v => v === 0 ? qsTr("Auto") : qsTr("%1 px").arg(v)
                                onMoved: v => backend.cursorThickness = v
                            }
                        }
                        SettingRow {
                            text: qsTr("Rounded cursor")
                            Switch { checked: backend.roundCursor; onToggled: backend.roundCursor = checked }
                        }
                        SettingRow {
                            text: qsTr("Bold text uses bright colors")
                            note: qsTr("Bold text in one of the eight basic colors is drawn in its bright version.")
                            Switch { checked: backend.boldIsBright; onToggled: backend.boldIsBright = checked }
                        }
                    }

                    Group {
                        title: qsTr("Titles")
                        SettingRow {
                            text: qsTr("Prefer generated titles")
                            note: qsTr("Show the running program and its directory instead of titles that shells set.")
                            Switch { checked: backend.preferGeneratedTitles; onToggled: backend.preferGeneratedTitles = checked }
                        }
                    }

                    Group {
                        title: qsTr("Activity")
                        SettingRow {
                            text: qsTr("Group by session")
                            note: qsTr("Off, Activity groups programs by priority: blocked, done, working.")
                            Switch { checked: backend.activityBySession; onToggled: backend.activityBySession = checked }
                        }
                        SettingRow {
                            text: qsTr("Include idle processes")
                            note: qsTr("Keep programs that report they're idle in Activity.")
                            Switch { checked: backend.activityIdle; onToggled: backend.activityIdle = checked }
                        }
                        SettingRow {
                            text: qsTr("Scroll long messages")
                            note: qsTr("Off, a program's message that doesn't fit ends in an ellipsis.")
                            Switch { checked: backend.scrollMessages; onToggled: backend.scrollMessages = checked }
                        }
                    }

                    Group {
                        title: qsTr("Behavior")
                        SettingRow {
                            text: qsTr("Focus follows the mouse")
                            note: qsTr("Pointing at a pane focuses it, without a click.")
                            Switch { checked: backend.focusFollowsMouse; onToggled: backend.focusFollowsMouse = checked }
                        }
                        SettingRow {
                            text: qsTr("Desktop notifications")
                            note: qsTr("When a program needs you or finishes and you aren't looking at it.")
                            Switch { checked: backend.desktopNotifications; onToggled: backend.desktopNotifications = checked }
                        }
                        SettingRow {
                            text: qsTr("Copy selections to the clipboard")
                            note: qsTr("Selected text always goes to the primary selection for middle-click paste.")
                            Switch { checked: backend.copyOnSelect; onToggled: backend.copyOnSelect = checked }
                        }
                        SettingRow {
                            text: qsTr("Open at login")
                            note: qsTr("Start orex with the desktop.")
                            Switch { checked: backend.openAtLogin; onToggled: backend.openAtLogin = checked }
                        }
                        SettingRow {
                            text: qsTr("New sessions start in")
                            note: qsTr("A folder on this machine, such as ~/code. Empty, where the pane in front is.")
                            TextField {
                                implicitWidth: 180
                                text: backend.newSessionFolder
                                placeholderText: qsTr("The pane's folder")
                                onEditingFinished: backend.newSessionFolder = text
                            }
                        }
                        SettingRow {
                            text: qsTr("Keep a session when its last tab closes")
                            note: qsTr("Off, closing a session's last tab, or its program ending, closes the session too.")
                            Switch { checked: backend.keepEmptySessions; onToggled: backend.keepEmptySessions = checked }
                        }
                        SettingRow {
                            text: qsTr("Undo Close")
                            note: qsTr("How long Ctrl+Shift+Z can bring back a closed pane, tab, or session.")
                            Stepper {
                                from: 0; to: 600; step: 30
                                value: backend.undoSeconds
                                format: v => v === 0 ? qsTr("Off") : v % 60 === 0 ? qsTr("%1 min").arg(v / 60) : qsTr("%1 s").arg(v)
                                onMoved: v => backend.undoSeconds = v
                            }
                        }
                    }

                    Group {
                        title: qsTr("Remote hosts")
                        Repeater {
                            model: backend.remoteHosts
                            delegate: SettingRow {
                                required property var modelData
                                text: modelData.label
                                note: modelData.endpoint
                                Row {
                                    anchors.verticalCenter: parent.verticalCenter
                                    spacing: 6
                                    Rectangle {
                                        anchors.verticalCenter: parent.verticalCenter
                                        width: 8; height: 8; radius: 4
                                        color: modelData.connected ? theme.green : modelData.paused ? window.hairline : theme.red
                                    }
                                    Label {
                                        anchors.verticalCenter: parent.verticalCenter
                                        text: modelData.connected ? qsTr("Connected") : modelData.paused ? qsTr("Disconnected") : qsTr("Not connected")
                                        font.pixelSize: 12
                                        opacity: 0.6
                                    }
                                }
                                SmallButton {
                                    text: modelData.paused ? qsTr("Connect") : qsTr("Disconnect")
                                    onClicked: backend.setHostConnected(modelData.key, modelData.paused)
                                }
                                SmallButton { text: qsTr("Remove"); onClicked: backend.removeRemoteHost(modelData.key) }
                            }
                        }
                        SettingRow {
                            text: backend.remoteHosts.length === 0 ? qsTr("No remote hosts") : qsTr("Another machine")
                            note: qsTr("A Rex server on your tailnet, such as a Mac running Rex.")
                            SmallButton { text: qsTr("Add…"); highlighted: true; onClicked: { settingsPanel.close(); addHost.begin() } }
                        }
                    }

                    Group {
                        title: qsTr("Other devices")
                        SettingRow {
                            text: qsTr("Pair a device")
                            note: qsTr("Rex on an iPhone, iPad, or another computer uses a link from here to reach this machine's sessions.")
                            SmallButton { text: qsTr("Pair…"); highlighted: true; onClicked: { settingsPanel.close(); pairDialog.begin() } }
                        }
                    }

                    Group {
                        title: qsTr("Muted sessions and panes")
                        Repeater {
                            model: backend.mutedSessions
                            delegate: SettingRow {
                                required property var modelData
                                text: "🔕  " + modelData.label
                                note: modelData.host_label
                                SmallButton { text: qsTr("Unmute"); onClicked: backend.unmute(modelData.key) }
                            }
                        }
                        SettingRow {
                            visible: backend.mutedSessions.length === 0
                            text: qsTr("Nothing muted")
                            note: qsTr("Mute a session with the bell next to it in the list, or a pane from its right-click menu.")
                        }
                    }

                    Group {
                        title: qsTr("Keyboard shortcuts")
                        Layout.bottomMargin: 20
                        SettingRow {
                            text: qsTr("Click a shortcut, then press the new keys")
                            note: window.shortcutNotice.length > 0 ? window.shortcutNotice
                                  : qsTr("Esc cancels, Backspace removes the shortcut.")
                            SmallButton {
                                text: qsTr("Reset all")
                                onClicked: { backend.resetShortcuts(); window.shortcutNotice = "" }
                            }
                        }
                        Repeater {
                            model: backend.actions.filter(a => a.id !== "palette" || a.shortcut.length > 0)
                            SettingRow {
                                id: keyRow
                                required property var modelData
                                readonly property bool recording: window.recordingShortcut === modelData.id
                                function stop() { window.recordingShortcut = "" }
                                function record(keys) {
                                    // setShortcut rebuilds this list, this row included, so
                                    // take what's needed from it before calling.
                                    const w = window, title = modelData.title
                                    w.recordingShortcut = ""
                                    const displaced = backend.setShortcut(modelData.id, keys)
                                    w.shortcutNotice = displaced.length > 0
                                        ? qsTr("%1 now runs %2; %3 has no shortcut.").arg(keys).arg(title).arg(displaced) : ""
                                }
                                text: modelData.title
                                note: modelData.shortcut !== modelData["default"]
                                      ? (modelData["default"].length > 0 ? qsTr("Default: %1").arg(modelData["default"]) : qsTr("Default: none"))
                                      : ""
                                // The keys, as a chip; click to record new ones.
                                Rectangle {
                                    id: chip
                                    anchors.verticalCenter: parent ? parent.verticalCenter : undefined
                                    implicitWidth: Math.max(72, chipText.implicitWidth + 20)
                                    implicitHeight: 28
                                    radius: 6
                                    color: keyRow.recording ? Qt.rgba(Material.accent.r, Material.accent.g, Material.accent.b, 0.2)
                                         : chipHover.hovered ? Qt.rgba(window.fg.r, window.fg.g, window.fg.b, 0.1)
                                         : Qt.rgba(window.fg.r, window.fg.g, window.fg.b, 0.06)
                                    border.color: keyRow.recording ? Material.accent : "transparent"
                                    Label {
                                        id: chipText
                                        anchors.centerIn: parent
                                        text: keyRow.recording ? qsTr("Press keys…")
                                              : keyRow.modelData.shortcut.length > 0 ? keyRow.modelData.shortcut : qsTr("None")
                                        font.family: keyRow.recording ? "" : "monospace"
                                        font.pixelSize: 12
                                        opacity: keyRow.modelData.shortcut.length > 0 || keyRow.recording ? 1 : 0.45
                                    }
                                    HoverHandler { id: chipHover; cursorShape: Qt.PointingHandCursor }
                                    TapHandler {
                                        onTapped: {
                                            window.recordingShortcut = keyRow.modelData.id
                                            keyCatcher.forceActiveFocus()
                                        }
                                    }
                                    Item {
                                        id: keyCatcher
                                        focus: keyRow.recording
                                        onActiveFocusChanged: if (!activeFocus && keyRow.recording) keyRow.stop()
                                        Keys.onPressed: event => {
                                            event.accepted = true
                                            if (event.key === Qt.Key_Escape && event.modifiers === Qt.NoModifier) {
                                                keyRow.stop()
                                                return
                                            }
                                            let keys = ""
                                            if (!((event.key === Qt.Key_Backspace || event.key === Qt.Key_Delete) && event.modifiers === Qt.NoModifier)) {
                                                keys = backend.keySequence(event.key, event.modifiers)
                                                if (keys.length === 0)
                                                    return  // only a modifier so far
                                            }
                                            keyRow.record(keys)
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // Pairs another device with this machine's server, as `rex pair` does:
    // a link to scan, then the code the device shows, to check. Or, for a
    // device on the same Tailscale network, the server's address there, as
    // `rex server tailscale pair` shows it.
    Popup {
        id: pairDialog
        property bool tailnet: false
        readonly property var p: backend.pairing
        function begin() { tailnet = false; open(); backend.openPairing(); backend.refreshPairing() }
        onClosed: backend.closePairing()
        anchors.centerIn: Overlay.overlay
        width: 380
        modal: true
        Overlay.modal: Rectangle { color: "#99000000" }
        padding: 22
        background: Rectangle { color: window.chrome; radius: 14; border.color: window.hairline }
        ColumnLayout {
            anchors.left: parent.left
            anchors.right: parent.right
            spacing: 14
            Label { text: qsTr("Pair a Device"); font.pixelSize: 18; font.weight: Font.DemiBold }

            // The pairing link, until a device asks with it.
            BusyIndicator {
                visible: !pairDialog.tailnet && (pairDialog.p.busy ?? false)
                running: visible
                Layout.alignment: Qt.AlignHCenter
            }
            Image {
                visible: !pairDialog.tailnet && (pairDialog.p.qr ?? "").length > 0 && !pairDialog.p.request
                source: pairDialog.p.qr ?? ""
                smooth: false
                Layout.preferredWidth: 288
                Layout.preferredHeight: 288
                Layout.alignment: Qt.AlignHCenter
            }
            Label {
                visible: !pairDialog.tailnet && (pairDialog.p.qr ?? "").length > 0 && !pairDialog.p.request
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                opacity: 0.7
                text: qsTr("Scan this with Rex on the other device, or run rex pair there with the link. It works for five minutes.")
            }

            // A device asked: its code, to check against the one it shows.
            Label {
                visible: !pairDialog.tailnet && !!pairDialog.p.request
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: qsTr("%1 wants to pair.").arg(pairDialog.p.request?.name || qsTr("A device"))
            }
            Label {
                visible: !pairDialog.tailnet && !!pairDialog.p.request
                Layout.alignment: Qt.AlignHCenter
                font.pixelSize: 34
                font.family: "monospace"
                text: (pairDialog.p.request?.code ?? "").replace(/^(\d{3})(\d{3})$/, "$1 $2")
            }
            Label {
                visible: !pairDialog.tailnet && !!pairDialog.p.request
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                opacity: 0.7
                text: qsTr("Allow it only if the device shows the same code.")
            }
            RowLayout {
                visible: !pairDialog.tailnet && !!pairDialog.p.request
                Layout.alignment: Qt.AlignRight
                Button { flat: true; text: qsTr("Reject"); onClicked: backend.answerPairing(false) }
                Button { highlighted: true; text: qsTr("Allow"); onClicked: backend.answerPairing(true) }
            }

            Label {
                visible: !pairDialog.tailnet && (pairDialog.p.paired ?? "").length > 0
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: qsTr("Paired with %1.").arg(pairDialog.p.paired ?? "")
            }
            Label {
                visible: !pairDialog.tailnet && (pairDialog.p.problem ?? "").length > 0
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: theme.red
                text: pairDialog.p.problem ?? ""
            }

            // The Tailscale address instead.
            Image {
                visible: pairDialog.tailnet && backend.pairingQr.length > 0
                source: backend.pairingQr
                smooth: false
                Layout.preferredWidth: 288
                Layout.preferredHeight: 288
                Layout.alignment: Qt.AlignHCenter
            }
            TextField {
                id: pairField
                visible: pairDialog.tailnet
                Layout.fillWidth: true
                text: backend.pairAddress
                placeholderText: "https://pc.tail1234.ts.net:7297"
                onEditingFinished: {
                    if (text !== backend.pairAddress)
                        backend.setPairAddress(text)
                    text = Qt.binding(() => backend.pairAddress)
                }
            }
            Label {
                visible: pairDialog.tailnet
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                opacity: 0.7
                text: backend.pairingQr.length > 0
                      ? qsTr("In Rex for iOS, tap Pair via QR Code and scan this. The device must be on the same Tailscale network.")
                      : qsTr("This machine's server isn't on Tailscale itself. Enter the address other devices reach it at, such as its login server's.")
            }

            RowLayout {
                Button {
                    flat: true
                    text: pairDialog.tailnet ? qsTr("Use a Pairing Link") : qsTr("Use the Tailscale Address")
                    onClicked: pairDialog.tailnet = !pairDialog.tailnet
                }
                Item { Layout.fillWidth: true }
                Button {
                    flat: true
                    visible: !pairDialog.tailnet && (pairDialog.p.qr ?? "").length > 0 && !pairDialog.p.request
                    text: qsTr("Copy Link")
                    onClicked: backend.copyPairingLink()
                }
                Button {
                    flat: true
                    visible: !pairDialog.tailnet && (pairDialog.p.problem ?? "").length > 0
                    text: qsTr("New Link")
                    onClicked: backend.openPairing()
                }
                Button { flat: true; text: qsTr("Done"); onClicked: pairDialog.close() }
            }
        }
    }

    // Adds a Rex server on another machine, after checking it answers.
    Dialog {
        id: addHost
        property bool testing: false
        property string problem: ""
        function begin() { hostName.text = ""; hostAddress.text = ""; problem = ""; testing = false; open(); hostName.forceActiveFocus() }
        function submit() { if (testing) return; problem = ""; testing = true; backend.addRemoteHost(hostName.text, hostAddress.text) }
        title: qsTr("Add Remote Host")
        anchors.centerIn: Overlay.overlay
        width: 460
        modal: true
        Overlay.modal: Rectangle { color: "#99000000" }
        closePolicy: testing ? Popup.NoAutoClose : Popup.CloseOnEscape | Popup.CloseOnPressOutside

        Connections {
            target: backend
            function onHostAddFinished(ok, message) {
                addHost.testing = false
                if (ok) addHost.close()
                else addHost.problem = message
            }
        }

        ColumnLayout {
            anchors.fill: parent
            spacing: 6
            TextField {
                id: hostName
                Layout.fillWidth: true
                placeholderText: qsTr("Name, such as m5")
                enabled: !addHost.testing
                onAccepted: hostAddress.forceActiveFocus()
            }
            TextField {
                id: hostAddress
                Layout.fillWidth: true
                placeholderText: qsTr("Address, such as https://mac.tail1234.ts.net or ssh://pc")
                enabled: !addHost.testing
                onAccepted: addHost.submit()
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                font.pixelSize: 12
                opacity: 0.6
                text: qsTr("A Rex server on your tailnet: its https:// address or just the host name. Or ssh://[user@]host, if ssh logs in there without a password.")
            }
            Label {
                Layout.fillWidth: true
                visible: addHost.problem.length > 0
                wrapMode: Text.Wrap
                text: addHost.problem
                color: theme.red
            }
        }

        footer: DialogButtonBox {
            Button {
                text: addHost.testing ? qsTr("Connecting…") : qsTr("Add")
                enabled: !addHost.testing && hostName.text.trim().length > 0 && hostAddress.text.trim().length > 0
                onClicked: addHost.submit()
                BusyIndicator {
                    anchors.left: parent.left
                    anchors.verticalCenter: parent.verticalCenter
                    width: 20; height: 20
                    running: addHost.testing
                    visible: running
                }
            }
            Button {
                text: qsTr("Cancel")
                enabled: !addHost.testing
                onClicked: addHost.close()
            }
        }
    }

    // Every shortcut, as the Omarchy convention asks.
    Popup {
        id: help
        anchors.centerIn: Overlay.overlay
        width: Math.min(620, window.width - 80)
        height: Math.min(620, window.height - 80)
        modal: true
        Overlay.modal: Rectangle { color: "#99000000" }
        padding: 16
        background: Rectangle { color: Qt.lighter(theme.background, 1.2); radius: Math.min(8, theme.radius); border.color: theme.surface }
        ListView {
            anchors.fill: parent
            clip: true
            model: backend.actions.filter(a => a.shortcut.length > 0).concat([
                { title: qsTr("Go to Tab 1–9"), shortcut: "Alt+1…9" },
                { title: qsTr("Go to Session 1–9"), shortcut: "Ctrl+Shift+1…9" },
                { title: qsTr("Copy"), shortcut: "Ctrl+Shift+C" },
                { title: qsTr("Paste"), shortcut: "Ctrl+Shift+V, Shift+Insert" },
                { title: qsTr("Scroll back a page"), shortcut: "Shift+PageUp" }])
            delegate: RowLayout {
                required property var modelData
                width: ListView.view.width
                height: 28
                Label { text: modelData.title; Layout.fillWidth: true }
                Label { text: modelData.shortcut; color: Material.accent; font.family: "monospace" }
            }
        }
    }
}
