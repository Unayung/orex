#pragma once

// Everything orex shows from the Rex servers it knows: this machine's and
// the hosts in `rex hosts`, each with its sessions, plus the tabs of the
// session on screen and a terminal for each pane in its active tab.
// Terminals are made here rather than in QML, so a layout change moves and
// resizes them instead of tearing down their streams.

#include <QColor>
#include <QHash>
#include <QNetworkAccessManager>
#include <QSet>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QElapsedTimer>
#include <QTimer>
#include <QPoint>
#include <optional>
#include <QPointF>
#include <QRectF>
#include <QVariantList>
#include <functional>

#include "rexclient.h"
#include "theme.h"

class BlockStream;
class QQuickItem;
class TerminalItem;
class PaneBorder;

class Workspace : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList sessions READ sessions NOTIFY sessionsChanged)
    // Every pane on every host running an agent or reporting a status, the
    // ones that need you first. It changes when the session list does.
    Q_PROPERTY(QVariantList activity READ activity NOTIFY sessionsChanged)
    // The forwards orex opened for links to another machine's localhost:
    // id, title (what it reaches) and shortcut (where it listens here).
    Q_PROPERTY(QVariantList forwards READ forwards NOTIFY forwardsChanged)
    // Every session on every host, whatever the list filters or shows, for
    // the session switchers.
    Q_PROPERTY(QVariantList sessionChoices READ sessionChoices NOTIFY sessionsChanged)
    Q_PROPERTY(QString currentSession READ currentSession NOTIFY currentSessionChanged)
    // The key of the host the current session runs on; "local" is this machine.
    Q_PROPERTY(QString currentHost READ currentHost NOTIFY currentSessionChanged)
    Q_PROPERTY(QVariantList windows READ windows NOTIFY viewChanged)
    Q_PROPERTY(QString activeWindow READ activeWindow NOTIFY viewChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    // Floating layers of the active tab, for QML to draw their frames:
    // layer_id, title, x, y, width, height (pixels of the pane area), z, focused.
    Q_PROPERTY(QVariantList frames READ frames NOTIFY framesChanged)
    // Minimized floating layers: layer_id, title.
    Q_PROPERTY(QVariantList minimized READ minimized NOTIFY framesChanged)
    // Every visible pane's slot, for drag handles and drop targets:
    // block_id, x, y, width, height (pixels of the pane area), z, floating.
    Q_PROPERTY(QVariantList paneSlots READ paneSlots NOTIFY paneSlotsChanged)
    // Every split's divider, for dragging it: vertical (a side-by-side
    // split's line), the line's position and length, the split's extent along
    // its axis (start, size, all pixels of the pane area), z, and the two
    // blocks that name the split for session.resize_pane.
    Q_PROPERTY(QVariantList dividers READ dividers NOTIFY paneSlotsChanged)
    // Every action orex offers: id, title, shortcut. The palette lists them.
    Q_PROPERTY(QVariantList actions READ actions NOTIFY shortcutsChanged)
    // Whether pointing at a pane focuses it, without a click. Remembered.
    Q_PROPERTY(bool focusFollowsMouse READ focusFollowsMouse WRITE setFocusFollowsMouse NOTIFY focusFollowsMouseChanged)
    // The terminals' font size in points, for every pane. Remembered.
    Q_PROPERTY(qreal fontSize READ fontSize WRITE setFontSize NOTIFY fontSizeChanged)
    // Multiplier on each terminal line's height (1.0 = 100%). Remembered.
    Q_PROPERTY(qreal lineHeight READ lineHeight WRITE setLineHeight NOTIFY lineHeightChanged)
    // Desktop notifications for programs that need you or finish. Remembered.
    Q_PROPERTY(bool desktopNotifications READ desktopNotifications WRITE setDesktopNotifications NOTIFY settingsChanged)
    // Whether a selection in a pane also goes to the clipboard. Remembered.
    Q_PROPERTY(bool copyOnSelect READ copyOnSelect WRITE setCopyOnSelect NOTIFY settingsChanged)
    // Rex's cursor and text settings, for every pane (see TerminalItem::setLook).
    Q_PROPERTY(int cursorThickness READ cursorThickness WRITE setCursorThickness NOTIFY settingsChanged)
    Q_PROPERTY(bool roundCursor READ roundCursor WRITE setRoundCursor NOTIFY settingsChanged)
    Q_PROPERTY(bool boldIsBright READ boldIsBright WRITE setBoldIsBright NOTIFY settingsChanged)
    // Where new sessions on this machine start; empty, where the pane in
    // front is. ~ is the home folder.
    Q_PROPERTY(QString newSessionFolder READ newSessionFolder WRITE setNewSessionFolder NOTIFY settingsChanged)
    // Whether orex starts with the desktop, through an XDG autostart entry.
    Q_PROPERTY(bool openAtLogin READ openAtLogin WRITE setOpenAtLogin NOTIFY settingsChanged)
    // For the settings panel: the other machines (key, label, endpoint,
    // connected, problem), and the muted sessions (key, label, host_label).
    // Rex's "Prefer generated titles": name tabs and panes after the running
    // program and its directory rather than the title a shell sets.
    Q_PROPERTY(bool preferGeneratedTitles READ preferGeneratedTitles WRITE setPreferGeneratedTitles NOTIFY settingsChanged)
    // The list's tab filter and its Activity view (only tabs whose program
    // reports a status), as in Rex's sidebar.
    Q_PROPERTY(QString sidebarFilter READ sidebarFilter WRITE setSidebarFilter NOTIFY sessionsChanged)
    Q_PROPERTY(bool activityOnly READ activityOnly WRITE setActivityOnly NOTIFY sessionsChanged)
    // Activity grouped by session instead of by priority, and with idle programs.
    Q_PROPERTY(bool activityBySession READ activityBySession WRITE setActivityBySession NOTIFY sessionsChanged)
    Q_PROPERTY(bool activityIdle READ activityIdle WRITE setActivityIdle NOTIFY sessionsChanged)
    Q_PROPERTY(bool scrollMessages READ scrollMessages WRITE setScrollMessages NOTIFY settingsChanged)
    // Rex's "Closing last tab": keep a session whose last tab closes, with
    // no tabs, instead of closing it. Remembered.
    Q_PROPERTY(bool keepEmptySessions READ keepEmptySessions WRITE setKeepEmptySessions NOTIFY settingsChanged)
    // How long a closed pane, tab, or session can be reopened, in seconds
    // (Rex allows up to 600); 0 closes at once. Remembered.
    Q_PROPERTY(int undoSeconds READ undoSeconds WRITE setUndoSeconds NOTIFY settingsChanged)
    // The address another device adds to reach this machine's server, the
    // way `rex server tailscale pair` shows it: the one given with
    // setPairAddress, such as a login server's, or else the server's own
    // Tailscale address. Empty when neither is known.
    Q_PROPERTY(QString pairAddress READ pairAddress NOTIFY pairingChanged)
    // pairAddress as a QR code image for Rex for iOS's Pair via QR Code, a
    // data URL. Empty with no address.
    Q_PROPERTY(QString pairingQr READ pairingQr NOTIFY pairingChanged)
    // Pairing a device through a pairing link, as `rex pair` does, on this
    // machine's server: busy while the link comes, then qr (the link as a QR
    // code data URL); request (device_id, name, code) while a device waits
    // for an answer; paired (its name) once allowed; or problem.
    Q_PROPERTY(QVariantMap pairing READ pairing NOTIFY pairingChanged)
    // The overview: the tabs and sessions pinned to it, from any host, each on a card
    // with one of its panes, live. It covers the panes while on.
    Q_PROPERTY(bool overview READ overview WRITE setOverview NOTIFY overviewChanged)
    // The pinned tabs' and sessions' IDs, in the order they were pinned. Remembered.
    Q_PROPERTY(QStringList pinned READ pinned NOTIFY pinnedChanged)
    // What each pinned tab's or session's card shows, by its ID: label, host_label
    // (where it is), session_id, tab (whether it's one), status (its most
    // urgent pane's), panes (block_id, title, icon, status, msg), front (the
    // pane it has in front), away (its machine is out of reach just now), and
    // problem, set when it can't be shown. Kept up only while the overview is on.
    Q_PROPERTY(QVariantMap overviewCards READ overviewCards NOTIFY overviewCardsChanged)
    // Where each card goes, and the borders between them to drag, in the same
    // form as paneSlots and dividers, with the pin's ID for block_id. An even
    // grid, until you move or resize a card; then that's remembered.
    Q_PROPERTY(QVariantList cardSlots READ cardSlots NOTIFY cardSlotsChanged)
    Q_PROPERTY(QVariantList cardDividers READ cardDividers NOTIFY cardSlotsChanged)
    Q_PROPERTY(QVariantList remoteHosts READ remoteHosts NOTIFY sessionsChanged)
    Q_PROPERTY(QVariantList mutedSessions READ mutedSessions NOTIFY sessionsChanged)

public:
    explicit Workspace(Theme *theme, QObject *parent = nullptr);
    ~Workspace() override;

    QVariantList sessions() const { return m_sessions; }
    QVariantList activity() const;
    QVariantList forwards() const;
    // Closes one of forwards(), by its id.
    Q_INVOKABLE void closeForward(const QString &id);
    QVariantList sessionChoices() const;
    QString currentSession() const { return m_sessionId; }
    QString currentHost() const { return m_host ? m_host->key : QString(); }
    QVariantList windows() const;
    QString activeWindow() const { return m_view.value("active_window_id").toString(); }
    QString status() const { return m_status; }
    QVariantList frames() const { return m_frames; }
    QVariantList minimized() const { return m_minimized; }
    QVariantList paneSlots() const { return m_paneSlots; }
    QVariantList dividers() const { return m_dividers; }
    QVariantList actions() const;
    bool focusFollowsMouse() const { return m_focusFollowsMouse; }
    qreal fontSize() const { return m_fontSize; }
    qreal lineHeight() const { return m_lineHeight; }
    bool desktopNotifications() const { return m_desktopNotifications; }
    void setDesktopNotifications(bool on);
    bool preferGeneratedTitles() const { return m_preferGenerated; }
    void setPreferGeneratedTitles(bool on);
    QString sidebarFilter() const { return m_sidebarFilter; }
    void setSidebarFilter(const QString &text);
    bool activityOnly() const { return m_activityOnly; }
    void setActivityOnly(bool on);
    bool activityBySession() const { return m_activityBySession; }
    void setActivityBySession(bool on);
    bool activityIdle() const { return m_activityIdle; }
    void setActivityIdle(bool on);
    bool scrollMessages() const { return m_scrollMessages; }
    void setScrollMessages(bool on);
    bool copyOnSelect() const { return m_copyOnSelect; }
    void setCopyOnSelect(bool on);
    int cursorThickness() const { return m_cursorThickness; }
    void setCursorThickness(int pixels);
    bool roundCursor() const { return m_roundCursor; }
    void setRoundCursor(bool on);
    bool boldIsBright() const { return m_boldIsBright; }
    void setBoldIsBright(bool on);
    QString newSessionFolder() const { return m_newSessionFolder; }
    void setNewSessionFolder(const QString &folder);
    bool openAtLogin() const;
    void setOpenAtLogin(bool on);
    // A new tab in a folder of this machine, as `rex app DIR` asks: in the
    // session on screen if it is on this machine, else in a new session.
    void openFolder(const QString &dir);
    bool keepEmptySessions() const { return m_keepEmpty; }
    void setKeepEmptySessions(bool on);
    int undoSeconds() const { return m_undoSecs; }
    void setUndoSeconds(int seconds);
    QString pairAddress() const;
    QString pairingQr() const { return m_pairingQr; }
    // Asks the server for its Tailscale address again.
    Q_INVOKABLE void refreshPairing();
    // Remembers the address to show; empty goes back to the server's own.
    Q_INVOKABLE void setPairAddress(const QString &address);
    QVariantMap pairing() const { return m_pairing; }
    // Opens the pairing window for five minutes with a new link, and
    // watches for a device asking until it's closed.
    Q_INVOKABLE void openPairing();
    // Pairs the device that asked, or turns it away.
    Q_INVOKABLE void answerPairing(bool allow);
    // Stops new devices from asking; paired ones stay paired.
    Q_INVOKABLE void closePairing();
    // For a device that can't scan the code.
    Q_INVOKABLE void copyPairingLink();
    // Hangs up on a remote host and stops reconnecting to it, or connects
    // again. Remembered across restarts, as Rex's Disconnect is.
    Q_INVOKABLE void setHostConnected(const QString &hostKey, bool connected);
    QVariantList remoteHosts() const;
    QVariantList mutedSessions() const;
    bool overview() const { return m_overview; }
    void setOverview(bool on);
    QStringList pinned() const { return m_pinned; }
    QVariantMap overviewCards() const { return m_overviewCards; }
    // Pins a tab or session to the overview, or takes it off.
    Q_INVOKABLE void togglePinned(const QString &id);
    QVariantList cardSlots() const { return m_cardSlots; }
    QVariantList cardDividers() const { return m_cardDividers; }
    // What dropPane and resizeSplit do for panes, for cards.
    Q_INVOKABLE void dropCard(const QString &pin, const QString &target, const QString &zone);
    Q_INVOKABLE void resizeCards(const QString &before, const QString &after, qreal ratio);
    // Runs a pane.move or pane.resize action on a card.
    Q_INVOKABLE void arrangeCard(const QString &pin, const QString &action);
    // The card next to one, in a direction; empty at the edge.
    Q_INVOKABLE QString cardNeighbor(const QString &pin, const QString &direction) const;
    // Connects an overview card's terminal to a pane, to show it and type in
    // it. The pane takes the card's size, by the same rules as in a tab.
    Q_INVOKABLE void watchPane(QQuickItem *terminal, const QString &sessionId, const QString &blockId);
    // Removes a host from this machine's host list, as `rex hosts remove`.
    Q_INVOKABLE void removeRemoteHost(const QString &hostKey);
    // Unmutes by the key mutedSessions gives, for sessions not listed now.
    Q_INVOKABLE void unmute(const QString &key);
    void setFontSize(qreal points);
    void setLineHeight(qreal factor);
    void setFocusFollowsMouse(bool on);

    // Connects, then shows the session whose label or ID suffix is
    // `wanted`, or the first session.
    void start(const QString &wanted);
    // The QML item the panes are laid out in.
    Q_INVOKABLE void setPaneArea(QQuickItem *area);

    Q_INVOKABLE void selectSession(QString sessionId);
    // Shows a session and focuses one of its panes, in whichever tab it is.
    Q_INVOKABLE void focusPane(const QString &sessionId, const QString &blockId);
    // Turns a session's desktop notifications off or back on. Remembered.
    Q_INVOKABLE void toggleMute(const QString &hostKey, const QString &sessionId);
    // The same for one pane, and whether a pane (or its session) is muted.
    Q_INVOKABLE void togglePaneMute(const QString &blockId);
    Q_INVOKABLE bool isPaneMuted(const QString &blockId) const;
    // Renames a session, or one of its tabs when windowId is set, on
    // whichever host has it, so the list can rename what isn't showing.
    Q_INVOKABLE void rename(const QString &sessionId, const QString &windowId, const QString &label);
    // Shows a session with one of its tabs in front.
    Q_INVOKABLE void focusTab(const QString &sessionId, const QString &windowId);
    Q_INVOKABLE void selectWindow(const QString &windowId);
    Q_INVOKABLE void stepWindow(int delta);
    Q_INVOKABLE void stepSession(int delta);
    // New session on a host ("" = the one on screen), new tab in a session,
    // and closes a person can take back with undoClose() for a while.
    Q_INVOKABLE void newSession(const QString &hostKey, const QString &label = QString());
    Q_INVOKABLE void newTab(const QString &sessionId);
    Q_INVOKABLE void closeTab(const QString &sessionId, const QString &windowId);
    Q_INVOKABLE void closeSession(const QString &sessionId);
    Q_INVOKABLE void undoClose();
    // Binds an action to keys (portable text, such as "Ctrl+Shift+T"; empty
    // unbinds it). Returns the title of an action that had those keys, now unbound.
    Q_INVOKABLE QString setShortcut(const QString &id, const QString &shortcut);
    Q_INVOKABLE void resetShortcuts();
    // A key press as shortcut text, or empty for a modifier pressed alone.
    Q_INVOKABLE QString keySequence(int key, int modifiers) const;
    // Folds or unfolds a session's tabs in the list; orex remembers it.
    Q_INVOKABLE void toggleCollapsed(const QString &hostKey, const QString &sessionId);
    // Gives every pane back to Rex, so other clients size them again.
    Q_INVOKABLE void shutdown();

    // Runs one of `actions` by id. `arg` is the tab number for tab.goto and
    // the new name for the rename actions.
    Q_INVOKABLE void perform(const QString &id, const QVariant &arg = {});
    // The same, for a given pane rather than the focused one: the pane a
    // context menu was opened on. Also "pane.copy" and "pane.paste".
    Q_INVOKABLE void performOnPane(const QString &blockId, const QString &id);
    // Moves a floating layer so its top-left corner is at x, y (pixels of the
    // pane area), keeping its size.
    Q_INVOKABLE void moveLayer(const QString &layerId, qreal x, qreal y);
    // Moves a floating layer's panes along with its frame while it's being
    // dragged, before the server hears about it. x, y as for moveLayer.
    Q_INVOKABLE void dragLayer(const QString &layerId, qreal x, qreal y);
    Q_INVOKABLE void raiseLayer(const QString &layerId);
    // Puts every pane of a floating layer back into the layout.
    Q_INVOKABLE void dockLayer(const QString &layerId);
    // Drops pane `blockId` on `targetId`: "left", "right", "up" or "down"
    // splits the target and puts the pane on that side; "center" swaps them.
    // A pane's terminal, so QML can take a picture of it for a drag.
    Q_INVOKABLE QQuickItem *paneItem(const QString &blockId) const;
    Q_INVOKABLE void dropPane(const QString &blockId, const QString &targetId, const QString &zone);
    // Drops another tab of this session on pane `targetId`, on a side as
    // dropPane does: its panes join the tab on screen, and it closes.
    Q_INVOKABLE void dropTab(const QString &windowId, const QString &targetId, const QString &zone);
    // Takes pane `blockId` out of its tab into a new tab of its own.
    Q_INVOKABLE void paneToTab(const QString &blockId);
    // Moves the border of the split between `beforeBlock` and `afterBlock`
    // so the before side gets `ratio` of the space.
    // Connects to `address` once to check it's a Rex server you can use,
    // then adds it to this machine's host list, the one `rex hosts` shows.
    // The answer comes back as hostAddFinished.
    Q_INVOKABLE void addRemoteHost(const QString &label, const QString &address);
    Q_INVOKABLE void resizeSplit(const QString &beforeBlock, const QString &afterBlock, bool sideBySide, qreal ratio);
    // Where else a pane's menu can open a new pane: the session's server
    // and the hosts it knows, but not where that pane runs. Each has an id
    // ("" for the session's server itself) and a label.
    Q_INVOKABLE QVariantList paneHosts(const QString &blockId) const;
    // Runs a split or tab.new action for a pane, with the new pane on a host
    // from paneHosts().
    Q_INVOKABLE void openOnHost(const QString &blockId, const QString &id, const QString &host);
    // Whether the session's server has a file browser for pane.file_browser.
    Q_INVOKABLE bool hasFileBrowser() const { return m_host && m_host->rex->revision() >= 52; }
    // Stops one of a pane's uploads, by the id its slot's uploads give.
    Q_INVOKABLE void cancelUpload(const QString &blockId, int id);
    Q_INVOKABLE void setLayerMinimized(const QString &layerId, bool minimized);

signals:
    void forwardsChanged();
    void sessionsChanged();
    void currentSessionChanged();
    void viewChanged();
    void statusChanged();
    void framesChanged();
    void paneSlotsChanged();
    // A pane was zoomed or unzoomed in the tab on screen: the rectangles (pixels
    // of the pane area) it moves between, for the animation.
    void paneZoomed(const QString &blockId, const QRectF &from, const QRectF &to, bool in);
    void focusFollowsMouseChanged();
    void fontSizeChanged();
    void lineHeightChanged();
    void settingsChanged();
    void hostAddFinished(bool ok, const QString &message);
    // A right click on a pane: where (pixels of the pane area), and what the
    // menu should offer.
    void paneMenuRequested(const QString &blockId, qreal x, qreal y, bool hasSelection, bool floating, bool zoomed);
    // A file path under the pointer, at a point in the pane area: its name, and
    // for an image, a file URL to show it from (empty otherwise).
    void pathPreview(const QString &name, const QString &image, bool shift, qreal x, qreal y);
    void pathPreviewHidden();
    // Something was closed that undoClose() can bring back for undoSeconds.
    void closedForUndo(const QString &message);
    void shortcutsChanged();
    void pairingChanged();
    void overviewChanged();
    void pinnedChanged();
    void overviewCardsChanged();
    void cardSlotsChanged();

private:
    struct Host {
        QString key;      // "local", or the host's ID in the host list
        QString label;
        QString endpoint;
        RexClient *rex;
        QTimer *retry;
        QVariantList sessions;
        QString problem;  // why it has no sessions to show, or empty
        bool paused = false;  // disconnected on purpose: no reconnecting
        // Every session's view, for the panes the sidebar lists under it.
        QHash<QString, QJsonObject> views;
        // This server's own host list (hosts.list), by ID: what a block's
        // "host" names when the block runs on another machine.
        QHash<QString, QJsonObject> peers;
        bool listed = false;  // its sessions have been read since it connected
    };

    struct Pane {
        // The pane area owns the item, and QML may delete it first when
        // the window closes, so hold it weakly.
        QPointer<TerminalItem> terminal;
        QPointer<PaneBorder> border;
        BlockStream *stream = nullptr;
        bool started = false;  // streaming, rather than new or lent to an overview card
    };

    Host *addHost(const QString &key, const QString &label, const QString &endpoint);
    // Drops what a connection had: its sessions and, if it's the host on
    // screen, the panes and streams, remembering the session to come back to.
    void forgetHost(Host *host);
    // Another client, such as `rex open`, asks orex to do one of its actions.
    void performRequested(Host *host, const QJsonObject &request);
    // Opens a link a block's program gave. A link to localhost on another
    // machine opens through a forward to the machine the block runs on.
    void openLink(Host *host, const QString &sessionId, const QString &blockId, const QUrl &url);
    // Back to the pane focused before this one, in any tab or session of the
    // host on screen, or forward again.
    void navigate(bool back);
    QString m_navBlock;     // where the last step landed, and when
    qint64 m_navAt = 0;
    qint64 m_navCursor = -1;  // the server's place in the history, to step on from
    QList<QPair<QString, QString>> m_forward;  // session, block of each step back
    QString m_tailnetUrl;  // the server's built-in Tailscale address
    QString m_pairingQr;
    void updatePairing();
    QVariantMap m_pairing;
    QString m_pairLink;  // holds a one-time token: never logged or saved
    QTimer m_pairPoll;   // no event says a device asked, so server.status every second
    bool m_keepEmpty = false;
    int m_undoSecs = 60;
    void refreshHosts();
    void fetchPeers(Host *host);
    // A block's entry in its session's view, from the session on screen or
    // the views the sidebar keeps; empty if orex hasn't seen it.
    QJsonObject blockInfo(const Host *host, const QString &sessionId, const QString &blockId) const;
    // The host-list record of the machine a block runs on, when that isn't
    // its session's server (`rex split --host`); empty otherwise.
    QJsonObject blockHost(const Host *host, const QString &sessionId, const QString &blockId) const;
    // Whether orex can draw the block: its ui lists a terminal, or the
    // server is too old to say.
    bool drawable(const Host *host, const QJsonObject &block) const;
    // Whether a block runs on this machine, so it shares its files and its
    // localhost: its host_id is the local server's.
    bool runsHere(const Host *host, const QString &sessionId, const QString &blockId) const;
    // Files and folders dropped (or an image pasted) on a pane or an
    // overview card: handed to its block, as much as it takes.
    void dropFiles(BlockStream *stream, const Host *host, const QString &sessionId, const QStringList &paths, QPoint cell);
    // Asks a drag source what's under a press, for its pane to drag out.
    void offerDrag(const QString &blockId, QPoint cell);
    // Items dragged out of one pane, dropped on another.
    void dropItems(const QString &blockId, const QByteArray &offer, QPoint cell);
    QString m_localHostId;
    void setSessions(Host *host, const QJsonArray &sessions);
    void rebuildSessions();
    void pickSession(Host *host);
    // selectSession for when nobody asked, as after a reconnect: it leaves
    // the overview up.
    void showSession(QString sessionId);
    void rebuildOverview();
    // The session a pin is, or its tab is in: empty for a tab not found.
    QString sessionOfPin(const QString &id) const;
    QSet<QString> pinnedSessions() const;
    // Lets go of a session the overview attached to, unless it's on screen.
    void detachPinned(const QString &sessionId);
    bool m_overview = false;
    QStringList m_pinned;
    // Each pin's label, host, and host_label as last seen, for its card
    // while its machine is away.
    QVariantMap m_pinnedNames;
    QVariantMap m_overviewCards;
    QList<QPointer<BlockStream>> m_watches;
    // Ends a card's stream. A pane of the session on screen stays ours.
    void finishWatch(BlockStream *stream);
    void layoutCards();
    // The cards' layout tree, as Rex's own layouts: the one you made, or the
    // grid.
    QJsonObject cardLayout() const;
    void setCardLayout(const QJsonObject &layout);
    QJsonObject m_cardLayout;  // the one you made, if any
    QVariantList m_cardSlots, m_cardDividers;
    QList<QPair<QString, QRectF>> m_placedCards;  // as m_placed
    // The pane being typed into on an overview card, if any.
    QString cardInUse() const;
    bool onCard(const QString &blockId) const;
    // Whether you can see a pane now: in its tab or on an overview card, in
    // an orex that's the active window.
    bool onScreen(const QString &blockId) const;
    Host *hostOf(const QString &sessionId) const;
    // The host with that key, or the first one.
    Host *hostByKey(const QString &key) const;
    QColor quietLine() const;
    // What each pane runs, for the titles Rex generates: the foreground
    // process and its directory, and what the program reports (OSC 7501).
    struct Program { QString process, cwd, app, msg, updated; };
    QHash<QString, Program> m_programs;
    bool m_preferGenerated = true;
    QString m_sidebarFilter;
    bool m_activityOnly = false;
    bool m_activityBySession = false;
    bool m_activityIdle = false;
    bool m_scrollMessages = true;
    // Finished programs you've visited: block -> the report's updated_at.
    // ponytail: never pruned; entries are tiny, prune if it ever grows large.
    QHash<QString, QString> m_seen;
    void markSeen();
    // A program's status as the list shows it: done or error you've seen is idle.
    QString statusOf(const QString &blockId) const;
    QSet<QString> m_collapsed;  // "host/session" keys
    QString programName(const QString &blockId) const;
    QString shortDir(const Host *host, const QString &blockId) const;
    // A pane's title, Rex's way: program and directory, or the shell's title.
    QString paneTitle(const Host *host, const QString &blockId) const;
    // A tab's title: its own label if someone set one, else what a blocked
    // program asks, else its focused pane's title.
    QString tabTitle(const Host *host, const QJsonObject &window) const;
    static bool hasDefaultLabel(const QJsonObject &window);
    // The title in two parts: what to show plainly, and a directory to dim.
    QStringList tabTitleParts(const Host *host, const QJsonObject &window) const;
    // A pane's program, directory, title, or status changed: redraw names.
    void programChanged(Host *host, const QString &blockId);
    // A pane header's two parts: the program in bold, its directory dimmed;
    // or the shell's title alone.
    QString headerName(const QString &blockId, const QString &title) const;
    QString headerDetail(const QString &blockId) const;
    Host *m_undoHost = nullptr;  // where the newest undoable close happened
    void onEvent(Host *host, const QJsonObject &event);
    void refreshSessions(Host *host);
    // Fetches one session's view for the sidebar, and the titles of panes
    // it hasn't seen yet.
    void fetchSessionView(Host *host, const QString &sessionId);
    void fetchAgent(Host *host, const QString &sessionId, const QString &blockId);
    // Changes one field of a pane's entry in paneSlots, such as its title.
    void updatePaneSlot(const QString &blockId, const QString &key, const QVariant &value);
    // An image URL for an agent's icon, or empty.
    static QString agentIcon(const QString &agent);
    void fetchView();
    void applyView(const QJsonObject &view);
    void layoutPanes();
    QJsonObject activeWindowObject() const;
    QString focusedBlock() const;
    QJsonObject layerOf(const QString &blockId) const;
    // The pane next to `blockId` in a direction, from the last layout.
    QString neighbor(const QString &blockId, const QString &direction) const;
    // Calls `then` with a new shell block's layout node, started in the
    // focused pane's directory, the way a new tab or split opens in Rex.app.
    void withNewShell(std::function<void(const QJsonObject &layout)> then,
                      const QString &flavor = "com.superlogical.terminal.shell");
    // Moves a floating layer's panes into a new tab's layout, in place of
    // `window`, then calls `then`. For tabs whose layout is empty.
    void rebuildAsLayout(const QJsonObject &window, const QJsonObject &layer, std::function<void()> then);
    void closePane(const QString &blockId);
    void closeAllPanes();
    void setStatus(const QString &status);
    // A pane's program status changed: redraw what shows it, and tell the
    // desktop when it needs you and you aren't looking.
    void programStatusChanged(Host *host, const QString &blockId, const QString &before, const QString &now);
    // Draws a pane's border for its focus and its program's status.
    void styleBorder(const QString &blockId);
    // A desktop notification about a pane, unless you're looking at it or
    // its session is muted. The title gets the session's name after it.
    void notify(Host *host, const QString &blockId, const QString &heading, const QString &body, bool urgent);
    void clipboardWritten(Host *host, const QString &sessionId, const QString &blockId, const QJsonObject &copy);
    // Opens a file a pane's program printed the path of: in a new pane beside
    // it, or fetched and opened with the desktop's app.
    void openPath(const QString &blockId, const QString &path, bool inApp);
    void openInApp(BlockStream *stream, const QString &path);
    // Shows a status for a few seconds, for errors of single actions.
    void flashStatus(const QString &status);

    Theme *m_theme;
    QList<Host *> m_hosts;    // this machine first
    Host *m_host = nullptr;   // the host of the session on screen
    RexClient *m_rex = nullptr; // m_host's control connection
    QString m_wanted;
    QVariantList m_sessions;
    QString m_sessionId;
    QStringList m_recent; // sessions shown, most recent first
    QJsonObject m_view;
    qint64 m_revision = -1;
    bool m_fetching = false;
    bool m_refetch = false;
    QPointer<QQuickItem> m_area;
    QString m_zoomWindow, m_zoomBlock;  // the last layout's tab and zoomed pane
    QHash<QString, Pane> m_panes;
    QString m_status;
    QVariantList m_frames, m_minimized, m_paneSlots, m_dividers;
    // What each pane's program says: its title, and its status from OSC 7501
    // (idle, working, done, blocked), by block ID.
    QHash<QString, QString> m_titles, m_programStatus;
    QHash<QString, QVariantMap> m_progress; // OSC 9;4 reports, by block
    QSet<QString> m_bells;                  // panes that rang while you weren't looking
    QHash<QString, qint64> m_clickedAt;     // when orex last sent a click to each block
    // The file path the pointer rests on, shown once it has stayed a moment.
    QTimer m_previewTimer;
    QString m_previewBlock;
    QString m_previewPath;
    QPointF m_previewAt;
    void showPathPreview();
    // Which coding agent runs in front in each pane (claude, hermes, codex…),
    // by block ID; empty for anything else.
    QHash<QString, QString> m_agents;
    bool m_focusFollowsMouse = false;
    qreal m_fontSize = 12;
    qreal m_lineHeight = 1.0;
    bool m_desktopNotifications = true;
    bool m_copyOnSelect = true;
    int m_cursorThickness = 0;
    bool m_roundCursor = false;
    bool m_boldIsBright = false;
    QString m_newSessionFolder;
    QString m_pendingFolder;  // waits for this machine's session list
    // Panes another client has, such as the Mac app or orex on another
    // computer: they have its size until you use this orex (see eventFilter).
    QSet<QString> m_lent;
    void takeBack();     // claims the visible ones
    bool inUse() const;  // whether someone used this orex just now
    QElapsedTimer m_lastUse, m_lastMove;
    QPointF m_movedFrom;
    bool eventFilter(QObject *watched, QEvent *event) override;
    bool m_localListed = false;
    void applyLook();  // the cursor and bold settings, to every pane
    // A pane to focus once the session being selected is attached.
    QString m_pendingFocus;
    QString m_pendingTab;
    // The pane an action from a context menu acts on, while it runs.
    QString m_actionTarget;
    std::optional<QString> m_newShellHost;  // set by openOnHost for its one action
    // Sessions and panes whose notifications are off, by session or block ID.
    // irex-push keeps the shared list, so irex and orex mute the same things;
    // this is its copy, and the whole list when irex-push isn't running.
    QSet<QString> m_muted;
    QNetworkAccessManager *m_net = nullptr;
    QTimer m_muteSync;
    void setMuted(const QString &id, bool muted);
    void saveMuted();
    void syncMutes();
    void sendMute(const QString &id, bool muted);
    // Each floating layer's frame position and its panes' positions as last
    // laid out, so a drag can move them by the same offset.
    struct DraggedLayer { QPointF frame; QList<QPair<QString, QPointF>> panes; };
    QHash<QString, DraggedLayer> m_layerPanes;
    // Blocks of the active tab as drawn, with rects in window fractions.
    QString m_openedBlock; // the pane the last clicked path opened in
    QList<QPair<QString, QRectF>> m_placed;
    QHash<QString, QPair<qreal, qint64>> m_lastResize;  // a split's last asked ratio, and when
    QHash<QString, QUrl> m_forwards;  // host and port on another machine: where its forward listens here
};
