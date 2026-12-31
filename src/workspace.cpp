#include "workspace.h"

#include <QBuffer>
#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QImage>
#include <QColor>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeySequence>
#include <QNetworkReply>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QSysInfo>
#include <QUuid>
#include <QRectF>
#include <QRegularExpression>
#include <QUrl>
#include <memory>
#include <optional>
#include <qrencode.h>

#include "blockstream.h"
#include "paneborder.h"
#include "terminalitem.h"

// Space between split panes. Edges against the window or a floating frame
// get none, so the panes still use the whole area.
static constexpr qreal kGap = 8;  // Main.qml's gutter
// Each pane's border, inside its slot, and the space between the border
// and the text.
static constexpr qreal kBorder = 1;
static constexpr qreal kPadding = 8;
// The title bar at the top of every pane: the agent's icon and the title its
// program set. It also leaves room for the drag handle on the top edge.
static constexpr qreal kHeader = 32;
// A floating layer's border, and the title bar it's dragged by.
static constexpr qreal kFrame = 6;
static constexpr qreal kTitleBar = 30;

// Snaps a rect's edges to whole pixels. A terminal drawn at a fractional
// position is resampled when it's composited, which blurs every glyph.
static QRectF snapped(const QRectF &r) {
    const qreal left = qRound(r.left()), top = qRound(r.top());
    return QRectF(left, top, qRound(r.right()) - left, qRound(r.bottom()) - top);
}

// `px` minus half a gap on each edge that faces another pane. `local` is the
// same rect as fractions of its container, which tells inner edges apart.
static QRectF withGaps(const QRectF &px, const QRectF &local) {
    const qreal left = local.left() > 0.001 ? kGap / 2 : 0, top = local.top() > 0.001 ? kGap / 2 : 0;
    const qreal right = local.right() < 0.999 ? kGap / 2 : 0, bottom = local.bottom() < 0.999 ? kGap / 2 : 0;
    return px.adjusted(left, top, -right, -bottom);
}

// A layout tree's first block, which names a side of a split.
static QString firstBlock(const QJsonObject &node) {
    if (node.contains("block_id"))
        return node.value("block_id").toString();
    return firstBlock(node.value("split").toObject().value("before").toObject());
}

struct Split { QRectF rect; bool sideBySide; qreal ratio; QString before, after; };

// Every split of a layout tree, with its rect as fractions of the window.
static void collectSplits(const QJsonObject &node, QList<Split> &out) {
    if (!node.contains("split"))
        return;
    const QJsonObject split = node.value("split").toObject();
    const QJsonArray r = node.value("rect").toArray();
    out.append({QRectF(r.at(0).toDouble(), r.at(1).toDouble(), r.at(2).toDouble(), r.at(3).toDouble()),
                split.value("direction").toString() != "vertical", split.value("ratio").toDouble(0.5),
                firstBlock(split.value("before").toObject()), firstBlock(split.value("after").toObject())});
    collectSplits(split.value("before").toObject(), out);
    collectSplits(split.value("after").toObject(), out);
}

// The blocks of a layout tree with their rects, as fractions of the window.
void collectBlocks(const QJsonObject &node, QList<QPair<QString, QRectF>> &out) {
    // An empty layer's layout is null, for example the tiled layer after its
    // only pane was floated. Without this check the walk never ends.
    if (!node.contains("block_id") && !node.contains("split"))
        return;
    if (node.contains("block_id")) {
        const QJsonArray r = node.value("rect").toArray();
        out.append({node.value("block_id").toString(),
                    QRectF(r.at(0).toDouble(), r.at(1).toDouble(), r.at(2).toDouble(), r.at(3).toDouble())});
        return;
    }
    const QJsonObject split = node.value("split").toObject();
    collectBlocks(split.value("before").toObject(), out);
    collectBlocks(split.value("after").toObject(), out);
}

// The dividers of a layout in pixels: `toPx` maps window fractions into the
// layer's area, which differs for floating layers.
static void addDividers(QVariantList &dividers, const QJsonObject &layout, const std::function<QRectF(const QRectF &)> &toPx, qreal z) {
    QList<Split> splits;
    collectSplits(layout, splits);
    for (const Split &sp : std::as_const(splits)) {
        const QRectF px = toPx(sp.rect);
        const qreal at = sp.sideBySide ? px.x() + px.width() * sp.ratio : px.y() + px.height() * sp.ratio;
        dividers.append(QVariantMap{{"vertical", sp.sideBySide}, {"at", at},
                                    {"from", sp.sideBySide ? px.y() : px.x()},
                                    {"length", sp.sideBySide ? px.height() : px.width()},
                                    {"start", sp.sideBySide ? px.x() : px.y()},
                                    {"size", sp.sideBySide ? px.width() : px.height()},
                                    {"z", z}, {"before", sp.before}, {"after", sp.after}});
    }
}

// The split whose border resizing a block that way moves: the one on that
// side, or at the edge of the window the one on its other side, as in tmux.
static std::optional<Split> borderToMove(const QJsonObject &layout, const QString &block, const QString &dir) {
    const bool sideBySide = dir == "left" || dir == "right";
    const bool forward = dir == "right" || dir == "down";
    QList<QPair<QString, QRectF>> blocks;
    collectBlocks(layout, blocks);
    QRectF r;
    for (const auto &[b, rect] : std::as_const(blocks))
        if (b == block)
            r = rect;
    const qreal mid = sideBySide ? r.center().y() : r.center().x();
    const qreal ahead = sideBySide ? (forward ? r.right() : r.left()) : (forward ? r.bottom() : r.top());
    const qreal behind = sideBySide ? (forward ? r.left() : r.right()) : (forward ? r.top() : r.bottom());
    QList<Split> splits;
    collectSplits(layout, splits);
    std::optional<Split> pick;
    for (const Split &sp : std::as_const(splits)) {
        const qreal at = sideBySide ? sp.rect.x() + sp.rect.width() * sp.ratio : sp.rect.y() + sp.rect.height() * sp.ratio;
        const bool spans = sideBySide ? sp.rect.top() <= mid && mid <= sp.rect.bottom()
                                      : sp.rect.left() <= mid && mid <= sp.rect.right();
        if (sp.sideBySide != sideBySide || !spans)
            continue;
        if (qAbs(at - ahead) < 0.01)
            pick = sp;
        else if (!pick && qAbs(at - behind) < 0.01)
            pick = sp;
    }
    return pick;
}

// The overview's cards have a layout tree of orex's own, built and changed
// with these. Its leaves are pins, and it has no rects until withRects.
static QJsonObject leaf(const QString &id) { return QJsonObject{{"block_id", id}}; }

static QJsonObject splitOf(bool sideBySide, qreal ratio, const QJsonObject &before, const QJsonObject &after) {
    return QJsonObject{{"split", QJsonObject{{"direction", sideBySide ? "horizontal" : "vertical"}, {"ratio", ratio},
                                             {"before", before}, {"after", after}}}};
}

// Puts what `f` makes of its ID in place of each leaf. Where that's nothing,
// the other side of the split takes the room.
QJsonObject mapLeaves(const QJsonObject &node, const std::function<QJsonObject(const QString &)> &f) {
    if (node.contains("block_id"))
        return f(node.value("block_id").toString());
    const QJsonObject split = node.value("split").toObject();
    if (split.isEmpty())
        return {};
    const QJsonObject before = mapLeaves(split.value("before").toObject(), f);
    const QJsonObject after = mapLeaves(split.value("after").toObject(), f);
    if (before.isEmpty() || after.isEmpty())
        return before.isEmpty() ? after : before;
    return splitOf(split.value("direction").toString() != "vertical", split.value("ratio").toDouble(0.5), before, after);
}

// Moves a leaf to one side of another, or for "center" swaps the two.
QJsonObject withMoved(const QJsonObject &layout, const QString &id, const QString &target, const QString &zone) {
    if (zone == "center")
        return mapLeaves(layout, [&](const QString &l) { return leaf(l == id ? target : l == target ? id : l); });
    const bool first = zone == "left" || zone == "up";
    const QJsonObject rest = mapLeaves(layout, [&](const QString &l) { return l == id ? QJsonObject() : leaf(l); });
    return mapLeaves(rest, [&](const QString &l) {
        return l != target ? leaf(l) : splitOf(zone == "left" || zone == "right", 0.5, leaf(first ? id : l), leaf(first ? l : id));
    });
}

// Sets the ratio of the split with these leaves first on either side.
QJsonObject withRatio(const QJsonObject &node, const QString &before, const QString &after, qreal ratio) {
    if (!node.contains("split"))
        return node;
    QJsonObject split = node.value("split").toObject();
    const QJsonObject b = split.value("before").toObject(), a = split.value("after").toObject();
    if (firstBlock(b) == before && firstBlock(a) == after) {
        split.insert("ratio", ratio);
    } else {
        split.insert("before", withRatio(b, before, after, ratio));
        split.insert("after", withRatio(a, before, after, ratio));
    }
    return QJsonObject{{"split", split}};
}

QJsonObject withRects(QJsonObject node, const QRectF &r) {
    if (node.isEmpty())
        return node;
    node.insert("rect", QJsonArray{r.x(), r.y(), r.width(), r.height()});
    if (node.contains("split")) {
        QJsonObject split = node.value("split").toObject();
        const qreal ratio = split.value("ratio").toDouble(0.5);
        QRectF before = r, after = r;
        if (split.value("direction").toString() != "vertical") {
            before.setWidth(r.width() * ratio);
            after.setLeft(before.right());
        } else {
            before.setHeight(r.height() * ratio);
            after.setTop(before.bottom());
        }
        split.insert("before", withRects(split.value("before").toObject(), before));
        split.insert("after", withRects(split.value("after").toObject(), after));
        node.insert("split", split);
    }
    return node;
}

// An even grid, with as many columns as make its cells largest. A last row
// with fewer cells shares its width among them.
QJsonObject gridOf(const QStringList &ids, const QSizeF &area) {
    if (ids.isEmpty())
        return {};
    const int count = ids.size();
    int columns = 1;
    qreal best = 0;
    for (int c = 1; c <= count; ++c) {
        const qreal size = qMin(area.width() / c / 1.6, area.height() / ((count + c - 1) / c));
        if (size > best) {
            best = size;
            columns = c;
        }
    }
    const auto evenly = [](const QList<QJsonObject> &nodes, bool sideBySide) {
        QJsonObject out = nodes.last();
        for (int i = nodes.size() - 2; i >= 0; --i)
            out = splitOf(sideBySide, 1.0 / (nodes.size() - i), nodes.at(i), out);
        return out;
    };
    QList<QJsonObject> rows;
    for (int i = 0; i < count; i += columns) {
        QList<QJsonObject> row;
        for (const QString &id : ids.mid(i, columns))
            row.append(leaf(id));
        rows.append(evenly(row, true));
    }
    return evenly(rows, false);
}

Workspace::Workspace(Theme *theme, QObject *parent) : QObject(parent), m_theme(theme) {
    m_pairPoll.setInterval(1000);
    connect(&m_pairPoll, &QTimer::timeout, this, [this] {
        if (Host *local = m_hosts.value(0))
            local->rex->call("server.status", {}, [this](const QJsonObject &status, const QJsonObject &) {
                if (!m_pairPoll.isActive())
                    return;
                const QJsonObject pairing = status.value("pairing").toObject();
                const QVariantMap request = pairing.value("request").toObject().toVariantMap();
                if (request.isEmpty() && !pairing.contains("open_until")) {
                    m_pairPoll.stop();
                    m_pairing = {{"problem", tr("The pairing link expired.")}};
                } else if (request != m_pairing.value("request").toMap()) {
                    if (request.isEmpty())
                        m_pairing.remove("request");  // it gave up
                    else
                        m_pairing.insert("request", request);
                } else {
                    return;
                }
                emit pairingChanged();
            });
    });
    m_focusFollowsMouse = QSettings().value("focusFollowsMouse", false).toBool();
    m_fontSize = QSettings().value("fontSize", 12.0).toDouble();
    m_desktopNotifications = QSettings().value("desktopNotifications", true).toBool();
    m_copyOnSelect = QSettings().value("copyOnSelect", true).toBool();
    m_cursorThickness = QSettings().value("cursorThickness", 0).toInt();
    m_roundCursor = QSettings().value("roundCursor", false).toBool();
    m_boldIsBright = QSettings().value("boldIsBright", false).toBool();
    m_newSessionFolder = QSettings().value("newSessionFolder").toString();
    m_preferGenerated = QSettings().value("preferGeneratedTitles", true).toBool();
    m_activityBySession = QSettings().value("activity/bySession", false).toBool();
    m_activityIdle = QSettings().value("activity/idle", false).toBool();
    m_scrollMessages = QSettings().value("activity/scrollMessages", true).toBool();
    m_keepEmpty = QSettings().value("sessions/keepEmpty", false).toBool();
    m_pinned = QSettings().value("overview/pinned").toStringList();
    m_pinnedNames = QSettings().value("overview/names").toMap();
    m_cardLayout = QJsonDocument::fromJson(QSettings().value("overview/layout").toByteArray()).object();
    m_undoSecs = qBound(0, QSettings().value("undo/seconds", 60).toInt(), 600);
    const QVariantMap seen = QSettings().value("activity/seen").toMap();
    for (auto it = seen.cbegin(); it != seen.cend(); ++it)
        m_seen.insert(it.key(), it.value().toString());
    connect(qApp, &QGuiApplication::applicationStateChanged, this, &Workspace::markSeen);
    for (const QString &key : QSettings().value("collapsedSessions").toStringList())
        m_collapsed.insert(key);
    // Older orex kept "host key|session ID"; IDs alone are what irex-push shares.
    for (const QString &key : QSettings().value("mutedSessions").toStringList())
        m_muted.insert(key.section('|', -1));
    m_net = new QNetworkAccessManager(this);
    // Mutes made in irex (or another orex) reach this one within a minute.
    m_muteSync.setInterval(60 * 1000);
    connect(&m_muteSync, &QTimer::timeout, this, &Workspace::syncMutes);
    m_muteSync.start();
    m_previewTimer.setSingleShot(true);
    m_previewTimer.setInterval(450);
    connect(&m_previewTimer, &QTimer::timeout, this, &Workspace::showPathPreview);
    QTimer::singleShot(0, this, &Workspace::syncMutes);
    connect(m_theme, &Theme::changed, this, [this] {
        for (Pane &pane : m_panes) {
            if (pane.stream)
                pane.stream->setTheme(m_theme->terminalTheme());
            if (pane.terminal)
                pane.terminal->setSelectionColor(QColor(m_theme->surface()));
        }
        for (const QPointer<BlockStream> &watch : std::as_const(m_watches))
            if (watch)
                watch->setTheme(m_theme->terminalTheme());
        for (auto it = m_panes.cbegin(); it != m_panes.cend(); ++it)
            styleBorder(it.key());
    });
}

Workspace::~Workspace() {
    closeAllPanes();
    // Killed, a forward's rex leaves the server a record of it as away;
    // asked to stop, it closes the forward.
    for (QProcess *forward : findChildren<QProcess *>("forward", Qt::FindDirectChildrenOnly)) {
        forward->terminate();
        forward->waitForFinished(1000);
    }
    qDeleteAll(m_hosts);
}

void Workspace::start(const QString &wanted) {
    m_wanted = wanted;
    setStatus(tr("Connecting to Rex…"));
    addHost("local", tr("This machine"), RexClient::defaultServer());
}

Workspace::Host *Workspace::addHost(const QString &key, const QString &label, const QString &endpoint) {
    auto *host = new Host{key, label, endpoint, new RexClient(this), new QTimer(this), {}, tr("Connecting…"), {}};
    host->paused = key != "local" && QSettings().value("hosts/disconnected").toStringList().contains(key);
    m_hosts.append(host);
    // A closed control connection means the server restarted or the machine
    // went away (a Mac asleep). Keep trying, gently for remote machines.
    host->retry->setSingleShot(true);
    host->retry->setInterval(key == "local" ? 2000 : 15000);
    connect(host->retry, &QTimer::timeout, this, [host] { host->rex->open(host->endpoint); });

    connect(host->rex, &RexClient::serverEvent, this, [this, host](const QJsonObject &event) { onEvent(host, event); });
    auto forget = [this, host] { forgetHost(host); };
    connect(host->rex, &RexClient::closed, this, [this, host, forget](const QString &reason) {
        // The server keeps a client whose connection dropped for a minute,
        // with its sessions, panes, and streams, so keep showing them until
        // the reconnect says whether it continued them.
        if (host->paused)
            return;
        host->problem = reason;
        rebuildSessions();
        if (host == m_host)
            setStatus(tr("Disconnected from %1 (%2). Reconnecting…").arg(host->label, reason));
        host->retry->start();
        // Past the server's hold there is nothing left to continue.
        QTimer::singleShot(60000, host->retry, [host, forget, rex = host->rex] {
            if (!rex->live())
                forget();
        });
    });
    connect(host->rex, &RexClient::ready, this, [this, host, forget] {
        host->problem.clear();
        if (host->rex->resumed() && m_overview)
            for (const QString &sessionId : pinnedSessions())
                if (hostOf(sessionId) == host)
                    fetchSessionView(host, sessionId);
        if (!host->rex->resumed()) {
            forget();
        } else if (host == m_host && !m_sessionId.isEmpty()) {
            // Still attached, but the events in between are lost: read the
            // view again, and start over any stream that couldn't resume.
            setStatus(QString());
            const QString sessionId = m_sessionId;
            m_rex->call("session.view", {{"session_id", sessionId}},
                        [this, sessionId](const QJsonObject &view, const QJsonObject &error) {
                if (sessionId != m_sessionId || !error.isEmpty())
                    return;
                m_revision = -1;
                applyView(view.contains("view") ? view.value("view").toObject() : view);
            });
            for (const Pane &pane : std::as_const(m_panes))
                if (pane.stream && pane.started && pane.stream->hasEnded())
                    pane.stream->start(inUse());
        }
        // Session-wide events keep the session list current; block output
        // comes over data connections instead, so block events aren't needed.
        // "all" brings every session's block events too, such as title
        // changes, which the sidebar shows for each pane.
        host->rex->call("session.attach_all", {{"event_scope", "all"}},
                        [this, host](const QJsonObject &result, const QJsonObject &error) {
            if (!error.isEmpty()) {
                host->problem = error.value("message").toString();
                return rebuildSessions();
            }
            setSessions(host, result.value("sessions").toArray());
            pickSession(host);
            if (host->key == "local") {
                m_localListed = true;
                if (!m_pendingFolder.isEmpty())
                    openFolder(std::exchange(m_pendingFolder, {}));
            }
        });
        // The local server keeps the list of other hosts, the same list
        // `rex hosts` shows. Every server's list names the machines its
        // blocks may run on.
        if (host->key == "local") {
            refreshHosts();
            host->rex->call("server.status", {}, [this](const QJsonObject &status, const QJsonObject &) {
                if (!status.value("host_id").toString().isEmpty())
                    m_localHostId = status.value("host_id").toString();
            });
        } else {
            fetchPeers(host);
        }
        // What other clients may ask of orex: `rex open`, and $BROWSER, which
        // Rex terminals set to rex-open, reach it through client.url.open.
        host->rex->call("client.keymap", {{"server_actions", "none"}, {"actions", QJsonArray{QJsonObject{
            {"name", "client.url.open"}, {"kind", "client"}, {"title", "Open URL"}, {"category", "App"},
            {"description", "Opens a URL with the app this computer uses for it, such as the browser."},
            {"args", QJsonObject{{"type", "object"}, {"required", QJsonArray{"url"}},
                                 {"properties", QJsonObject{{"url", QJsonObject{{"type", "string"}}}}}}}}}}});
    });
    rebuildSessions();
    if (host->paused)
        host->problem = tr("Disconnected");
    else
        host->rex->open(endpoint);
    return host;
}

void Workspace::forgetHost(Host *host) {
    host->sessions.clear();
    host->listed = false;
    host->views.clear();  // read again on reconnect; tabs may have changed
    rebuildSessions();
    if (host != m_host)
        return;
    closeAllPanes();
    if (!m_sessionId.isEmpty())
        m_wanted = m_sessionId;
    m_sessionId.clear();
    m_view = {};
    m_revision = -1;
    emit currentSessionChanged();
    emit viewChanged();
}

void Workspace::setHostConnected(const QString &hostKey, bool connected) {
    Host *host = hostByKey(hostKey);
    if (!host || host->key != hostKey || host->key == "local" || host->paused == !connected)
        return;
    host->paused = !connected;
    QStringList off = QSettings().value("hosts/disconnected").toStringList();
    off.removeAll(hostKey);
    if (host->paused)
        off.append(hostKey);
    if (off.isEmpty())
        QSettings().remove("hosts/disconnected");
    else
        QSettings().setValue("hosts/disconnected", off);
    if (host->paused) {
        const bool onScreen = host == m_host;
        host->retry->stop();
        host->problem = tr("Disconnected");
        // Its panes go back to Rex before the connection does.
        forgetHost(host);
        host->rex->close();
        if (onScreen) {
            // Show this machine instead of a session that can't come back yet.
            m_host = nullptr;
            m_rex = nullptr;
            m_wanted.clear();
            const QVariantList local = m_hosts.first()->sessions;
            if (!local.isEmpty())
                showSession(local.first().toMap().value("session_id").toString());
        }
    } else {
        host->problem = tr("Connecting…");
        rebuildSessions();
        host->rex->open(host->endpoint);
    }
}

void Workspace::refreshHosts() {
    Host *local = m_hosts.value(0);
    if (!local)
        return;
    local->rex->call("hosts.list", {}, [this, local](const QJsonObject &result, const QJsonObject &error) {
        if (!error.isEmpty())
            return;
        QSet<QString> listed;
        local->peers.clear();
        for (const QJsonValue &value : result.value("hosts").toArray()) {
            const QJsonObject h = value.toObject();
            const QString key = h.value("id").toString();
            const QString endpoint = h.value("endpoints").toArray().first().toString();
            listed.insert(key);
            local->peers.insert(key, h);
            Host *known = nullptr;
            for (Host *host : std::as_const(m_hosts))
                if (host->key == key)
                    known = host;
            if (!known) {
                addHost(key, h.value("label").toString(), endpoint);
            } else if (known->label != h.value("label").toString()) {
                known->label = h.value("label").toString();
                rebuildSessions();
            }
        }
        // Hosts removed with `rex hosts remove` go away here too.
        for (int i = m_hosts.size() - 1; i > 0; --i) {
            Host *host = m_hosts.at(i);
            if (listed.contains(host->key))
                continue;
            if (host == m_host) {
                closeAllPanes();
                m_host = nullptr;
                m_rex = nullptr;
                m_sessionId.clear();
                m_view = {};
                emit currentSessionChanged();
                emit viewChanged();
            }
            m_hosts.removeAt(i);
            if (m_undoHost == host)
                m_undoHost = nullptr;
            host->retry->stop();
            host->rex->deleteLater();
            host->retry->deleteLater();
            delete host;
        }
        rebuildSessions();
    });
}

void Workspace::fetchPeers(Host *host) {
    host->rex->call("hosts.list", {}, [this, host](const QJsonObject &result, const QJsonObject &error) {
        if (!error.isEmpty() || !m_hosts.contains(host))
            return;
        host->peers.clear();
        for (const QJsonValue &value : result.value("hosts").toArray())
            host->peers.insert(value.toObject().value("id").toString(), value.toObject());
        layoutPanes();
    });
}

QJsonObject Workspace::blockInfo(const Host *host, const QString &sessionId, const QString &blockId) const {
    const QJsonObject view = host == m_host && sessionId == m_sessionId ? m_view : host->views.value(sessionId);
    for (const QJsonValue &w : view.value("windows").toArray())
        for (const QJsonValue &l : w.toObject().value("layers").toArray())
            for (const QJsonValue &b : l.toObject().value("blocks").toArray())
                if (b.toObject().value("block_id").toString() == blockId)
                    return b.toObject();
    return {};
}

QJsonObject Workspace::blockHost(const Host *host, const QString &sessionId, const QString &blockId) const {
    const QString id = blockInfo(host, sessionId, blockId).value("host").toString();
    if (id.isEmpty())
        return {};
    // A host the server has since dropped from its list still ran the block.
    return host->peers.value(id, QJsonObject{{"id", id}, {"label", tr("another host")}});
}

bool Workspace::drawable(const Host *host, const QJsonObject &block) const {
    // ponytail: ui came in after revision 46, somewhere up to 52; a server
    // in between that leaves it out is taken to predate it, as before.
    if (!block.contains("ui"))
        return host->rex->revision() < 52;
    return block.value("ui").toArray().contains("terminal");
}

void Workspace::setSessions(Host *host, const QJsonArray &sessions) {
    host->listed = true;
    host->sessions.clear();
    QSet<QString> ids;
    for (const QJsonValue &s : sessions) {
        host->sessions.append(s.toObject().toVariantMap());
        const QString id = s.toObject().value("session_id").toString();
        ids.insert(id);
        if (!host->views.contains(id))
            fetchSessionView(host, id);
    }
    for (const QString &id : host->views.keys())
        if (!ids.contains(id))
            host->views.remove(id);
    rebuildSessions();
    // A session orex just created, or the one on screen before a reconnect,
    // is selected as soon as it shows up.
    for (const QVariant &s : std::as_const(host->sessions))
        if (!m_wanted.isEmpty() && s.toMap().value("session_id").toString() == m_wanted)
            return showSession(m_wanted);
}

// Names people know programs by, for the titles Rex generates.
QString Workspace::programName(const QString &blockId) const {
    const Program program = m_programs.value(blockId);
    static const QHash<QString, QString> names{
        {"claude", "Claude Code"}, {"claude-code", "Claude Code"}, {"codex", "Codex"}, {"hermes", "Hermes"}, {"gemini", "Gemini"},
        {"opencode", "OpenCode"}, {"copilot", "Copilot"}, {"kimi", "Kimi"}, {"agy", "Antigravity"}, {"nvim", "Neovim"},
        {"vim", "Vim"}, {"lazygit", "Lazygit"}, {"k9s", "K9s"}, {"docker", "Docker"}, {"ssh", "SSH"}};
    if (!program.app.isEmpty())
        return names.value(program.app, program.app);  // the app ID it reports (OSC 7501)
    const QString agent = m_agents.value(blockId);
    if (!agent.isEmpty())
        return names.value(agent, agent);
    return names.value(program.process, program.process);
}

QString Workspace::shortDir(const Host *host, const QString &blockId) const {
    QString dir = m_programs.value(blockId).cwd;
    if (dir.isEmpty())
        return {};
    // This machine's home is known; another's is guessed from the usual places.
    const QString home = QDir::homePath();
    if (host && host->key == "local" && (dir == home || dir.startsWith(home + '/')))
        return '~' + dir.mid(home.size());
    static const QRegularExpression otherHome("^/(home|Users)/[^/]+(?=/|$)");
    return dir.replace(otherHome, "~");
}

QString Workspace::paneTitle(const Host *host, const QString &blockId) const {
    const QString name = programName(blockId);
    const QString shell = m_titles.value(blockId);
    if ((m_preferGenerated || shell.isEmpty()) && !name.isEmpty()) {
        const QString dir = shortDir(host, blockId);
        return dir.isEmpty() ? name : name + ' ' + dir;
    }
    return shell;
}

QString Workspace::headerName(const QString &blockId, const QString &title) const {
    const QString name = programName(blockId);
    return (m_preferGenerated || m_titles.value(blockId).isEmpty()) && !name.isEmpty() ? name : title;
}

QString Workspace::headerDetail(const QString &blockId) const {
    const QString name = programName(blockId);
    return (m_preferGenerated || m_titles.value(blockId).isEmpty()) && !name.isEmpty() ? shortDir(m_host, blockId) : QString();
}

bool Workspace::hasDefaultLabel(const QJsonObject &window) {
    // The server names a tab nobody named "Window" and its ID's last 8 digits.
    return window.value("label").toString() == "Window " + window.value("window_id").toString().right(8);
}

QString Workspace::tabTitle(const Host *host, const QJsonObject &window) const {
    const QStringList parts = tabTitleParts(host, window);
    return parts.at(1).isEmpty() ? parts.at(0) : parts.at(0) + ' ' + parts.at(1);
}

QStringList Workspace::tabTitleParts(const Host *host, const QJsonObject &window) const {
    if (!hasDefaultLabel(window))
        return {window.value("label").toString(), QString()};
    QString focused = window.value("focused_block_id").toString(), first, label;
    for (const QJsonValue &l : window.value("layers").toArray())
        for (const QJsonValue &b : l.toObject().value("blocks").toArray()) {
            const QString blockId = b.toObject().value("block_id").toString();
            const QString status = m_programStatus.value(blockId);
            // A program waiting on you says what for, as Rex's tabs do.
            if ((status == "blocked" || status == "error") && !m_programs.value(blockId).msg.isEmpty())
                return {m_programs.value(blockId).msg, QString()};
            if (first.isEmpty()) {
                first = blockId;
                label = b.toObject().value("label").toString();
            }
        }
    const QString blockId = focused.isEmpty() ? first : focused;
    const QString name = programName(blockId), shell = m_titles.value(blockId);
    if ((m_preferGenerated || shell.isEmpty()) && !name.isEmpty())
        return {name, shortDir(host, blockId)};
    if (!shell.isEmpty())
        return {shell, QString()};
    return {label.isEmpty() ? window.value("label").toString() : label, QString()};
}

void Workspace::programChanged(Host *host, const QString &blockId) {
    rebuildSessions();
    updatePaneSlot(blockId, "name", headerName(blockId, m_titles.value(blockId)));
    updatePaneSlot(blockId, "detail", headerDetail(blockId));
    if (host == m_host)
        emit viewChanged();  // the tab bar's titles and icons
}

void Workspace::setPreferGeneratedTitles(bool on) {
    if (on == m_preferGenerated)
        return;
    m_preferGenerated = on;
    QSettings().setValue("preferGeneratedTitles", on);
    emit settingsChanged();
    for (auto it = m_panes.cbegin(); it != m_panes.cend(); ++it)
        programChanged(m_host, it.key());
    rebuildSessions();
    emit viewChanged();
}

void Workspace::setSidebarFilter(const QString &text) {
    if (text == m_sidebarFilter)
        return;
    m_sidebarFilter = text;
    rebuildSessions();
    emit sessionsChanged();  // even when no row changed, the button must show it
}

void Workspace::setActivityOnly(bool on) {
    if (on == m_activityOnly)
        return;
    m_activityOnly = on;
    rebuildSessions();
    emit sessionsChanged();  // even when no row changed, the button must show it
}

QString Workspace::statusOf(const QString &blockId) const {
    const QString status = m_programStatus.value(blockId);
    const bool finished = status == "done" || status == "error";
    return finished && m_seen.contains(blockId) && m_seen.value(blockId) == m_programs.value(blockId).updated
        ? QStringLiteral("idle") : status;
}

// Rex counts a finished program as unread until you visit its pane. A visit
// is the pane focused in the session on screen while orex is in front; a new
// report (a new updated_at) makes it unread again.
void Workspace::markSeen() {
    if (QGuiApplication::applicationState() != Qt::ApplicationActive)
        return;
    const QString block = m_overview ? cardInUse() : activeWindowObject().value("focused_block_id").toString();
    const QString status = m_programStatus.value(block);
    if (block.isEmpty() || (status != "done" && status != "error"))
        return;
    const QString updated = m_programs.value(block).updated;
    if (m_seen.contains(block) && m_seen.value(block) == updated)
        return;
    m_seen.insert(block, updated);
    QVariantMap saved;
    for (auto it = m_seen.cbegin(); it != m_seen.cend(); ++it)
        saved.insert(it.key(), it.value());
    QSettings().setValue("activity/seen", saved);
    rebuildSessions();
    styleBorder(block);
}

void Workspace::setActivityBySession(bool on) {
    if (on == m_activityBySession)
        return;
    m_activityBySession = on;
    QSettings().setValue("activity/bySession", on);
    rebuildSessions();
    emit sessionsChanged();
}

void Workspace::setActivityIdle(bool on) {
    if (on == m_activityIdle)
        return;
    m_activityIdle = on;
    QSettings().setValue("activity/idle", on);
    rebuildSessions();
    emit sessionsChanged();
}

void Workspace::setScrollMessages(bool on) {
    if (on == m_scrollMessages)
        return;
    m_scrollMessages = on;
    QSettings().setValue("activity/scrollMessages", on);
    emit settingsChanged();
}

void Workspace::toggleCollapsed(const QString &hostKey, const QString &sessionId) {
    const QString key = hostKey + '/' + sessionId;
    if (!m_collapsed.remove(key))
        m_collapsed.insert(key);
    QSettings().setValue("collapsedSessions", QStringList(m_collapsed.cbegin(), m_collapsed.cend()));
    rebuildSessions();
}

void Workspace::rebuildSessions() {
    // The list, the way Rex's sidebar shows it: each host, then each of its
    // sessions as a heading, then that session's tabs, one row each (a tab's
    // panes show as its stacked icons). A host without sessions gets a
    // placeholder row that says why.
    const auto rank = [](const QString &x) { return x == "blocked" || x == "error" ? 3 : x == "working" ? 2 : x == "done" ? 1 : 0; };
    const QString filter = m_sidebarFilter.trimmed();
    QVariantList list;
    if (m_activityOnly) {
        // Activity, as Rex shows it: one row per pane whose program reports a
        // status, grouped by priority (Blocked, Done, Working, then Idle if
        // asked for), each row naming its session; or grouped by session,
        // the most urgent first.
        const QString focused = focusedBlock();
        const QHash<QString, QString> names{{"blocked", tr("Blocked")}, {"done", tr("Done")},
                                            {"working", tr("Working")}, {"idle", tr("Idle")}};
        QStringList order = m_activityBySession ? QStringList() : QStringList{"blocked", "done", "working", "idle"};
        QHash<QString, QVariantList> rows;
        QHash<QString, QString> labels = names;
        for (const QVariant &v : activity()) {
            const QVariantMap r = v.toMap();
            const QString status = r.value("status").toString() == "error" ? QStringLiteral("blocked") : r.value("status").toString();
            if (!names.contains(status) || (status == "idle" && !m_activityIdle))
                continue;
            if (!filter.isEmpty() && !r.value("title").toString().contains(filter, Qt::CaseInsensitive)
                && !r.value("shortcut").toString().contains(filter, Qt::CaseInsensitive))
                continue;
            const QString key = m_activityBySession ? "session/" + r.value("session_id").toString() : status;
            if (m_activityBySession && !order.contains(key)) {
                order.append(key);
                labels.insert(key, r.value("shortcut").toString());
            }
            rows[key].append(QVariantMap{{"kind", "pane"}, {"session_id", r.value("session_id")}, {"block_id", r.value("id")},
                                         {"title", r.value("title")}, {"name", r.value("title")}, {"detail", ""},
                                         {"where", m_activityBySession ? QVariant("") : r.value("shortcut")},
                                         {"msg", m_programs.value(r.value("id").toString()).msg},
                                         {"icons", QVariantList{r.value("icon")}},
                                         {"status", r.value("status")}, {"rang", m_bells.contains(r.value("id").toString())},
                                         {"focused", r.value("id").toString() == focused}});
        }
        for (const QString &key : std::as_const(order)) {
            const QVariantList &panes = rows.value(key);
            if (panes.isEmpty())
                continue;
            const bool collapsed = m_collapsed.contains("activity/" + key) && filter.isEmpty();
            list.append(QVariantMap{{"kind", "group"}, {"host", "activity"}, {"session_id", key}, {"label", labels.value(key)},
                                    {"status", panes.first().toMap().value("status")}, {"collapsed", collapsed},
                                    {"tabs", panes.size()}});
            for (int i = 0; !collapsed && i < panes.size(); ++i) {
                QVariantMap pane = panes.at(i).toMap();
                pane.insert("first", i == 0);
                pane.insert("last", i == panes.size() - 1);
                list.append(pane);
            }
        }
        if (list.isEmpty())
            list.append(QVariantMap{{"session_id", ""}, {"kind", "placeholder"}, {"host", ""},
                                    {"label", filter.isEmpty() ? tr("No activity") : tr("No matches")}, {"placeholder", true}});
    }
    const QList<Host *> hosts = m_activityOnly ? QList<Host *>() : m_hosts;
    for (const Host *host : hosts) {
        list.append(QVariantMap{{"kind", "host"}, {"host", host->key}, {"host_label", host->label},
                                {"session_id", ""}, {"label", host->label}, {"detail", host->problem},
                                {"paused", host->paused}});
        int shown = 0;
        for (const QVariant &s : host->sessions) {
            QVariantMap row = s.toMap();
            const QString sessionId = row.value("session_id").toString();
            const bool sessionMatches = !filter.isEmpty() && row.value("label").toString().contains(filter, Qt::CaseInsensitive);
            const QJsonObject view = host->views.value(sessionId);
            const bool current = host == m_host && sessionId == m_sessionId;
            QVariantList tabs;
            QString sessionStatus;
            for (const QJsonValue &w : view.value("windows").toArray()) {
                const QJsonObject window = w.toObject();
                QString tabStatus;
                QVariantList icons;
                int panes = 0;
                bool bell = false;
                for (const QJsonValue &l : window.value("layers").toArray())
                    for (const QJsonValue &b : l.toObject().value("blocks").toArray()) {
                        const QString blockId = b.toObject().value("block_id").toString();
                        const QString st = statusOf(blockId);
                        if (rank(st) > rank(tabStatus))
                            tabStatus = st;
                        bell = bell || m_bells.contains(blockId);
                        // Up to three pane icons, stacked, as Rex's vertical tabs show them.
                        if (++panes <= 3)
                            icons.append(agentIcon(m_agents.value(blockId)));
                    }
                if (rank(tabStatus) > rank(sessionStatus))
                    sessionStatus = tabStatus;
                const QStringList parts = tabTitleParts(host, window);
                const QString title = parts.at(1).isEmpty() ? parts.at(0) : parts.at(0) + ' ' + parts.at(1);
                if (m_activityOnly && (tabStatus.isEmpty() || tabStatus == "idle"))
                    continue;
                // A tab of several panes lists each pane instead, so every
                // agent's task shows, as Rex's Activity lists pane rows.
                if (panes > 1) {
                    const QString focused = current ? focusedBlock() : QString();
                    for (const QJsonValue &l : window.value("layers").toArray())
                        for (const QJsonValue &b : l.toObject().value("blocks").toArray()) {
                            const QString blockId = b.toObject().value("block_id").toString();
                            QString paneName = paneTitle(host, blockId);
                            if (paneName.isEmpty())
                                paneName = b.toObject().value("label").toString();
                            if (!filter.isEmpty() && !sessionMatches && !paneName.contains(filter, Qt::CaseInsensitive))
                                continue;
                            // A title the program set says nothing of where it
                            // runs, and agents on one task share a title.
                            const bool generated = (m_preferGenerated || m_titles.value(blockId).isEmpty())
                                                   && !programName(blockId).isEmpty();
                            tabs.append(QVariantMap{{"kind", "pane"}, {"session_id", sessionId}, {"block_id", blockId},
                                                    {"window_id", window.value("window_id").toString()},
                                                    {"label", window.value("label").toString()},
                                                    {"title", paneName}, {"where", generated ? QString() : shortDir(host, blockId)},
                                                    {"msg", m_programs.value(blockId).msg},
                                                    {"icons", QVariantList{agentIcon(m_agents.value(blockId))}},
                                                    {"status", statusOf(blockId)}, {"rang", m_bells.contains(blockId)},
                                                    {"focused", blockId == focused},
                                                    {"host", host->key}, {"host_label", host->label}});
                        }
                    continue;
                }
                if (!filter.isEmpty() && !sessionMatches && !title.contains(filter, Qt::CaseInsensitive))
                    continue;
                tabs.append(QVariantMap{{"kind", "tab"}, {"session_id", sessionId},
                                        {"window_id", window.value("window_id").toString()},
                                        {"label", window.value("label").toString()}, {"title", title},
                                        {"name", parts.at(0)}, {"detail", parts.at(1)}, {"icons", icons}, {"panes", panes}, {"status", tabStatus}, {"rang", bell},
                                        {"focused", current && window.value("window_id") == view.value("active_window_id")},
                                        {"host", host->key}, {"host_label", host->label}});
            }
            // Filtering or showing activity: sessions with nothing to show go.
            if ((m_activityOnly || !filter.isEmpty()) && tabs.isEmpty() && !sessionMatches)
                continue;
            const bool collapsed = m_collapsed.contains(host->key + '/' + sessionId) && filter.isEmpty();
            row.insert("kind", "session");
            row.insert("muted", m_muted.contains(sessionId));
            row.insert("host", host->key);
            row.insert("host_label", host->label);
            row.insert("collapsed", collapsed);
            row.insert("status", sessionStatus);
            row.insert("tabs", tabs.size());
            list.append(row);
            ++shown;
            if (collapsed)
                continue;
            // The first and last tab round the group's card.
            for (int i = 0; i < tabs.size(); ++i) {
                QVariantMap tab = tabs.at(i).toMap();
                tab.insert("first", i == 0);
                tab.insert("last", i == tabs.size() - 1);
                list.append(tab);
            }
        }
        if (host->sessions.isEmpty() || (shown == 0 && (m_activityOnly || !filter.isEmpty()))) {
            // The full reason goes in a tooltip; the row stays short.
            const QString label = !host->sessions.isEmpty() ? (m_activityOnly ? tr("No activity") : tr("No matches"))
                                : host->paused ? tr("Disconnected")
                                : host->problem.isEmpty() ? tr("No sessions")
                                : host->problem == tr("Connecting…") ? host->problem
                                : tr("Unreachable, retrying…");
            list.append(QVariantMap{{"session_id", ""}, {"kind", "placeholder"}, {"host", host->key},
                                    {"host_label", host->label}, {"label", label}, {"detail", host->problem},
                                    {"placeholder", true}});
        }
    }
    if (list != m_sessions) {
        m_sessions = list;
        emit sessionsChanged();
    }
    rebuildOverview();
}

void Workspace::rebuildOverview() {
    if (!m_overview)
        return;
    const auto rank = [](const QString &x) { return x == "blocked" || x == "error" ? 3 : x == "working" ? 2 : x == "done" ? 1 : 0; };
    QVariantMap cards;
    for (const QString &id : std::as_const(m_pinned)) {
        const bool tab = id.startsWith("window:");
        const QString sessionId = sessionOfPin(id);
        const Host *host = hostOf(sessionId);
        if (!host) {
            QVariantMap card = m_pinnedNames.value(id).toMap();
            // A tab is found through its session's view, which comes after the list.
            const auto reading = [](const Host *h) {
                return std::any_of(h->sessions.cbegin(), h->sessions.cend(), [h](const QVariant &s) {
                    return !h->views.contains(s.toMap().value("session_id").toString());
                });
            };
            for (const Host *h : std::as_const(m_hosts))
                if (h->key == card.value("host").toString())
                    host = h;
            card.insert("problem", !host ? tr("Its machine isn't in the host list any more")
                                 : host->paused ? tr("%1 is disconnected").arg(host->label)
                                 : host->problem == tr("Connecting…") || (host->problem.isEmpty() && (!host->listed || (tab && reading(host)))) ? tr("Connecting…")
                                 : !host->problem.isEmpty() ? tr("Can't reach %1, retrying…").arg(host->label)
                                 : tab ? tr("This tab was closed") : tr("This session was closed"));
            cards.insert(id, card);
            continue;
        }
        QString label;
        for (const QVariant &s : host->sessions)
            if (s.toMap().value("session_id").toString() == sessionId)
                label = s.toMap().value("label").toString();
        const QString where = tab ? QStringLiteral("%1 · %2").arg(host->label, label) : host->label;
        const QJsonObject view = host->views.value(sessionId);
        QVariantList panes;
        QString status, front;
        for (const QJsonValue &w : view.value("windows").toArray()) {
            const QJsonObject window = w.toObject();
            // A tab with a card of its own is only there.
            const QString windowId = window.value("window_id").toString();
            if (tab ? windowId != id : m_pinned.contains(windowId))
                continue;
            const bool active = tab || window.value("window_id") == view.value("active_window_id");
            const QString name = hasDefaultLabel(window) ? QString() : window.value("label").toString();
            const QJsonArray layers = window.value("layers").toArray();
            int count = 0;
            for (const QJsonValue &l : layers)
                count += l.toObject().value("blocks").toArray().size();
            for (const QJsonValue &l : layers)
                for (const QJsonValue &b : l.toObject().value("blocks").toArray()) {
                    if (!drawable(host, b.toObject()))
                        continue;
                    const QString blockId = b.toObject().value("block_id").toString();
                    if (const QString owner = b.toObject().value("owner").toString(); !owner.isEmpty() && owner != host->rex->clientId())
                        m_lent.insert(blockId);
                    const bool inFront = front.isEmpty() || (active && blockId == window.value("focused_block_id").toString());
                    if (inFront)
                        front = blockId;
                    if (rank(statusOf(blockId)) > rank(status))
                        status = statusOf(blockId);
                    QString title = paneTitle(host, blockId);
                    if (title.isEmpty())
                        title = b.toObject().value("label").toString();
                    if (tab && inFront)
                        label = name.isEmpty() ? title : name;
                    // A name someone gave the tab, unless it has other panes to tell apart.
                    if (!name.isEmpty() && count == 1)
                        title = name;
                    panes.append(QVariantMap{{"block_id", blockId}, {"title", title},
                                             {"icon", agentIcon(m_agents.value(blockId))}, {"status", statusOf(blockId)},
                                             {"msg", m_programs.value(blockId).msg}});
                }
        }
        QVariantMap card{{"host", host->key}, {"host_label", where}, {"label", label}};
        const QVariantMap known = m_pinnedNames.value(id).toMap();
        if (known != card) {
            m_pinnedNames.insert(id, card);
            // Programs can change a tab's title several times a second; a new
            // title alone is saved when the overview closes.
            if (!tab || known.value("host_label") != where)
                QSettings().setValue("overview/names", m_pinnedNames);
        }
        card.insert("session_id", sessionId);
        card.insert("tab", tab);
        card.insert("panes", panes);
        card.insert("front", front);
        // The connection dropped and may resume; until then the picture is old.
        card.insert("away", !host->problem.isEmpty());
        card.insert("status", status);
        // Empty until its view is read, which takes a moment on a slow host.
        if (panes.isEmpty())
            card.insert("problem", view.isEmpty() ? tr("Connecting…")
                                 : tab ? tr("orex can't show what's in this tab")
                                 : view.value("windows").toArray().isEmpty() ? tr("This session has no tabs")
                                 : tr("Its tabs are on their own cards"));
        cards.insert(id, card);
    }
    if (cards == m_overviewCards)
        return;
    m_overviewCards = cards;
    emit overviewCardsChanged();
}

void Workspace::setOverview(bool on) {
    if (on == m_overview)
        return;
    m_overview = on;
    if (on) {
        rebuildOverview();
        emit overviewChanged();
        return;
    }
    // The panes show again before layoutPanes, which focuses one of them only
    // while it's visible.
    emit overviewChanged();
    m_overviewCards.clear();
    emit overviewCardsChanged();
    for (const QString &sessionId : pinnedSessions())
        detachPinned(sessionId);
    QSettings().setValue("overview/names", m_pinnedNames);
    layoutPanes();
    markSeen();
}

QString Workspace::sessionOfPin(const QString &id) const {
    if (!id.startsWith("window:"))
        return id;
    for (const Host *host : m_hosts)
        for (auto it = host->views.cbegin(); it != host->views.cend(); ++it)
            for (const QJsonValue &w : it.value().value("windows").toArray())
                if (w.toObject().value("window_id").toString() == id)
                    return it.key();
    return {};
}

QSet<QString> Workspace::pinnedSessions() const {
    QSet<QString> sessions;
    for (const QString &id : m_pinned)
        sessions.insert(sessionOfPin(id));
    return sessions;
}

void Workspace::detachPinned(const QString &sessionId) {
    Host *host = hostOf(sessionId);
    if (host && sessionId != m_sessionId)
        host->rex->call("session.detach", {{"session_id", sessionId}});
}

void Workspace::togglePinned(const QString &id) {
    if (m_pinned.removeAll(id)) {
        m_pinnedNames.remove(id);
        for (const QVariant &pane : m_overviewCards.value(id).toMap().value("panes").toList())
            for (const QPointer<BlockStream> &watch : QList(m_watches))
                if (watch && watch->blockId() == pane.toMap().value("block_id").toString())
                    finishWatch(watch);
        // Another pin may be watching the same session.
        if (const QString sessionId = sessionOfPin(id); !pinnedSessions().contains(sessionId))
            detachPinned(sessionId);
    } else {
        m_pinned.append(id);
    }
    QSettings().setValue("overview/pinned", m_pinned);
    QSettings().setValue("overview/names", m_pinnedNames);
    rebuildOverview();
    layoutCards();
    emit pinnedChanged();
}

void Workspace::finishWatch(BlockStream *stream) {
    if (auto *terminal = qobject_cast<TerminalItem *>(stream->parent()))
        QObject::disconnect(terminal, nullptr, stream, nullptr);
    m_watches.removeAll(stream);
    stream->finish(!m_panes.contains(stream->blockId()));
}

QJsonObject Workspace::cardLayout() const {
    return m_cardLayout.isEmpty() ? gridOf(m_pinned, m_area ? m_area->size() : QSizeF()) : m_cardLayout;
}

void Workspace::setCardLayout(const QJsonObject &layout) {
    m_cardLayout = layout;
    QSettings().setValue("overview/layout", layout.isEmpty() ? QByteArray() : QJsonDocument(layout).toJson(QJsonDocument::Compact));
}

void Workspace::layoutCards() {
    if (!m_area || m_area->width() <= 0 || m_area->height() <= 0)
        return;
    const qreal w = m_area->width(), h = m_area->height();
    const auto toPx = [w, h](const QRectF &r) { return QRectF(r.x() * w, r.y() * h, r.width() * w, r.height() * h); };
    const QRectF whole(0, 0, 1, 1);
    QList<QPair<QString, QRectF>> cards;
    if (!m_cardLayout.isEmpty()) {
        // Pins come and go; the rest of what you made stays.
        QJsonObject layout = mapLeaves(m_cardLayout, [this](const QString &id) { return m_pinned.contains(id) ? leaf(id) : QJsonObject(); });
        collectBlocks(withRects(layout, whole), cards);
        for (const QString &id : std::as_const(m_pinned)) {
            if (cards.size() < 2)
                break;
            if (std::any_of(cards.cbegin(), cards.cend(), [&id](const auto &card) { return card.first == id; }))
                continue;
            // A new card takes half of the largest one.
            const auto [target, r] = *std::max_element(cards.cbegin(), cards.cend(), [](const auto &a, const auto &b) {
                return a.second.width() * a.second.height() < b.second.width() * b.second.height();
            });
            const bool sideBySide = r.width() * w > r.height() * h * 1.6;
            layout = mapLeaves(layout, [&, target = target](const QString &l) {
                return l == target ? splitOf(sideBySide, 0.5, leaf(l), leaf(id)) : leaf(l);
            });
            cards.clear();
            collectBlocks(withRects(layout, whole), cards);
        }
        if (cards.size() < 2)
            layout = {};
        if (layout != m_cardLayout)
            setCardLayout(layout);
        cards.clear();
    }
    const QJsonObject layout = withRects(cardLayout(), whole);
    collectBlocks(layout, cards);
    QVariantList slotList, dividers;
    for (const auto &[id, r] : std::as_const(cards)) {
        const QRectF px = snapped(withGaps(toPx(r), r));
        slotList.append(QVariantMap{{"block_id", id}, {"x", px.x()}, {"y", px.y()}, {"width", px.width()},
                                    {"height", px.height()}, {"z", 0}});
    }
    addDividers(dividers, layout, toPx, 1);
    m_placedCards = cards;
    if (slotList == m_cardSlots && dividers == m_cardDividers)
        return;
    m_cardSlots = slotList;
    m_cardDividers = dividers;
    emit cardSlotsChanged();
}

void Workspace::dropCard(const QString &pin, const QString &target, const QString &zone) {
    if (pin == target || !m_pinned.contains(pin) || !m_pinned.contains(target))
        return;
    setCardLayout(withMoved(cardLayout(), pin, target, zone));
    layoutCards();
}

void Workspace::resizeCards(const QString &before, const QString &after, qreal ratio) {
    setCardLayout(withRatio(cardLayout(), before, after, qBound(0.1, ratio, 0.9)));
    layoutCards();
}

void Workspace::arrangeCard(const QString &pin, const QString &action) {
    const QString dir = action.section('.', 2);
    if (action.startsWith("pane.move."))
        return dropCard(pin, cardNeighbor(pin, dir), "center");
    if (const auto pick = borderToMove(withRects(cardLayout(), QRectF(0, 0, 1, 1)), pin, dir))
        resizeCards(pick->before, pick->after, pick->ratio + (dir == "right" || dir == "down" ? 0.05 : -0.05));
}

QString Workspace::cardInUse() const {
    for (const QPointer<BlockStream> &watch : m_watches)
        if (watch && static_cast<TerminalItem *>(watch->parent())->hasActiveFocus())
            return watch->blockId();
    return {};
}

bool Workspace::onCard(const QString &blockId) const {
    return std::any_of(m_watches.cbegin(), m_watches.cend(),
                       [&blockId](const auto &watch) { return watch && watch->blockId() == blockId; });
}

bool Workspace::onScreen(const QString &blockId) const {
    if (!m_area || !m_area->window() || !m_area->window()->isActive())
        return false;
    const Pane pane = m_panes.value(blockId);
    return (pane.terminal && pane.terminal->isVisible()) || onCard(blockId);
}

void Workspace::watchPane(QQuickItem *item, const QString &sessionId, const QString &blockId) {
    auto *terminal = qobject_cast<TerminalItem *>(item);
    if (!terminal)
        return;
    // Leaving the old pane tells its program that the focus went, and the
    // new one's hears of it below, once its screen is here.
    const bool typing = terminal->hasActiveFocus();
    if (typing)
        terminal->setFocus(false);
    for (BlockStream *old : terminal->findChildren<BlockStream *>(Qt::FindDirectChildrenOnly))
        finishWatch(old);
    m_watches.removeIf([](const QPointer<BlockStream> &watch) { return !watch; });
    Host *host = hostOf(sessionId);
    if (!host || blockId.isEmpty())
        return;
    // The pane's own terminal is out of sight until the overview closes, and
    // layoutPanes then starts its stream again.
    if (const auto pane = m_panes.find(blockId); pane != m_panes.end() && pane->started) {
        pane->stream->pause();
        pane->started = false;
    }
    // The terminal's child, so it goes when QML drops the card.
    auto *stream = new BlockStream(host->rex, sessionId, blockId, terminal, terminal);
    stream->setTheme(m_theme->terminalTheme());
    m_watches.append(stream);
    terminal->setSelectionColor(QColor(m_theme->surface()));
    terminal->setProperty("copyOnSelect", m_copyOnSelect);
    terminal->setLook(m_cursorThickness, m_roundCursor, m_boldIsBright);
    if (typing)
        connect(stream, &BlockStream::started, stream, [terminal] { terminal->forceActiveFocus(); }, Qt::SingleShotConnection);
    // What a pane in a tab does with the mouse, files, and focus, short of
    // changing the session: that's for its own tab.
    connect(terminal, &TerminalItem::pointerEntered, stream, [this, terminal] {
        // Only a pointer on the move: opening the overview puts a card under
        // one at rest, and Esc would then go to its program.
        if (m_focusFollowsMouse && m_lastMove.isValid() && m_lastMove.elapsed() < 300 && terminal->window()->isActive() &&
            QGuiApplication::mouseButtons() == Qt::NoButton)
            terminal->forceActiveFocus(Qt::MouseFocusReason);
    });
    connect(terminal, &QQuickItem::activeFocusChanged, stream, [this, blockId](bool focused) {
        if (!focused)
            return;
        if (m_bells.remove(blockId))
            rebuildSessions();
        markSeen();
        if (inUse())
            takeBack();
    });
    connect(terminal, &TerminalItem::clicked, stream, [this, blockId, stream](int column, int row, const QString &mods) {
        m_clickedAt.insert(blockId, QDateTime::currentMSecsSinceEpoch());
        stream->click(column, row, mods);
    });
    connect(terminal, &TerminalItem::pathClicked, stream, [this, stream](const QString &path) { openInApp(stream, path); });
    connect(terminal, &TerminalItem::filesDropped, stream, [this, stream, sessionId](const QStringList &paths, QPoint cell) {
        dropFiles(stream, hostOf(sessionId), sessionId, paths, cell);
    });
    connect(stream, &BlockStream::uploadFailed, this, &Workspace::flashStatus);
    // A stream needs the session attached; attaching again changes nothing.
    auto open = [this, rex = host->rex, sessionId, stream = QPointer<BlockStream>(stream)] {
        rex->call("session.attach", {{"session_id", sessionId}}, [this, stream](const QJsonObject &, const QJsonObject &error) {
            if (stream && error.isEmpty())
                stream->start(inUse());
        });
    };
    // 4000 is a pane that closed, which the next view shows. Anything else,
    // such as a machine that went to sleep, may come back.
    connect(stream, &BlockStream::ended, stream, [stream, open](const QString &reason) {
        if (!reason.startsWith("4000"))
            QTimer::singleShot(3000, stream, open);
    });
    open();
}

QVariantList Workspace::sessionChoices() const {
    // Each host, then its sessions, so a host with none still shows.
    QVariantList out;
    for (const Host *host : std::as_const(m_hosts)) {
        out.append(QVariantMap{{"kind", "host"}, {"host", host->key}, {"host_label", host->label}});
        for (const QVariant &s : host->sessions) {
            QVariantMap row = s.toMap();
            row.insert("kind", "session");
            row.insert("host", host->key);
            row.insert("host_label", host->label);
            out.append(row);
        }
    }
    return out;
}

QVariantList Workspace::activity() const {
    // blocked needs you, done waits to be read, working can be left alone.
    const auto rank = [](const QString &s) { return s == "blocked" || s == "error" ? 0 : s == "done" ? 1 : s == "working" ? 2 : 3; };
    QList<QVariantMap> rows;
    for (const Host *host : std::as_const(m_hosts))
        for (const QVariant &s : host->sessions) {
            const QString sessionId = s.toMap().value("session_id").toString();
            const QString where = host->key == "local" ? s.toMap().value("label").toString()
                                : QStringLiteral("%1 · %2").arg(host->label, s.toMap().value("label").toString());
            for (const QJsonValue &w : host->views.value(sessionId).value("windows").toArray())
                for (const QJsonValue &l : w.toObject().value("layers").toArray())
                    for (const QJsonValue &b : l.toObject().value("blocks").toArray()) {
                        const QString blockId = b.toObject().value("block_id").toString();
                        const QString status = statusOf(blockId);
                        const QString agent = m_agents.value(blockId);
                        if (agent.isEmpty() && (status.isEmpty() || status == "idle"))
                            continue;
                        QString title = paneTitle(host, blockId);
                        if (title.isEmpty())
                            title = b.toObject().value("label").toString();
                        rows.append({{"id", blockId}, {"session_id", sessionId}, {"title", title},
                                     {"shortcut", where}, {"status", status}, {"icon", agentIcon(agent)}});
                    }
        }
    std::stable_sort(rows.begin(), rows.end(), [&](const QVariantMap &a, const QVariantMap &b) {
        return rank(a.value("status").toString()) < rank(b.value("status").toString());
    });
    return QVariantList(rows.cbegin(), rows.cend());
}

// The agent a process is, from its name, argv[0], or path. Claude Code's
// process is "claude"; Hermes runs under Python but names itself "hermes".
static QString agentOf(const QJsonObject &process) {
    const QString text = (process.value("name").toString() + " " + process.value("argv0").toString() + " " +
                          process.value("path").toString()).toLower();
    // Antigravity CLI's binary is agy; three letters, so only the whole name.
    if (process.value("name").toString() == "agy" || QFileInfo(process.value("argv0").toString()).fileName() == "agy")
        return "agy";
    static const char *agents[] = {"claude", "hermes", "codex", "opencode", "copilot", "kimi", "gemini"};
    for (const char *agent : agents)
        if (text.contains(QLatin1String(agent)))
            return QString::fromLatin1(agent);
    return {};
}

QString Workspace::agentIcon(const QString &agent) {
    if (agent.isEmpty())
        return {};
    // Hermes has no mark in Simple Icons; its desktop app installs its own.
    if (agent == "hermes") {
        const QString path = "/usr/share/icons/hicolor/48x48/apps/hermes-desktop.png";
        return QFile::exists(path) ? QUrl::fromLocalFile(path).toString() : QString();
    }
    static const QHash<QString, QString> files{{"claude", "claude"}, {"codex", "openai"}, {"copilot", "githubcopilot"},
                                               {"gemini", "googlegemini"}, {"opencode", "opencode"}, {"kimi", "kimi"},
                                               {"agy", "antigravity"}};
    return files.contains(agent) ? "qrc:/icons/" + files.value(agent) + ".svg" : QString();
}

void Workspace::fetchAgent(Host *host, const QString &sessionId, const QString &blockId) {
    host->rex->callBlock("process",
                    {{"session_id", sessionId}, {"block_id", blockId}, {"args", QJsonObject{}}},
                    [this, host, blockId](const QJsonObject &result, const QJsonObject &error) {
        if (!error.isEmpty())
            return;
        const QJsonObject foreground = result.value("foreground").toObject();
        const QString agent = agentOf(foreground);
        QString cwd = foreground.value("cwd").toString();
        if (cwd.isEmpty())
            cwd = result.value("child").toObject().value("cwd").toString();
        Program &program = m_programs[blockId];
        const QString process = foreground.value("name").toString();
        if (agent == m_agents.value(blockId) && process == program.process && cwd == program.cwd)
            return;
        program.process = process;
        program.cwd = cwd;
        m_agents.insert(blockId, agent);
        updatePaneSlot(blockId, "icon", agentIcon(agent));
        programChanged(host, blockId);
    });
}

void Workspace::fetchSessionView(Host *host, const QString &sessionId) {
    host->rex->call("session.view", {{"session_id", sessionId}},
                    [this, host, sessionId](const QJsonObject &view, const QJsonObject &error) {
        if (!error.isEmpty())
            return;
        // A session whose last tab just closed goes with it, unless empty
        // sessions are kept. One already empty when orex first saw it stays.
        if (!m_keepEmpty && !host->views.value(sessionId).value("windows").toArray().isEmpty() &&
            view.value("windows").toArray().isEmpty())
            host->rex->call("session.destroy", {{"session_id", sessionId}});
        host->views.insert(sessionId, view);
        for (const QJsonValue &w : view.value("windows").toArray())
            for (const QJsonValue &l : w.toObject().value("layers").toArray())
                for (const QJsonValue &b : l.toObject().value("blocks").toArray()) {
                    const QString blockId = b.toObject().value("block_id").toString();
                    if (m_titles.contains(blockId))
                        continue;
                    m_titles.insert(blockId, QString()); // asked; the block events keep both current
                    const QJsonObject target{{"session_id", sessionId}, {"block_id", blockId}, {"args", QJsonObject{}}};
                    host->rex->callBlock("title", target,
                                    [this, blockId](const QJsonObject &result, const QJsonObject &) {
                        const QString title = result.value("title").toString();
                        if (!title.isEmpty()) {
                            m_titles.insert(blockId, title);
                            rebuildSessions();
                        }
                    });
                    fetchAgent(host, sessionId, blockId);
                    // A status reported before orex connected comes only from here.
                    host->rex->callBlock("program_status", target,
                                    [this, host, blockId](const QJsonObject &result, const QJsonObject &) {
                        const QJsonArray records = result.value("records").toArray();
                        if (!records.isEmpty()) {
                            const QJsonObject record = records.first().toObject();
                            m_programStatus.insert(blockId, record.value("state").toString());
                            m_programs[blockId].app = record.value("effective_app").toString();
                            m_programs[blockId].msg = record.value("msg").toString();
                            m_programs[blockId].updated = record.value("updated_at").toString();
                            programChanged(host, blockId);
                        }
                    });
                }
        rebuildSessions();
    });
}

void Workspace::pickSession(Host *host) {
    if (!m_sessionId.isEmpty())
        return;
    // `wanted` is a label or ID suffix from the command line, or the session
    // that was on screen before a reconnect. Without one, start on the first
    // session of this machine.
    for (const QVariant &s : std::as_const(host->sessions)) {
        const QVariantMap map = s.toMap();
        const QString id = map.value("session_id").toString();
        if ((m_wanted.isEmpty() && host->key == "local") || map.value("label").toString() == m_wanted ||
            (!m_wanted.isEmpty() && id.endsWith(m_wanted)))
            return showSession(id);
    }
    if (host->key == "local") {
        if (host->sessions.isEmpty())
            setStatus(tr("This machine has no Rex sessions. Start one with Ctrl+Shift+N."));
        else if (!m_wanted.isEmpty())
            setStatus(tr("No session here matches “%1” yet.").arg(m_wanted));
    }
}

Workspace::Host *Workspace::hostOf(const QString &sessionId) const {
    for (Host *host : m_hosts)
        for (const QVariant &s : host->sessions)
            if (s.toMap().value("session_id").toString() == sessionId)
                return host;
    return nullptr;
}

void Workspace::setPaneArea(QQuickItem *area) {
    m_area = area;
    // Coming back to orex takes the visible panes back, so they fit this
    // window again. The window alone doesn't tell: one left open on another
    // computer never stops being active, so using orex is what counts.
    if (QQuickWindow *window = area->window()) {
        window->installEventFilter(this);
        connect(window, &QWindow::activeChanged, this, [this, window] {
            if (!window->isActive())
                return;
            m_lastUse.start();
            // The click that activates the window may start a selection.
            // Its press comes right after, and then the release takes them.
            QTimer::singleShot(50, this, &Workspace::takeBack);
        });
    }
    connect(area, &QQuickItem::widthChanged, this, &Workspace::layoutPanes);
    connect(area, &QQuickItem::heightChanged, this, &Workspace::layoutPanes);
    connect(area, &QQuickItem::widthChanged, this, &Workspace::layoutCards);
    connect(area, &QQuickItem::heightChanged, this, &Workspace::layoutCards);
    layoutPanes();
    layoutCards();
}

bool Workspace::inUse() const {
    // Long enough for what a key or click set off, such as opening a session
    // on a slow connection, to come back from the server.
    return m_lastUse.isValid() && m_lastUse.elapsed() < 5000;
}

void Workspace::takeBack() {
    // Not while a mouse button is down: the resize would end a selection
    // being dragged. The release comes here again.
    if (m_lent.isEmpty() || QGuiApplication::mouseButtons() != Qt::NoButton)
        return;
    for (const QString &blockId : m_lent.values()) {
        const Pane pane = m_panes.value(blockId);
        if (pane.stream && pane.terminal && pane.terminal->isVisible()) {
            m_lent.remove(blockId);
            pane.stream->claim();
        }
    }
    for (const QPointer<BlockStream> &watch : std::as_const(m_watches))
        if (watch && m_lent.remove(watch->blockId()))
            watch->claim();
}

bool Workspace::eventFilter(QObject *watched, QEvent *event) {
    bool used = false;
    switch (event->type()) {
    case QEvent::KeyPress:
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonRelease:
    case QEvent::Wheel:
    case QEvent::TouchBegin:
    case QEvent::Drop:
        used = true;
        break;
    case QEvent::MouseMove: {
        // Taking panes back as the pointer comes in gives them their size
        // before a click. A mouse on a desk that trembles isn't use.
        const QPointF at = static_cast<QMouseEvent *>(event)->globalPosition();
        if (!m_lastMove.isValid() || m_lastMove.elapsed() > 1000)
            m_movedFrom = at;
        m_lastMove.start();
        used = (at - m_movedFrom).manhattanLength() >= 8;
        break;
    }
    default:
        break;
    }
    if (used) {
        m_lastUse.start();
        // After the event itself, so a release reaches the program first.
        if (!m_lent.isEmpty())
            QTimer::singleShot(0, this, &Workspace::takeBack);
    }
    return QObject::eventFilter(watched, event);
}

QVariantList Workspace::windows() const {
    QVariantList list;
    for (const QJsonValue &w : m_view.value("windows").toArray()) {
        const QJsonObject window = w.toObject();
        // The tab shows its most urgent pane: blocked, then working, then done.
        QString status, agent;
        for (const QJsonValue &l : window.value("layers").toArray())
            for (const QJsonValue &b : l.toObject().value("blocks").toArray()) {
                const QString blockId = b.toObject().value("block_id").toString();
                if (agent.isEmpty())
                    agent = m_agents.value(blockId);  // the first agent names the tab's icon
                const QString s = statusOf(blockId);
                const auto rank = [](const QString &x) { return x == "blocked" || x == "error" ? 3 : x == "working" ? 2 : x == "done" ? 1 : 0; };
                if (rank(s) > rank(status))
                    status = s;
            }
        list.append(QVariantMap{{"window_id", window.value("window_id").toString()},
                                {"label", window.value("label").toString()}, {"title", tabTitle(m_host, window)},
                                {"name", tabTitleParts(m_host, window).at(0)}, {"detail", tabTitleParts(m_host, window).at(1)},
                                {"status", status}, {"icon", agentIcon(agent)}});
    }
    return list;
}

void Workspace::selectSession(QString sessionId) {
    showSession(sessionId);
    setOverview(false);
}

void Workspace::showSession(QString sessionId) {
    // By value: callers pass m_wanted, which this clears below.
    Host *host = hostOf(sessionId);
    if (!host || sessionId == m_sessionId)
        return;
    closeAllPanes();
    // The overview may be watching the session left; closing it detaches.
    if (m_rex && !m_sessionId.isEmpty() && !(m_overview && pinnedSessions().contains(m_sessionId)))
        m_rex->call("session.detach", {{"session_id", m_sessionId}});
    m_host = host;
    m_rex = host->rex;
    m_sessionId = sessionId;
    m_recent.removeAll(sessionId);
    m_recent.prepend(sessionId);
    m_wanted.clear();
    m_view = {};
    m_revision = -1;
    emit currentSessionChanged();
    // The list already holds this session's view: show its tabs now instead
    // of after a round trip, which matters on a remote host. Panes wait for
    // attach (m_revision stays -1, so its reply lays them out): a block
    // streamed before the session is attached stays blank.
    m_view = host->views.value(sessionId);
    emit viewChanged();
    m_rex->call("session.attach", {{"session_id", sessionId}},
                [this, sessionId](const QJsonObject &view, const QJsonObject &error) {
        if (sessionId != m_sessionId)
            return;
        if (!error.isEmpty())
            return setStatus(error.value("message").toString());
        setStatus(QString());
        applyView(view.contains("view") ? view.value("view").toObject() : view);
        if (!m_pendingFocus.isEmpty())
            m_rex->call("session.focus_block", {{"session_id", sessionId}, {"block_id", std::exchange(m_pendingFocus, {})}});
        if (!m_pendingTab.isEmpty())
            m_rex->call("session.focus_window", {{"session_id", sessionId}, {"window_id", std::exchange(m_pendingTab, {})}});
    });
}

void Workspace::focusPane(const QString &sessionId, const QString &blockId) {
    if (sessionId == m_sessionId) {
        if (m_rex)
            m_rex->call("session.focus_block", {{"session_id", m_sessionId}, {"block_id", blockId}});
        return setOverview(false);
    }
    // Focusing needs the session attached, which selecting it starts.
    m_pendingFocus = blockId;
    selectSession(sessionId);
}

void Workspace::rename(const QString &sessionId, const QString &windowId, const QString &label) {
    Host *host = hostOf(sessionId);
    if (!host)
        return;
    QJsonObject payload{{"session_id", sessionId}, {"label", label}};
    if (!windowId.isEmpty())
        payload.insert("window_id", windowId);
    host->rex->call(windowId.isEmpty() ? "session.set_label" : "session.set_window_label", payload,
                    [this](const QJsonObject &, const QJsonObject &error) {
        if (!error.isEmpty())
            flashStatus(tr("Couldn't rename: %1").arg(error.value("message").toString()));
    });
}

void Workspace::toggleMute(const QString &, const QString &sessionId) {
    const bool muted = !m_muted.contains(sessionId);
    setMuted(sessionId, muted);
    flashStatus(muted ? tr("Notifications muted for this session") : tr("Notifications on for this session"));
}

void Workspace::togglePaneMute(const QString &blockId) {
    const bool muted = !m_muted.contains(blockId);
    setMuted(blockId, muted);
    flashStatus(muted ? tr("Notifications muted for this pane") : tr("Notifications on for this pane"));
}

bool Workspace::isPaneMuted(const QString &blockId) const { return m_muted.contains(blockId); }

void Workspace::setMuted(const QString &id, bool muted) {
    if (muted)
        m_muted.insert(id);
    else
        m_muted.remove(id);
    saveMuted();
    sendMute(id, muted);
    rebuildSessions();
    emit sessionsChanged(); // the list may not change, but mutedSessions did
}

void Workspace::saveMuted() {
    QSettings().setValue("mutedSessions", QStringList(m_muted.cbegin(), m_muted.cend()));
}

// irex-push on this machine keeps the list irex and orex share; when it isn't
// running, orex's own list is all there is. Set pushRelay to point elsewhere.
static QUrl relayUrl(const QString &path) {
    return QUrl(QSettings().value("pushRelay", "http://127.0.0.1:7298").toString() + path);
}

void Workspace::syncMutes() {
    QNetworkReply *reply = m_net->get(QNetworkRequest(relayUrl("/mutes")));
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError)
            return;
        QSet<QString> shared;
        for (const QJsonValue &v : QJsonDocument::fromJson(reply->readAll()).object().value("muted").toArray())
            shared.insert(v.toString());
        // The first time, hand over what orex had muted on its own, so irex gets it too.
        if (!QSettings().value("mutesShared", false).toBool()) {
            for (const QString &id : std::as_const(m_muted))
                if (!shared.contains(id)) {
                    sendMute(id, true);
                    shared.insert(id);
                }
            QSettings().setValue("mutesShared", true);
        }
        // ponytail: irex-push wins, so an unmute made while it was down comes back; queue changes if that bites.
        if (shared == m_muted)
            return;
        m_muted = shared;
        saveMuted();
        rebuildSessions();
        emit sessionsChanged();
    });
}

void Workspace::sendMute(const QString &id, bool muted) {
    QNetworkRequest request(relayUrl("/mutes"));
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    QNetworkReply *reply = m_net->post(request, QJsonDocument(QJsonObject{{"id", id}, {"muted", muted}}).toJson());
    connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
}

void Workspace::focusTab(const QString &sessionId, const QString &windowId) {
    if (sessionId == m_sessionId)
        return selectWindow(windowId);
    m_pendingTab = windowId;
    selectSession(sessionId);
}

void Workspace::selectWindow(const QString &windowId) {
    setOverview(false);
    if (!m_rex || m_sessionId.isEmpty() || windowId == activeWindow())
        return;
    m_rex->call("session.focus_window", {{"session_id", m_sessionId}, {"window_id", windowId}});
}

void Workspace::stepWindow(int delta) {
    const QVariantList list = windows();
    if (list.isEmpty())
        return;
    int i = 0;
    while (i < list.size() && list.at(i).toMap().value("window_id").toString() != activeWindow())
        ++i;
    selectWindow(list.at(((i + delta) % list.size() + list.size()) % list.size()).toMap().value("window_id").toString());
}

void Workspace::stepSession(int delta) {
    // Rex cycles sessions, Activity on or off; Activity lists panes, so take
    // the sessions from the hosts then.
    QStringList ids;
    if (m_activityOnly) {
        for (const Host *host : std::as_const(m_hosts))
            for (const QVariant &s : host->sessions)
                ids.append(s.toMap().value("session_id").toString());
    }
    for (const QVariant &s : std::as_const(m_sessions))
        if (s.toMap().value("kind").toString() == "session")
            ids.append(s.toMap().value("session_id").toString());
    if (ids.isEmpty())
        return;
    const int n = ids.size();
    const int i = qMax(0, ids.indexOf(m_sessionId));
    selectSession(ids.at(((i + delta) % n + n) % n));
}

void Workspace::shutdown() { closeAllPanes(); }

void Workspace::onEvent(Host *host, const QJsonObject &event) {
    const QString type = event.value("type").toString();
    const QJsonObject payload = event.value("payload").toObject();
    if (type == "hosts_changed") {
        if (host->key == "local")
            refreshHosts();
        else
            fetchPeers(host);
    } else if (type == "client_perform_requested") {
        performRequested(host, payload);
    } else if (type == "session_created" || type == "session_moved") {
        refreshSessions(host);
    } else if (type == "session_destroyed") {
        refreshSessions(host);
        const QString closed = payload.value("session_id").toString();
        m_recent.removeAll(closed);
        if (host == m_host && closed == m_sessionId) {
            closeAllPanes();
            m_sessionId.clear();
            m_view = {};
            emit currentSessionChanged();
            emit viewChanged();
            // Go back to the session seen most recently, where its own tab
            // and pane focus are as you left them; else the first one listed.
            // The list still has the closed session until the refresh lands.
            QStringList next = m_recent;
            for (const QVariant &s : std::as_const(m_sessions))
                if (s.toMap().value("kind").toString() == "session")
                    next.append(s.toMap().value("session_id").toString());
            for (const QString &id : std::as_const(next))
                if (id != closed && hostOf(id))
                    return showSession(id);
            setStatus(tr("The session was closed."));
        }
    } else if (type == "session_event") {
        const QJsonObject inner = payload.value("event").toObject();
        const QString innerType = inner.value("type").toString();
        if (innerType == "session_label_changed") {
            refreshSessions(host);
        } else if (innerType == "block_owner_changed") {
            const QJsonObject change = inner.value("payload").toObject();
            const QString blockId = change.value("block_id").toString();
            const QString owner = change.value("owner").toString();
            const bool shown = (host == m_host && payload.value("session_id").toString() == m_sessionId) || onCard(blockId);
            if (shown && !owner.isEmpty() && owner != host->rex->clientId())
                m_lent.insert(blockId);
            else
                m_lent.remove(blockId);
        } else if (innerType == "session_view_changed") {
            const QString sessionId = payload.value("session_id").toString();
            const qint64 revision = inner.value("payload").toObject().value("revision").toInteger();
            // Changes can arrive out of order; only a newer revision means
            // the view we hold is stale.
            if (revision > host->views.value(sessionId).value("revision").toInteger())
                fetchSessionView(host, sessionId);
            if (host == m_host && sessionId == m_sessionId && revision > m_revision)
                fetchView();
        } else if (innerType == "block_event") {
            const QJsonObject block = inner.value("payload").toObject();
            const QString name = block.value("name").toString();
            const QString blockId = block.value("block_id").toString();
            if (name == "title_changed") {
                m_titles.insert(blockId, block.value("payload").toObject().value("title").toString());
                updatePaneSlot(blockId, "title", m_titles.value(blockId));
                programChanged(host, blockId);
            } else if (name == "pwd_changed") {
                QString pwd = block.value("payload").toObject().value("pwd").toString();
                if (pwd.startsWith("file://"))
                    pwd = QUrl(pwd).path();
                if (!pwd.isEmpty() && pwd != m_programs.value(blockId).cwd) {
                    m_programs[blockId].cwd = pwd;
                    programChanged(host, blockId);
                }
            } else if (name == "process_changed") {
                // Someone started or left an agent in this pane.
                fetchAgent(host, payload.value("session_id").toString(), blockId);
            } else if (name == "clipboard_written") {
                clipboardWritten(host, payload.value("session_id").toString(), blockId, block.value("payload").toObject());
            } else if (name == "program_status_changed") {
                const QJsonObject record = block.value("payload").toObject().value("record").toObject();
                const QString now = record.value("state").toString();
                Program &program = m_programs[blockId];
                const bool named = program.app != record.value("effective_app").toString() ||
                                   program.msg != record.value("msg").toString();
                program.app = record.value("effective_app").toString();
                program.msg = record.value("msg").toString();
                const bool again = program.updated != record.value("updated_at").toString() && m_programStatus.value(blockId) == now;
                program.updated = record.value("updated_at").toString();
                programStatusChanged(host, blockId, m_programStatus.value(blockId), now);
                // The same state reported anew, such as the next done: unread again.
                if (again) {
                    rebuildSessions();
                    styleBorder(blockId);
                }
                markSeen();
                if (named)
                    programChanged(host, blockId);
            } else if (name == "program_status_removed") {
                m_programs[blockId].app.clear();
                m_programs[blockId].msg.clear();
                programStatusChanged(host, blockId, m_programStatus.value(blockId), QString());
                programChanged(host, blockId);
            } else if (name == "url_clicked") {
                // Every attached client hears of a click, so open only what a
                // click in orex just asked for, and only web and mail links.
                const QUrl url(block.value("payload").toObject().value("url").toString());
                const bool ours = QDateTime::currentMSecsSinceEpoch() - m_clickedAt.take(blockId) < 3000;
                if (ours && QStringList{"http", "https", "mailto"}.contains(url.scheme()))
                    openLink(host, payload.value("session_id").toString(), blockId, url);
            } else if (name == "desktop_notification") {
                const QJsonObject n = block.value("payload").toObject();
                notify(host, blockId, n.value("title").toString(), n.value("body").toString(), false);
            } else if (name == "progress_report") {
                const QJsonObject p = block.value("payload").toObject();
                if (p.value("state").toString() == "remove")
                    m_progress.remove(blockId);
                else
                    m_progress.insert(blockId, p.toVariantMap());
                updatePaneSlot(blockId, "progress", m_progress.value(blockId));
            } else if (name == "bell") {
                if (!onScreen(blockId)) {
                    m_bells.insert(blockId);
                    rebuildSessions();
                    updatePaneSlot(blockId, "rang", true);
                    if (m_area && m_area->window())
                        m_area->window()->alert(0);
                }
            }
        }
    }
}

void Workspace::refreshSessions(Host *host) {
    host->rex->call("session.list", {}, [this, host](const QJsonObject &result, const QJsonObject &error) {
        if (error.isEmpty())
            setSessions(host, result.value("sessions").toArray());
    });
}

void Workspace::fetchView() {
    // One request at a time; a burst of changes needs only one more fetch.
    if (m_fetching) {
        m_refetch = true;
        return;
    }
    m_fetching = true;
    const QString sessionId = m_sessionId;
    m_rex->call("session.view", {{"session_id", sessionId}},
               [this, sessionId](const QJsonObject &view, const QJsonObject &error) {
        m_fetching = false;
        if (sessionId == m_sessionId && error.isEmpty())
            applyView(view);
        if (std::exchange(m_refetch, false))
            fetchView();
    });
}

void Workspace::applyView(const QJsonObject &view) {
    const qint64 revision = view.value("revision").toInteger();
    if (revision <= m_revision)
        return;
    m_revision = revision;
    m_view = view;
    // Owners may have changed before this view, or while disconnected, with
    // no event to say so.
    m_lent.clear();
    for (const QJsonValue &w : view.value("windows").toArray())
        for (const QJsonValue &layer : w.toObject().value("layers").toArray())
            for (const QJsonValue &b : layer.toObject().value("blocks").toArray()) {
                const QString owner = b.toObject().value("owner").toString();
                if (!owner.isEmpty() && owner != m_rex->clientId())
                    m_lent.insert(b.toObject().value("block_id").toString());
            }
    // An empty session says so in the middle of the window, with a New Tab button.
    emit viewChanged();
    rebuildOverview();
    layoutPanes();
    markSeen();
}

void Workspace::layoutPanes() {
    if (!m_area || m_view.isEmpty())
        return;

    // Every block the session still has, so panes of closed blocks go away
    // while panes in other tabs keep streaming in the background.
    QSet<QString> alive;
    for (const QJsonValue &w : m_view.value("windows").toArray())
        for (const QJsonValue &layer : w.toObject().value("layers").toArray())
            for (const QJsonValue &b : layer.toObject().value("blocks").toArray())
                alive.insert(b.toObject().value("block_id").toString());
    for (const QString &blockId : m_panes.keys())
        if (!alive.contains(blockId))
            closePane(blockId);

    const QJsonObject active = activeWindowObject();
    const QString focusedBlock = active.value("focused_block_id").toString();
    const qreal w = m_area->width(), h = m_area->height();

    // Where each pane goes, in pixels of the pane area, with its stacking
    // order. Layers come back to front, the tiled one first.
    struct Place { QString blockId; QRectF px; qreal z; };
    QList<Place> places;
    QVariantList frames, minimized, dividers;
    m_placed.clear();
    m_layerPanes.clear();

    const QString zoomed = active.value("zoomed_block_id").toString();
    if (!zoomed.isEmpty()) {
        places.append({zoomed, QRectF(0, 0, w, h), 0});
        m_placed.append({zoomed, QRectF(0, 0, 1, 1)});
    } else {
        int index = 0;
        for (const QJsonValue &value : active.value("layers").toArray()) {
            const QJsonObject layer = value.toObject();
            QList<QPair<QString, QRectF>> blocks;
            collectBlocks(layer.value("layout").toObject(), blocks);
            if (layer.value("kind").toString() == "tiled") {
                addDividers(dividers, layer.value("layout").toObject(), [w, h](const QRectF &r) {
                    return QRectF(r.x() * w, r.y() * h, r.width() * w, r.height() * h);
                }, 0.8);
                for (const auto &[blockId, r] : std::as_const(blocks)) {
                    places.append({blockId, withGaps(QRectF(r.x() * w, r.y() * h, r.width() * w, r.height() * h), r), 0});
                    m_placed.append({blockId, r});
                }
                continue;
            }
            ++index;
            const QString layerId = layer.value("layer_id").toString();
            const QString title = layer.value("blocks").toArray().first().toObject().value("label").toString();
            if (layer.value("state").toString() == "minimized") {
                minimized.append(QVariantMap{{"layer_id", layerId}, {"title", title}});
                continue;
            }
            // A floating layer gets a title bar to drag it by; its panes fill
            // the rest of its bounds.
            const QJsonArray b = layer.value("bounds").toArray();
            const QRectF bounds(b.at(0).toDouble(), b.at(1).toDouble(), b.at(2).toDouble(), b.at(3).toDouble());
            const QRectF frame = snapped(QRectF(bounds.x() * w, bounds.y() * h, bounds.width() * w, bounds.height() * h));
            const QRectF inner = frame.adjusted(kFrame, kTitleBar, -kFrame, -kFrame);
            addDividers(dividers, layer.value("layout").toObject(), [bounds, inner](const QRectF &r) {
                return QRectF(inner.x() + (r.x() - bounds.x()) / bounds.width() * inner.width(),
                              inner.y() + (r.y() - bounds.y()) / bounds.height() * inner.height(),
                              r.width() / bounds.width() * inner.width(), r.height() / bounds.height() * inner.height());
            }, index * 10.0 + 1.8);
            bool hasFocus = false;
            DraggedLayer &dragged = m_layerPanes[layerId];
            dragged.frame = frame.topLeft();
            for (const auto &[blockId, r] : std::as_const(blocks)) {
                const QRectF local((r.x() - bounds.x()) / bounds.width(), (r.y() - bounds.y()) / bounds.height(),
                                   r.width() / bounds.width(), r.height() / bounds.height());
                const QRectF px = withGaps(QRectF(inner.x() + local.x() * inner.width(), inner.y() + local.y() * inner.height(),
                                                  local.width() * inner.width(), local.height() * inner.height()), local);
                places.append({blockId, px, index * 10.0 + 1});
                dragged.panes.append({blockId, snapped(px).topLeft()});  // the slot, border included
                m_placed.append({blockId, r});
                hasFocus = hasFocus || blockId == focusedBlock;
            }
            frames.append(QVariantMap{{"layer_id", layerId}, {"title", title}, {"x", frame.x()}, {"y", frame.y()},
                                      {"width", frame.width()}, {"height", frame.height()}, {"z", index * 10.0},
                                      {"focused", hasFocus}});
        }
    }
    if (frames != m_frames || minimized != m_minimized) {
        m_frames = frames;
        m_minimized = minimized;
        emit framesChanged();
    }

    // Only panes that go off screen: hiding one, even for a moment, takes the
    // mouse from it, which would end a selection being dragged there.
    QSet<QString> shown;
    for (const Place &place : std::as_const(places))
        shown.insert(place.blockId);
    for (auto it = m_panes.begin(); it != m_panes.end(); ++it) {
        if (shown.contains(it.key()))
            continue;
        if (it->terminal)
            it->terminal->setVisible(false);
        if (it->border)
            it->border->setVisible(false);
    }

    QVariantList slotList;
    for (const Place &place : std::as_const(places)) {
        const QString blockId = place.blockId;
        // A pane on another machine (`rex split --host`) says which.
        const QString hostLabel = blockHost(m_host, m_sessionId, blockId).value("label").toString();
        const QJsonObject info = blockInfo(m_host, m_sessionId, blockId);
        if (!info.isEmpty() && !drawable(m_host, info)) {
            // Rex can add kinds of pane that aren't terminals; hold the
            // pane's place and say so, rather than stream what isn't there.
            const QRectF slot = snapped(place.px);
            slotList.append(QVariantMap{{"block_id", blockId}, {"x", slot.x()}, {"y", slot.y()}, {"width", slot.width()},
                                        {"height", slot.height()}, {"z", place.z}, {"floating", place.z > 0},
                                        {"title", info.value("label").toString()}, {"name", info.value("label").toString()},
                                        {"host", hostLabel}, {"focused", blockId == focusedBlock},
                                        {"placeholder", tr("orex can't show this kind of pane (%1)")
                                                            .arg(info.value("flavor").toString())}});
            continue;
        }
        Pane &pane = m_panes[blockId];
        if (!pane.stream) {
            pane.terminal = new TerminalItem(m_area);
            // Made here rather than by QML, so give it the pane area's QML
            // context: QML calls on it, such as grabToImage for a drag, need one.
            QQmlEngine::setContextForObject(pane.terminal, QQmlEngine::contextForObject(m_area));
            pane.border = new PaneBorder(m_area);
            pane.terminal->setSelectionColor(QColor(m_theme->surface()));
            pane.terminal->setFontSize(m_fontSize);
            pane.terminal->setProperty("copyOnSelect", m_copyOnSelect);
            pane.terminal->setLook(m_cursorThickness, m_roundCursor, m_boldIsBright);
            pane.stream = new BlockStream(m_rex, m_sessionId, blockId, pane.terminal, this);
            pane.stream->setTheme(m_theme->terminalTheme());
            connect(pane.stream, &BlockStream::ended, this, [this](const QString &reason) {
                // 4000 is how Rex says the pane closed, which the next view
                // shows by itself; anything else is worth saying.
                // A pane that closes before its stream starts, such as the
                // placeholder of a rebuilt layout, ends with "not found".
                if (!reason.startsWith("4000") && !reason.contains("not found"))
                    flashStatus(tr("A pane's stream ended: %1").arg(reason));
            });
            // Pointing at a pane focuses it when that's turned on, but only
            // while orex is the active window and no mouse button is held,
            // so passing over it on the way elsewhere or mid-drag doesn't.
            connect(pane.terminal, &TerminalItem::contextMenuRequested, this,
                    [this, blockId, terminal = pane.terminal](QPointF position) {
                if (!terminal || !m_area)
                    return;
                const QPointF at = terminal->mapToItem(m_area, position);
                emit paneMenuRequested(blockId, at.x(), at.y(), terminal->hasSelection(),
                                       layerOf(blockId).value("kind").toString() == "floating",
                                       !activeWindowObject().value("zoomed_block_id").toString().isEmpty());
            });
            connect(pane.terminal, &TerminalItem::pointerEntered, this, [this, terminal = pane.terminal] {
                // Panes also move under a resting pointer, when another
                // computer showing this session changes the layout.
                if (m_focusFollowsMouse && inUse() && terminal && !terminal->hasActiveFocus() && m_area && m_area->window() &&
                    m_area->window()->isActive() && QGuiApplication::mouseButtons() == Qt::NoButton)
                    terminal->forceActiveFocus(Qt::MouseFocusReason);
            });
            connect(pane.terminal, &TerminalItem::clicked, this, [this, blockId](int column, int row, const QString &mods) {
                m_clickedAt.insert(blockId, QDateTime::currentMSecsSinceEpoch());
                if (BlockStream *stream = m_panes.value(blockId).stream)
                    stream->click(column, row, mods);
            });
            connect(pane.terminal, &TerminalItem::filesDropped, this, [this, blockId](const QStringList &paths, QPoint cell) {
                dropFiles(m_panes.value(blockId).stream, m_host, m_sessionId, paths, cell);
            });
            connect(pane.stream, &BlockStream::uploadsChanged, this, [this, blockId, stream = pane.stream] {
                updatePaneSlot(blockId, "uploads", stream->uploads());
            });
            // A file browser's files and folders can be dragged to other panes.
            pane.terminal->setDragSource(info.value("drag").toBool());
            connect(pane.terminal, &TerminalItem::dragRequested, this, [this, blockId](QPoint cell) {
                offerDrag(blockId, cell);
            });
            connect(pane.terminal, &TerminalItem::itemsDropped, this, [this, blockId](const QByteArray &items, QPoint cell) {
                dropItems(blockId, items, cell);
            });
            connect(pane.terminal, &TerminalItem::pathClicked, this, [this, blockId](const QString &path, bool inApp) {
                openPath(blockId, path, inApp);
            });
            connect(pane.terminal, &TerminalItem::pathHovered, this,
                    [this, blockId, terminal = pane.terminal](const QString &path, QPointF position) {
                m_previewBlock = blockId;
                m_previewPath = path;
                if (path.isEmpty() || !terminal || !m_area) {
                    m_previewTimer.stop();
                    emit pathPreviewHidden();
                    return;
                }
                m_previewAt = terminal->mapToItem(m_area, position);
                m_previewTimer.start();
            });
            connect(pane.stream, &BlockStream::uploadFailed, this, &Workspace::flashStatus);
            connect(pane.terminal, &QQuickItem::activeFocusChanged, this, [this, blockId](bool focused) {
                if (focused && m_bells.remove(blockId)) {
                    rebuildSessions();
                    updatePaneSlot(blockId, "rang", false);
                }
                if (focused && blockId != this->focusedBlock())
                    m_rex->call("session.focus_block", {{"session_id", m_sessionId}, {"block_id", blockId}});
                // Only a click or key in orex counts. Focus also moves when a
                // layout change from another client arrives, and claiming then
                // would pull the pane away from the app you're using.
                if (focused && inUse())
                    takeBack();
            });
        }
        if (!pane.terminal)
            continue;
        const qreal inset = kBorder + kPadding;
        const QRectF slot = snapped(place.px);
        // The title bar takes the top of the pane; the text starts below it.
        const qreal top = kBorder + kHeader;
        QString title = m_titles.value(blockId);
        if (title.isEmpty())
            for (const QJsonValue &l : active.value("layers").toArray())
                for (const QJsonValue &b : l.toObject().value("blocks").toArray())
                    if (b.toObject().value("block_id").toString() == blockId)
                        title = b.toObject().value("label").toString();
        slotList.append(QVariantMap{{"block_id", blockId}, {"x", slot.x()}, {"y", slot.y()}, {"width", slot.width()},
                                 {"height", slot.height()}, {"z", place.z}, {"floating", place.z > 0},
                                 {"title", title}, {"icon", agentIcon(m_agents.value(blockId))},
                                 {"name", headerName(blockId, title)}, {"detail", headerDetail(blockId)},
                                 {"progress", m_progress.value(blockId)}, {"rang", m_bells.contains(blockId)},
                                 {"host", hostLabel}, {"uploads", pane.stream->uploads()},
                                 {"focused", blockId == focusedBlock}});
        const QRectF inner = slot.adjusted(inset, top, -inset, -inset);
        pane.terminal->setPosition(inner.topLeft());
        pane.terminal->setSize(inner.size());
        pane.terminal->setZ(place.z);
        pane.terminal->setVisible(true);
        if (pane.border) {
            pane.border->setPosition(slot.topLeft());
            pane.border->setSize(slot.size());
            // Under the terminal: the border is the pane's card, filled.
            pane.border->setZ(place.z - 0.1);
            pane.border->setVisible(true);
            styleBorder(blockId);
        }
        // Start after the first size is set, so the pty is claimed at the
        // size this pane really has.
        if (!pane.started && !onCard(blockId)) {
            pane.started = true;
            pane.stream->start(inUse());
        }
    }

    // Zooming toggled in the same tab: from the pane's old slot to the whole
    // area, or back. Switching tabs or sessions isn't a zoom.
    const QString windowId = active.value("window_id").toString();
    const QString wasZoomed = std::exchange(m_zoomBlock, zoomed);
    QString zoomBlock;
    QRectF zoomSlot;
    if (std::exchange(m_zoomWindow, windowId) == windowId && wasZoomed != zoomed) {
        zoomBlock = zoomed.isEmpty() ? wasZoomed : zoomed;
        for (const QVariant &v : zoomed.isEmpty() ? slotList : m_paneSlots) {
            const QVariantMap slot = v.toMap();
            if (slot.value("block_id") == zoomBlock)
                zoomSlot = QRectF(slot.value("x").toReal(), slot.value("y").toReal(),
                                  slot.value("width").toReal(), slot.value("height").toReal());
        }
    }

    if (slotList != m_paneSlots || dividers != m_dividers) {
        m_paneSlots = slotList;
        m_dividers = dividers;
        emit paneSlotsChanged();
    }
    // Borders depend on how many panes show, known only now.
    for (const QString &blockId : m_panes.keys())
        styleBorder(blockId);
    if (!zoomSlot.isEmpty()) {
        const QRectF whole(0, 0, w, h);
        if (zoomed.isEmpty())
            emit paneZoomed(zoomBlock, whole, zoomSlot, false);
        else
            emit paneZoomed(zoomBlock, zoomSlot, whole, true);
    }

    if (m_panes.contains(focusedBlock) && m_panes[focusedBlock].terminal && m_panes[focusedBlock].terminal->isVisible())
        m_panes[focusedBlock].terminal->forceActiveFocus();
}

QJsonObject Workspace::activeWindowObject() const {
    for (const QJsonValue &w : m_view.value("windows").toArray())
        if (w.toObject().value("window_id").toString() == activeWindow())
            return w.toObject();
    return {};
}

QString Workspace::focusedBlock() const {
    if (!m_actionTarget.isEmpty())
        return m_actionTarget;
    return activeWindowObject().value("focused_block_id").toString();
}

QJsonObject Workspace::layerOf(const QString &blockId) const {
    for (const QJsonValue &layer : activeWindowObject().value("layers").toArray())
        for (const QJsonValue &b : layer.toObject().value("blocks").toArray())
            if (b.toObject().value("block_id").toString() == blockId)
                return layer.toObject();
    return {};
}

void Workspace::closePane(const QString &blockId) {
    const Pane pane = m_panes.take(blockId);
    if (pane.stream) {
        // On an overview card, the card keeps the block.
        if (onCard(blockId))
            pane.stream->pause();
        else
            pane.stream->stop();
        pane.stream->deleteLater();
    }
    if (pane.terminal)
        pane.terminal->deleteLater();
    if (pane.border)
        pane.border->deleteLater();
}

void Workspace::closeAllPanes() {
    for (const QString &blockId : m_panes.keys())
        closePane(blockId);
}

void Workspace::setDesktopNotifications(bool on) {
    if (on == m_desktopNotifications)
        return;
    m_desktopNotifications = on;
    QSettings().setValue("desktopNotifications", on);
    emit settingsChanged();
}

void Workspace::setCopyOnSelect(bool on) {
    if (on == m_copyOnSelect)
        return;
    m_copyOnSelect = on;
    QSettings().setValue("copyOnSelect", on);
    for (const Pane &pane : std::as_const(m_panes))
        if (pane.terminal)
            pane.terminal->setProperty("copyOnSelect", on);
    emit settingsChanged();
}

void Workspace::applyLook() {
    for (const Pane &pane : std::as_const(m_panes))
        if (pane.terminal)
            pane.terminal->setLook(m_cursorThickness, m_roundCursor, m_boldIsBright);
    emit settingsChanged();
}

void Workspace::setCursorThickness(int pixels) {
    if (pixels == m_cursorThickness)
        return;
    QSettings().setValue("cursorThickness", m_cursorThickness = pixels);
    applyLook();
}

void Workspace::setRoundCursor(bool on) {
    if (on == m_roundCursor)
        return;
    QSettings().setValue("roundCursor", m_roundCursor = on);
    applyLook();
}

void Workspace::setBoldIsBright(bool on) {
    if (on == m_boldIsBright)
        return;
    QSettings().setValue("boldIsBright", m_boldIsBright = on);
    applyLook();
}

void Workspace::setNewSessionFolder(const QString &folder) {
    if (folder.trimmed() == m_newSessionFolder)
        return;
    QSettings().setValue("newSessionFolder", m_newSessionFolder = folder.trimmed());
    emit settingsChanged();
}

static QString autostartFile() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/autostart/orex.desktop";
}

bool Workspace::openAtLogin() const {
    return QFile::exists(autostartFile());
}

void Workspace::setOpenAtLogin(bool on) {
    if (on == openAtLogin())
        return;
    if (!on) {
        QFile::remove(autostartFile());
    } else {
        QDir().mkpath(QFileInfo(autostartFile()).absolutePath());
        QFile file(autostartFile());
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return flashStatus(tr("Couldn't write %1").arg(autostartFile()));
        file.write("[Desktop Entry]\nType=Application\nName=orex\nComment=Rex sessions\nExec=\""
                   + QCoreApplication::applicationFilePath().toUtf8() + "\"\n");
    }
    emit settingsChanged();
}

QVariantList Workspace::remoteHosts() const {
    QVariantList list;
    for (const Host *host : m_hosts)
        if (host->key != "local")
            list.append(QVariantMap{{"key", host->key}, {"label", host->label}, {"endpoint", host->endpoint},
                                    {"connected", !host->paused && host->problem.isEmpty()}, {"paused", host->paused},
                                    {"problem", host->problem}});
    return list;
}

QVariantList Workspace::mutedSessions() const {
    QVariantList list;
    for (const QString &id : m_muted) {
        // A session by its label; a pane by its title, with its session's label as the note.
        QString label = id.right(6), note;
        for (const Host *host : m_hosts) {
            for (const QVariant &s : host->sessions)
                if (s.toMap().value("session_id").toString() == id) {
                    label = s.toMap().value("label").toString();
                    note = host->label;
                }
            for (auto it = host->views.cbegin(); it != host->views.cend(); ++it)
                for (const QJsonValue &w : it.value().value("windows").toArray())
                    for (const QJsonValue &l : w.toObject().value("layers").toArray())
                        for (const QJsonValue &b : l.toObject().value("blocks").toArray())
                            if (b.toObject().value("block_id").toString() == id) {
                                label = m_titles.value(id).isEmpty() ? b.toObject().value("label").toString() : m_titles.value(id);
                                for (const QVariant &s : host->sessions)
                                    if (s.toMap().value("session_id").toString() == it.key())
                                        note = tr("pane in %1").arg(s.toMap().value("label").toString());
                            }
        }
        list.append(QVariantMap{{"key", id}, {"label", label}, {"host_label", note}});
    }
    return list;
}

void Workspace::unmute(const QString &key) {
    if (m_muted.contains(key))
        setMuted(key, false);
}

void Workspace::removeRemoteHost(const QString &hostKey) {
    Host *local = m_hosts.value(0);
    if (!local || hostKey == "local")
        return;
    // hosts_changed brings the removal back, and refreshHosts drops it.
    local->rex->call("hosts.remove", {{"id", hostKey}}, [this](const QJsonObject &, const QJsonObject &error) {
        if (!error.isEmpty())
            flashStatus(tr("Couldn't remove the host: %1").arg(error.value("message").toString()));
    });
}

void Workspace::setFontSize(qreal points) {
    points = qBound<qreal>(6, points, 36);
    if (qFuzzyCompare(points, m_fontSize))
        return;
    m_fontSize = points;
    QSettings().setValue("fontSize", points);
    for (const Pane &pane : std::as_const(m_panes))
        if (pane.terminal)
            pane.terminal->setFontSize(points);
    emit fontSizeChanged();
}

// A hairline that shows on dark and light themes alike: a tenth of the text
// color, the way Rex draws its pane cards.
QColor Workspace::quietLine() const {
    QColor c(m_theme->foreground());
    c.setAlphaF(0.12);
    return c;
}

void Workspace::styleBorder(const QString &blockId) {
    const Pane pane = m_panes.value(blockId);
    if (!pane.border)
        return;
    const QString status = statusOf(blockId);
    const bool focused = blockId == focusedBlock() && m_paneSlots.size() > 1;
    pane.border->setFill(QColor(m_theme->background()));
    if (status == "blocked")
        pane.border->setStyle(QColor(m_theme->red()), 2);
    else if (status == "working")
        pane.border->setStyle(QColor(m_theme->accent()), 2);
    else if (status == "done")
        pane.border->setStyle(QColor(m_theme->green()), focused ? 2 : 1);
    else
        // The focused pane stands out once there's more than one to tell apart.
        pane.border->setStyle(focused ? QColor(m_theme->accent()) : quietLine(), 1);
}

void Workspace::programStatusChanged(Host *host, const QString &blockId, const QString &before, const QString &now) {
    if (now.isEmpty())
        m_programStatus.remove(blockId);
    else
        m_programStatus.insert(blockId, now);
    if (before == now)
        return;
    rebuildSessions();
    styleBorder(blockId);
    // Tabs not on screen have no panes made yet, but their dots still change.
    if (host == m_host)
        emit viewChanged();
    if ((now == "blocked" || now == "done") && before != now)
        notify(host, blockId, now == "blocked" ? tr("Needs you") : tr("Done"), m_titles.value(blockId), now == "blocked");
}

void Workspace::notify(Host *host, const QString &blockId, const QString &heading, const QString &body, bool urgent) {
    // Only when you aren't looking at that pane: orex isn't the active
    // window, or the pane isn't on screen.
    if (onScreen(blockId))
        return;
    QString sessionId, sessionLabel;
    for (auto it = host->views.cbegin(); it != host->views.cend(); ++it)
        for (const QJsonValue &w : it.value().value("windows").toArray())
            for (const QJsonValue &l : w.toObject().value("layers").toArray())
                for (const QJsonValue &b : l.toObject().value("blocks").toArray())
                    if (b.toObject().value("block_id").toString() == blockId)
                        sessionId = it.key();
    for (const QVariant &s : std::as_const(host->sessions))
        if (s.toMap().value("session_id").toString() == sessionId)
            sessionLabel = s.toMap().value("label").toString();
    // Muted sessions still show their status in orex, just never pop up.
    if (!m_desktopNotifications || m_muted.contains(sessionId) || m_muted.contains(blockId))
        return;
    const QString where = host->key == "local" ? sessionLabel : QStringLiteral("%1 · %2").arg(host->label, sessionLabel);
    const QString title = heading.isEmpty() ? where : QStringLiteral("%1: %2").arg(heading, where);

    // notify-send --wait prints the chosen action, so Open can bring you to
    // the pane.
    auto *process = new QProcess(this);
    connect(process, &QProcess::finished, this, [this, process, sessionId, blockId] {
        const bool open = process->readAllStandardOutput().trimmed() == "open";
        process->deleteLater();
        if (!open || sessionId.isEmpty())
            return;
        focusPane(sessionId, blockId);
        if (m_area && m_area->window())
            m_area->window()->requestActivate();
    });
    process->start("notify-send", {"--app-name=orex", "--icon=orex", "--wait", "--action=open=" + tr("Open"),
                                   urgent ? "--urgency=critical" : "--urgency=normal", title, body});
}

void Workspace::clipboardWritten(Host *host, const QString &sessionId, const QString &blockId, const QJsonObject &copy) {
    // A program copied with OSC 52, such as Claude Code copying what you
    // selected in it. Only orex can put it on this machine's clipboard. Only
    // panes on screen may, so a background session or another machine can't
    // quietly replace what you copied.
    if (host != m_host || sessionId != m_sessionId || !m_panes.contains(blockId))
        return;
    auto put = [this](const QString &text) {
        QGuiApplication::clipboard()->setText(text, QClipboard::Clipboard);
        if (QGuiApplication::clipboard()->supportsSelection())
            QGuiApplication::clipboard()->setText(text, QClipboard::Selection);
        flashStatus(text.size() == 1 ? tr("Copied 1 character") : tr("Copied %1 characters").arg(text.size()));
    };
    if (copy.contains("text"))
        return put(copy.value("text").toString());
    if (copy.value("bytes").toInteger() <= 0 || !copy.contains("id"))
        return;
    // Too large for the event: read it in parts, all from the same copy.
    auto text = std::make_shared<QString>();
    auto readFrom = std::make_shared<std::function<void(qint64)>>();
    const qint64 id = copy.value("id").toInteger();
    *readFrom = [this, sessionId, blockId, id, text, readFrom, put](qint64 offset) {
        m_rex->callBlock("clipboard_read",
                    {{"session_id", sessionId}, {"block_id", blockId},
                     {"args", QJsonObject{{"id", id}, {"offset", offset}, {"max_bytes", 1 << 20}}}},
                    [text, readFrom, put, offset](const QJsonObject &part, const QJsonObject &error) {
            if (!error.isEmpty())
                return;
            const QString data = part.value("data").toString();
            text->append(data);
            if (part.value("eof").toBool() || data.isEmpty())
                put(*text);
            else
                (*readFrom)(offset + data.toUtf8().size());
        });
    };
    (*readFrom)(0);
}

void Workspace::setFocusFollowsMouse(bool on) {
    if (on == m_focusFollowsMouse)
        return;
    m_focusFollowsMouse = on;
    QSettings().setValue("focusFollowsMouse", on);
    emit focusFollowsMouseChanged();
}

void Workspace::flashStatus(const QString &status) {
    setStatus(status);
    QTimer::singleShot(4000, this, [this, status] {
        if (m_status == status)
            setStatus(QString());
    });
}

void Workspace::setStatus(const QString &status) {
    if (status == m_status)
        return;
    m_status = status;
    emit statusChanged();
}

QVariantList Workspace::actions() const {
    // Shortcuts follow Ghostty's Linux defaults where Ghostty has the same
    // action, and Rex.app's (with Cmd as Ctrl+Shift) where it doesn't.
    // Actions marked "qml" need a dialog, so Main.qml runs them.
    struct A { const char *id, *title, *shortcut; };
    static const A list[] = {
        {"palette", QT_TR_NOOP("Command Palette…"), "Ctrl+Shift+P"},
        {"session.switch", QT_TR_NOOP("Change Session…"), "Ctrl+Shift+K"},
        {"activity", QT_TR_NOOP("Agent Activity…"), "Ctrl+Shift+A"},
        {"overview", QT_TR_NOOP("Overview of Pinned Tabs and Sessions"), "Ctrl+Shift+G"},
        {"tab.pin", QT_TR_NOOP("Pin Tab to Overview, or Unpin"), ""},
        {"session.pin", QT_TR_NOOP("Pin Session to Overview, or Unpin"), ""},
        {"session.new", QT_TR_NOOP("New Session"), "Ctrl+Shift+N"},
        {"session.next", QT_TR_NOOP("Next Session"), "Ctrl+Shift+Down"},
        {"session.previous", QT_TR_NOOP("Previous Session"), "Ctrl+Shift+Up"},
        {"session.rename", QT_TR_NOOP("Rename Session…"), ""},
        {"session.close", QT_TR_NOOP("Close Session"), ""},
        {"undo.close", QT_TR_NOOP("Reopen Closed Pane, Tab, or Session"), "Ctrl+Shift+Z"},
        {"navigate.back", QT_TR_NOOP("Navigate Back"), "Ctrl+Shift+Left"},
        {"navigate.forward", QT_TR_NOOP("Navigate Forward"), "Ctrl+Shift+Right"},
        {"tab.new", QT_TR_NOOP("New Tab"), "Ctrl+Shift+T"},
        {"tab.next", QT_TR_NOOP("Next Tab"), "Ctrl+Tab"},
        {"tab.previous", QT_TR_NOOP("Previous Tab"), "Ctrl+Shift+Tab"},
        {"tab.move.left", QT_TR_NOOP("Move Tab Left"), "Ctrl+Shift+PgUp"},
        {"tab.move.right", QT_TR_NOOP("Move Tab Right"), "Ctrl+Shift+PgDown"},
        {"tab.rename", QT_TR_NOOP("Rename Tab…"), ""},
        {"tab.close", QT_TR_NOOP("Close Tab"), ""},
        {"pane.split.right", QT_TR_NOOP("Split Pane Right"), "Ctrl+Shift+O"},
        {"pane.split.down", QT_TR_NOOP("Split Pane Down"), "Ctrl+Shift+E"},
        {"pane.split.left", QT_TR_NOOP("Split Pane Left"), ""},
        {"pane.split.up", QT_TR_NOOP("Split Pane Up"), ""},
        {"pane.file_browser", QT_TR_NOOP("Open File Browser"), ""},
        {"pane.close", QT_TR_NOOP("Close Pane"), "Ctrl+Shift+W"},
        {"pane.close_others", QT_TR_NOOP("Close Other Panes"), ""},
        {"pane.zoom", QT_TR_NOOP("Zoom Pane"), "Ctrl+Shift+Return"},
        {"pane.focus.left", QT_TR_NOOP("Focus Pane Left"), "Ctrl+Alt+Left"},
        {"pane.focus.right", QT_TR_NOOP("Focus Pane Right"), "Ctrl+Alt+Right"},
        {"pane.focus.up", QT_TR_NOOP("Focus Pane Up"), "Ctrl+Alt+Up"},
        {"pane.focus.down", QT_TR_NOOP("Focus Pane Down"), "Ctrl+Alt+Down"},
        {"pane.focus_next", QT_TR_NOOP("Focus Next Pane"), ""},
        {"pane.focus_previous", QT_TR_NOOP("Focus Previous Pane"), ""},
        {"pane.move.left", QT_TR_NOOP("Move Pane Left"), "Ctrl+Alt+Shift+Left"},
        {"pane.move.right", QT_TR_NOOP("Move Pane Right"), "Ctrl+Alt+Shift+Right"},
        {"pane.move.up", QT_TR_NOOP("Move Pane Up"), "Ctrl+Alt+Shift+Up"},
        {"pane.move.down", QT_TR_NOOP("Move Pane Down"), "Ctrl+Alt+Shift+Down"},
        {"pane.resize.left", QT_TR_NOOP("Resize Pane Left"), "Alt+Shift+Left"},
        {"pane.resize.right", QT_TR_NOOP("Resize Pane Right"), "Alt+Shift+Right"},
        {"pane.resize.up", QT_TR_NOOP("Resize Pane Up"), "Alt+Shift+Up"},
        {"pane.resize.down", QT_TR_NOOP("Resize Pane Down"), "Alt+Shift+Down"},
        {"pane.float", QT_TR_NOOP("Float Pane"), "Ctrl+Alt+Return"},
        {"pane.new_floating", QT_TR_NOOP("New Floating Pane"), ""},
        {"pane.minimize_floating", QT_TR_NOOP("Minimize Floating Window"), "Ctrl+Alt+M"},
        {"pane.minimize_all_floating", QT_TR_NOOP("Minimize or Restore Floating Windows"), "Ctrl+Alt+Shift+Return"},
        {"sidebar.toggle", QT_TR_NOOP("Show or Hide Sessions"), "Ctrl+Shift+B"},
        {"sidebar.activity", QT_TR_NOOP("Toggle Activity"), "Ctrl+Shift+."},
        {"sidebar.activity.by_priority", QT_TR_NOOP("Show Activity by Priority"), ""},
        {"sidebar.activity.by_session", QT_TR_NOOP("Show Activity by Session"), ""},
        {"sidebar.activity.idle", QT_TR_NOOP("Include Idle Processes in Activity: Turn On or Off"), ""},
        {"sidebar.filter", QT_TR_NOOP("Filter Tabs…"), "Ctrl+Alt+F"},
        {"focus.follows_mouse", QT_TR_NOOP("Focus Follows Mouse: Turn On or Off"), ""},
        {"session.mute", QT_TR_NOOP("Mute or Unmute Session Notifications"), ""},
        {"forward.close", QT_TR_NOOP("Close Port Forward"), ""},
        {"host.add", QT_TR_NOOP("Add Remote Host…"), ""},
        {"pair", QT_TR_NOOP("Pair a Device…"), ""},
        {"settings", QT_TR_NOOP("Settings…"), "Ctrl+,"},
        {"font.bigger", QT_TR_NOOP("Bigger Text"), "Ctrl+="},
        {"font.smaller", QT_TR_NOOP("Smaller Text"), "Ctrl+-"},
        {"font.reset", QT_TR_NOOP("Default Text Size"), "Ctrl+0"},
        {"help", QT_TR_NOOP("Keyboard Shortcuts"), "Ctrl+Shift+/"},
    };
    // A shortcut you set in Settings replaces the default; an empty one unbinds it.
    QSettings settings;
    QVariantList out;
    for (const A &a : list) {
        const QString key = QStringLiteral("shortcuts/") + a.id;
        const QString shortcut = settings.contains(key) ? settings.value(key).toString() : QString(a.shortcut);
        out.append(QVariantMap{{"id", a.id}, {"title", tr(a.title)}, {"shortcut", shortcut},
                               {"default", a.shortcut}});
    }
    return out;
}

QString Workspace::setShortcut(const QString &id, const QString &shortcut) {
    // Keys belong to one action: whichever had them gives them up.
    QSettings settings;
    QString displaced;
    for (const QVariant &v : actions()) {
        const QVariantMap a = v.toMap();
        const QString other = a.value("id").toString();
        if (!shortcut.isEmpty() && other != id && a.value("shortcut").toString() == shortcut) {
            settings.setValue(QStringLiteral("shortcuts/") + other, QString());
            displaced = a.value("title").toString();
        }
        if (other == id) {
            if (shortcut == a.value("default").toString())
                settings.remove(QStringLiteral("shortcuts/") + id);
            else
                settings.setValue(QStringLiteral("shortcuts/") + id, shortcut);
        }
    }
    emit shortcutsChanged();
    return displaced;
}

void Workspace::resetShortcuts() {
    QSettings().remove(QStringLiteral("shortcuts"));
    emit shortcutsChanged();
}

QString Workspace::keySequence(int key, int modifiers) const {
    // A modifier alone isn't a shortcut yet.
    if (key == Qt::Key_Control || key == Qt::Key_Shift || key == Qt::Key_Alt || key == Qt::Key_Meta ||
        key == Qt::Key_unknown || key == 0)
        return {};
    return QKeySequence(QKeyCombination(Qt::KeyboardModifiers(modifiers), Qt::Key(key)))
        .toString(QKeySequence::PortableText);
}

Workspace::Host *Workspace::hostByKey(const QString &key) const {
    for (Host *host : m_hosts)
        if (host->key == key)
            return host;
    return m_hosts.isEmpty() ? nullptr : m_hosts.first();
}

void Workspace::newSession(const QString &hostKey, const QString &label) {
    Host *host = hostByKey(hostKey);
    if (!host)
        return;
    setOverview(false);
    auto create = [this, rex = host->rex, label](const QJsonObject &shell) {
        QJsonObject args{{"initial_windows", QJsonArray{QJsonObject{{"layout", shell}}}}};
        if (!label.isEmpty())
            args.insert("label", label);
        rex->call("session.create", args,
                  [this](const QJsonObject &result, const QJsonObject &error) {
            // The new session reaches the list through session_created a
            // moment later; select it once the list has it.
            if (error.isEmpty())
                m_wanted = result.value("session_id").toString();
            else
                flashStatus(tr("Couldn't start a session: %1").arg(error.value("message").toString()));
        });
    };
    // On this machine it starts in the folder Settings names, if any. On the
    // host on screen it starts where the pane you're in is, like a new tab;
    // another machine has no such directory.
    QString folder = m_newSessionFolder;
    if (folder == "~" || folder.startsWith("~/"))
        folder = QDir::homePath() + folder.mid(1);
    if (host->key == "local" && !folder.isEmpty())
        create({{"block", QJsonObject{{"flavor", "com.superlogical.terminal.shell"}, {"options", QJsonObject{{"cwd", folder}}}}}});
    else if (host == m_host)
        withNewShell(create);
    else
        create({{"block", QJsonObject{{"flavor", "com.superlogical.terminal.shell"}}}});
}

void Workspace::openFolder(const QString &dir) {
    Host *local = m_hosts.value(0);
    if (!local || !m_localListed) {
        m_pendingFolder = dir;
        return;
    }
    setOverview(false);
    const QJsonObject shell{{"block", QJsonObject{{"flavor", "com.superlogical.terminal.shell"},
                                                  {"options", QJsonObject{{"cwd", dir}}}}}};
    auto failed = [this, dir](const QJsonObject &error) {
        flashStatus(tr("Couldn't open %1: %2").arg(QDir(dir).dirName(), error.value("message").toString()));
    };
    if (m_host == local && !m_sessionId.isEmpty()) {
        local->rex->call("session.new_window", {{"session_id", m_sessionId}, {"layout", shell}, {"focus", true}},
                         [failed](const QJsonObject &, const QJsonObject &error) {
            if (!error.isEmpty())
                failed(error);
        });
        return;
    }
    local->rex->call("session.create", {{"initial_windows", QJsonArray{QJsonObject{{"layout", shell}}}}},
                     [this, failed](const QJsonObject &result, const QJsonObject &error) {
        if (!error.isEmpty())
            return failed(error);
        // The new session reaches the list a moment later; select it then.
        m_wanted = result.value("session_id").toString();
    });
}

void Workspace::newTab(const QString &sessionId) {
    Host *host = hostOf(sessionId);
    if (!host)
        return;
    setOverview(false);
    auto open = [this, host, sessionId](const QJsonObject &layout) {
        host->rex->call("session.new_window", {{"session_id", sessionId}, {"layout", layout}, {"focus", true}},
                        [this](const QJsonObject &, const QJsonObject &error) {
            if (!error.isEmpty())
                flashStatus(tr("Couldn't open a tab: %1").arg(error.value("message").toString()));
        });
        // A tab for a session in the list opens it there.
        if (sessionId != m_sessionId)
            selectSession(sessionId);
    };
    if (sessionId == m_sessionId)
        withNewShell(open);
    else
        open({{"block", QJsonObject{{"flavor", "com.superlogical.terminal.shell"}}}});
}

void Workspace::closeTab(const QString &sessionId, const QString &windowId) {
    Host *host = hostOf(sessionId);
    if (!host || windowId.isEmpty())
        return;
    // A session's last tab takes the session with it, and only a session
    // closed with its tab still in it can come back. Kept empty, it stays.
    if (!m_keepEmpty && host->views.value(sessionId).value("windows").toArray().size() <= 1)
        return closeSession(sessionId);
    m_undoHost = host;
    host->rex->call("session.close_window",
                    {{"session_id", sessionId}, {"window_id", windowId}, {"undoable_for_secs", m_undoSecs}});
    if (m_undoSecs > 0)
        emit closedForUndo(tr("Tab closed"));
}

void Workspace::closeSession(const QString &sessionId) {
    Host *host = hostOf(sessionId);
    if (!host)
        return;
    m_undoHost = host;
    host->rex->call("session.destroy", {{"session_id", sessionId}, {"undoable_for_secs", m_undoSecs}},
                    [this](const QJsonObject &, const QJsonObject &error) {
        if (!error.isEmpty())
            flashStatus(tr("Couldn't close the session: %1").arg(error.value("message").toString()));
    });
    if (m_undoSecs > 0)
        emit closedForUndo(tr("Session closed"));
}

void Workspace::undoClose() {
    Host *host = m_undoHost ? m_undoHost : m_host;
    if (!host)
        return;
    host->rex->call("client.undo_close", {}, [this](const QJsonObject &result, const QJsonObject &error) {
        if (!error.isEmpty())
            return flashStatus(error.value("code").toString() == "not_found" ? tr("Nothing to reopen")
                                                                             : error.value("message").toString());
        const QString sessionId = result.value("session_id").toString();
        // A session that came back is attached like a new one.
        if (!sessionId.isEmpty() && sessionId != m_sessionId) {
            if (hostOf(sessionId))
                selectSession(sessionId);
            else
                m_wanted = sessionId;
        }
    });
}

void Workspace::withNewShell(std::function<void(const QJsonObject &)> then, const QString &flavor) {
    const QString session = m_sessionId, block = focusedBlock();
    // A new pane runs where the pane in front runs, unless a menu picked a
    // host ("" for the session's own server). Only there is its folder any use.
    const QString from = m_host ? blockInfo(m_host, session, block).value("host").toString() : QString();
    const QString host = m_newShellHost.value_or(from);
    // ponytail: "host" in a layout node isn't in Rex's docs, but its CLI's
    // --host works this way; session.new_block + move_block if it goes.
    auto shellIn = [host, from, flavor](const QString &cwd) {
        QJsonObject block{{"flavor", flavor}};
        if (!host.isEmpty())
            block.insert("host", host);
        // A file browser calls its starting folder working_dir.
        if (!cwd.isEmpty() && host == from)
            block.insert("options", QJsonObject{{flavor.endsWith(".browser") ? "working_dir" : "cwd", cwd}});
        return QJsonObject{{"block", block}};
    };
    if (session.isEmpty() || block.isEmpty() || host != from)
        return then(shellIn({}));
    const QJsonObject target{{"session_id", session}, {"block_id", block}, {"args", QJsonObject{}}};
    // The shell's own report (OSC 7) is best, but only shells set up for it
    // send one, so fall back to the directory of the program in front.
    m_rex->callBlock("pwd", target, [this, target, then, shellIn](const QJsonObject &result, const QJsonObject &) {
        QString pwd = result.value("pwd").toString();
        if (pwd.startsWith("file://"))
            pwd = QUrl(pwd).toLocalFile();
        if (!pwd.isEmpty())
            return then(shellIn(pwd));
        m_rex->callBlock("process", target, [then, shellIn](const QJsonObject &process, const QJsonObject &) {
            QString cwd = process.value("foreground").toObject().value("cwd").toString();
            if (cwd.isEmpty())
                cwd = process.value("child").toObject().value("cwd").toString();
            then(shellIn(cwd));
        });
    });
}

static QString neighborIn(const QList<QPair<QString, QRectF>> &placed, const QString &blockId, const QString &direction) {
    QRectF from;
    for (const auto &[id, r] : placed)
        if (id == blockId)
            from = r;
    if (from.isNull())
        return {};
    // The pane that shares the edge on that side and overlaps it the most.
    constexpr qreal eps = 0.01;
    QString best;
    qreal bestOverlap = 0;
    for (const auto &[id, r] : placed) {
        if (id == blockId)
            continue;
        qreal overlap = 0;
        if (direction == "left" && qAbs(r.right() - from.left()) < eps)
            overlap = qMin(r.bottom(), from.bottom()) - qMax(r.top(), from.top());
        else if (direction == "right" && qAbs(r.left() - from.right()) < eps)
            overlap = qMin(r.bottom(), from.bottom()) - qMax(r.top(), from.top());
        else if (direction == "up" && qAbs(r.bottom() - from.top()) < eps)
            overlap = qMin(r.right(), from.right()) - qMax(r.left(), from.left());
        else if (direction == "down" && qAbs(r.top() - from.bottom()) < eps)
            overlap = qMin(r.right(), from.right()) - qMax(r.left(), from.left());
        if (overlap > bestOverlap) {
            bestOverlap = overlap;
            best = id;
        }
    }
    return best;
}

QString Workspace::neighbor(const QString &blockId, const QString &direction) const {
    return neighborIn(m_placed, blockId, direction);
}

QString Workspace::cardNeighbor(const QString &pin, const QString &direction) const {
    return neighborIn(m_placedCards, pin, direction);
}

void Workspace::perform(const QString &id, const QVariant &arg) {
    // Settings of orex itself, so they work with no session at all.
    if (id == "font.bigger" || id == "font.smaller" || id == "font.reset") {
        setFontSize(id == "font.reset" ? 12 : m_fontSize + (id == "font.bigger" ? 1 : -1));
        flashStatus(tr("Text size %1 pt").arg(m_fontSize));
        return;
    }
    if (id == "focus.follows_mouse") {
        setFocusFollowsMouse(!m_focusFollowsMouse);
        flashStatus(m_focusFollowsMouse ? tr("Focus follows the mouse: on") : tr("Focus follows the mouse: off"));
        return;
    }
    // The rest act on what's behind the overview, so show that first.
    if (m_overview && id != "session.new" && id != "undo.close")
        return setOverview(false);
    if (id == "session.pin" || id == "tab.pin") {
        const QString pin = id == "tab.pin" ? activeWindow() : m_sessionId;
        if (!pin.isEmpty()) {
            togglePinned(pin);
            flashStatus(m_pinned.contains(pin) ? tr("Pinned to the overview") : tr("Unpinned from the overview"));
        }
        return;
    }
    if (id == "session.mute") {
        if (m_host && !m_sessionId.isEmpty())
            toggleMute(m_host->key, m_sessionId);
        return;
    }
    // New sessions go to the host on screen, or this machine.
    if (id == "session.new")
        return newSession(m_host ? m_host->key : QString());
    if (id == "undo.close")
        return undoClose();
    if (id == "navigate.back" || id == "navigate.forward")
        return navigate(id == "navigate.back");
    if (!m_rex || (m_sessionId.isEmpty() && id != "session.new"))
        return;
    const QString session = m_sessionId;
    const QString block = focusedBlock();
    const QJsonObject window = activeWindowObject();
    auto call = [this](const QString &method, QJsonObject payload) {
        m_rex->call(method, payload, [this, method](const QJsonObject &, const QJsonObject &error) {
            // A target that's already gone, such as a tab closed twice in a
            // row, ended up the way the action wanted.
            // A key pressed twice before the first change reached orex, such
            // as floating a pane that is already floating, isn't worth a word.
            const QString message = error.value("message").toString();
            if (!error.isEmpty() && error.value("code").toString() != "not_found" &&
                !message.contains("already in") && !message.contains("no windows") &&
                !message.contains("no longer attached"))
                flashStatus(tr("%1 failed: %2").arg(method, error.value("message").toString()));
        });
    };
    // Pane and tab actions need a tab; a session can be left with none.
    const bool noTabs = m_view.value("windows").toArray().isEmpty() || activeWindow().isEmpty();
    if ((id.startsWith("pane.") || (id.startsWith("tab.") && id != "tab.new")) && noTabs) {
        flashStatus(tr("This session has no tabs. Press Ctrl+Shift+T for a new one."));
        return;
    }
    if (id.startsWith("pane.") && id != "pane.new_floating" && block.isEmpty()) {
        flashStatus(tr("This tab has no focused pane."));
        return;
    }

    if (id == "session.next" || id == "session.previous") {
        stepSession(id == "session.next" ? 1 : -1);
    } else if (id == "session.rename") {
        call("session.set_label", {{"session_id", session}, {"label", arg.toString()}});
    } else if (id == "session.close") {
        closeSession(session);
    } else if (id == "tab.new") {
        newTab(session);
    } else if (id == "tab.next" || id == "tab.previous") {
        stepWindow(id == "tab.next" ? 1 : -1);
    } else if (id == "tab.goto") {
        const QVariantList list = windows();
        const int index = arg.toInt() - 1;
        if (index >= 0 && index < list.size())
            selectWindow(list.at(index).toMap().value("window_id").toString());
    } else if (id == "tab.move.left" || id == "tab.move.right") {
        // Rex places a tab before another, or last when none is named. At
        // either end there is nowhere further to go.
        const QVariantList list = windows();
        auto idAt = [&list](int i) { return list.at(i).toMap().value("window_id").toString(); };
        int from = 0;
        while (from < list.size() && idAt(from) != activeWindow())
            ++from;
        const int to = from + (id == "tab.move.left" ? -1 : 1);
        if (from == list.size() || to < 0 || to >= list.size())
            return;
        QJsonObject move{{"session_id", session}, {"window_id", activeWindow()}};
        const int before = to < from ? to : to + 1;
        if (before < list.size())
            move.insert("before_window_id", idAt(before));
        call("session.move_window", move);
    } else if (id == "tab.rename") {
        call("session.set_window_label", {{"session_id", session}, {"window_id", activeWindow()}, {"label", arg.toString()}});
    } else if (id == "tab.close") {
        closeTab(session, activeWindow());
    } else if (id.startsWith("pane.split.")) {
        const QString side = id.section('.', 2);
        withNewShell([=](const QJsonObject &layout) {
            call("session.new_split", {{"session_id", session}, {"anchor_id", block},
                                       {"direction", side == "left" || side == "right" ? "horizontal" : "vertical"},
                                       {"side", side == "left" || side == "up" ? "before" : "after"},
                                       {"layout", layout}, {"focus", true}});
        });
    } else if (id == "pane.file_browser") {
        if (!hasFileBrowser())
            return flashStatus(tr("This Rex server is too old for a file browser"));
        // Beside the pane, in its folder on its machine, as a split would be.
        withNewShell([=](const QJsonObject &layout) {
            call("session.new_split", {{"session_id", session}, {"anchor_id", block}, {"direction", "horizontal"},
                                       {"side", "after"}, {"layout", layout}, {"focus", true}});
        }, "com.superlogical.fs.browser");
    } else if (id == "pane.close") {
        m_undoHost = m_host;
        call("block.close", {{"session_id", session}, {"block_id", block}, {"undoable_for_secs", m_undoSecs}});
        if (m_undoSecs > 0)
            emit closedForUndo(tr("Pane closed"));
    } else if (id == "pane.close_others") {
        for (const auto &[other, r] : std::as_const(m_placed))
            if (other != block)
                call("block.close", {{"session_id", session}, {"block_id", other}});
    } else if (id == "pane.zoom") {
        const bool zoomed = !window.value("zoomed_block_id").toString().isEmpty();
        call("session.zoom_block", {{"session_id", session}, {"block_id", block}, {"zoom", !zoomed}});
    } else if (id.startsWith("pane.focus.")) {
        call("session.focus_direction", {{"session_id", session}, {"direction", id.section('.', 2)}});
    } else if (id == "pane.focus_next") {
        call("session.focus_next_pane", {{"session_id", session}, {"wrap", true}});
    } else if (id == "pane.focus_previous") {
        call("session.focus_previous_pane", {{"session_id", session}, {"wrap", true}});
    } else if (id.startsWith("pane.move.")) {
        const QString other = neighbor(block, id.section('.', 2));
        if (!other.isEmpty())
            call("session.swap_blocks", {{"session_id", session}, {"block_id", block}, {"other_block_id", other}});
    } else if (id.startsWith("pane.resize.")) {
        const QString dir = id.section('.', 2);
        const bool forward = dir == "right" || dir == "down";
        if (const auto pick = borderToMove(layerOf(block).value("layout").toObject(), block, dir)) {
            // A held key repeats faster than the server answers, so a press
            // goes on from the ratio the one before it asked for.
            const QString split = pick->before + pick->after;
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            const auto [asked, at] = m_lastResize.value(split);
            const qreal from = now - at < 1000 ? asked : pick->ratio;
            // ponytail: 5% of the split a press; a Settings value if that's too coarse.
            const qreal ratio = qBound(0.1, from + (forward ? 0.05 : -0.05), 0.9);
            m_lastResize.insert(split, {ratio, now});
            resizeSplit(pick->before, pick->after, pick->sideBySide, ratio);
        }
    } else if (id == "pane.float") {
        const QJsonObject layer = layerOf(block);
        QString tiledAnchor;
        int nonEmptyLayers = 0;
        for (const QJsonValue &l : window.value("layers").toArray()) {
            const QJsonArray blocks = l.toObject().value("blocks").toArray();
            if (!blocks.isEmpty())
                ++nonEmptyLayers;
            if (l.toObject().value("kind").toString() == "tiled" && !blocks.isEmpty())
                tiledAnchor = blocks.first().toObject().value("block_id").toString();
        }
        const int layerSize = layer.value("blocks").toArray().size();
        auto floatIt = [=] {
            call("session.float_block", {{"session_id", session}, {"block_id", block},
                                         {"bounds", QJsonArray{0.15, 0.12, 0.7, 0.7}}});
        };
        if (layer.value("kind").toString() == "tiled") {
            // Rex docks a pane only beside another pane in the layout, so the
            // layout's last pane must stay: floating it would leave nothing
            // for any floating pane to dock back beside.
            if (layerSize <= 1) {
                flashStatus(tr("This is the last pane in the layout, so it stays docked. "
                               "Split it first, or use a new floating pane."));
                return;
            }
            floatIt();
        } else if (!tiledAnchor.isEmpty()) {
            // Docking puts the pane back beside the first pane of the layout.
            call("session.move_block", {{"session_id", session}, {"block_id", block}, {"anchor_block_id", tiledAnchor},
                                        {"direction", "horizontal"}, {"side", "after"}});
        } else if (nonEmptyLayers == 1) {
            // The layout is empty and every pane sits in this one floating
            // layer, which Rex can neither dock into nor float out of. Rebuild
            // it as a real layout first; then float the pane if it had company.
            rebuildAsLayout(window, layer, layerSize > 1 ? std::function<void()>(floatIt) : std::function<void()>());
        } else {
            flashStatus(tr("Rex can't dock a pane into an empty layout while other floating windows are open."));
        }
    } else if (id == "pane.new_floating") {
        withNewShell([=](const QJsonObject &layout) {
            call("session.new_layer", {{"session_id", session}, {"bounds", QJsonArray{0.2, 0.15, 0.6, 0.6}},
                                       {"layout", layout}, {"focus", true}});
        });
    } else if (id == "pane.minimize_floating") {
        const QJsonObject layer = layerOf(block);
        if (layer.value("kind").toString() != "tiled" && !layer.isEmpty())
            setLayerMinimized(layer.value("layer_id").toString(), true);
    } else if (id == "pane.minimize_all_floating") {
        // Minimize them all, or bring them all back when none is showing.
        const bool anyShowing = !m_frames.isEmpty();
        for (const QJsonValue &l : window.value("layers").toArray())
            if (l.toObject().value("kind").toString() != "tiled")
                setLayerMinimized(l.toObject().value("layer_id").toString(), anyShowing);
    }
}

void Workspace::rebuildAsLayout(const QJsonObject &window, const QJsonObject &layer, std::function<void()> then) {
    // Rex docks a pane only beside another pane, so a tab whose layout is
    // empty can't take one back. Build the same panes in a new tab instead:
    // start it with a placeholder shell, move each pane in beside the one
    // before it (side by side or stacked, as they were), close the
    // placeholder, and let the emptied old tab close by itself. The new tab
    // then takes the old one's name and place.
    QList<QPair<QString, QRectF>> blocks;
    collectBlocks(layer.value("layout").toObject(), blocks);
    if (blocks.isEmpty())
        return;
    const QString session = m_sessionId;
    const QString oldWindow = window.value("window_id").toString();
    const QString label = window.value("label").toString();
    QString nextWindow;
    const QJsonArray windows = m_view.value("windows").toArray();
    for (int i = 0; i + 1 < windows.size(); ++i)
        if (windows.at(i).toObject().value("window_id").toString() == oldWindow)
            nextWindow = windows.at(i + 1).toObject().value("window_id").toString();

    auto fail = [this](const QJsonObject &error) {
        flashStatus(tr("Couldn't rebuild the layout: %1").arg(error.value("message").toString()));
    };
    const QJsonObject shell{{"block", QJsonObject{{"flavor", "com.superlogical.terminal.shell"}}}};
    m_rex->call("session.new_window", {{"session_id", session}, {"layout", shell}, {"focus", true}},
                [=, this](const QJsonObject &created, const QJsonObject &error) {
        if (!error.isEmpty())
            return fail(error);
        const QString newWindow = created.value("window_id").toString();
        const QString placeholder = created.value("block_ids").toArray().first().toString();
        auto step = std::make_shared<std::function<void(int)>>();
        *step = [=, this](int i) {
            if (i == blocks.size()) {
                m_rex->call("block.close", {{"session_id", session}, {"block_id", placeholder}});
                m_rex->call("session.set_window_label", {{"session_id", session}, {"window_id", newWindow}, {"label", label}});
                QJsonObject move{{"session_id", session}, {"window_id", newWindow}};
                if (!nextWindow.isEmpty())
                    move.insert("before_window_id", nextWindow);
                m_rex->call("session.move_window", move, [then](const QJsonObject &, const QJsonObject &) {
                    if (then)
                        then();
                });
                return;
            }
            const QRectF r = blocks.at(i).second;
            const QRectF before = i > 0 ? blocks.at(i - 1).second : QRectF();
            const bool sideBySide = i == 0 || r.left() >= before.right() - 0.001;
            m_rex->call("session.move_block", {{"session_id", session}, {"block_id", blocks.at(i).first},
                                               {"anchor_block_id", i == 0 ? placeholder : blocks.at(i - 1).first},
                                               {"direction", sideBySide ? "horizontal" : "vertical"}, {"side", "after"}},
                        [=](const QJsonObject &, const QJsonObject &error) {
                if (!error.isEmpty())
                    return fail(error);
                (*step)(i + 1);
            });
        };
        (*step)(0);
    });
}

void Workspace::performOnPane(const QString &blockId, const QString &id) {
    const Pane pane = m_panes.value(blockId);
    if (id == "pane.copy") {
        if (pane.terminal)
            pane.terminal->copySelection();
        return;
    }
    if (id == "pane.paste") {
        if (pane.terminal)
            pane.terminal->paste();
        return;
    }
    // Everything else acts on "the focused pane"; for this one call, that's
    // the pane the menu belongs to, whatever the server last heard.
    m_actionTarget = blockId;
    perform(id);
    m_actionTarget.clear();
}

QVariantList Workspace::paneHosts(const QString &blockId) const {
    // Older servers don't say where a block runs, so they get none of this.
    if (!m_host || m_host->rex->revision() < 52 || m_host->peers.isEmpty())
        return {};
    const QString runsOn = blockInfo(m_host, m_sessionId, blockId).value("host").toString();
    QVariantList list;
    if (!runsOn.isEmpty())
        list.append(QVariantMap{{"id", ""}, {"label", m_host->label}});
    QList<QJsonObject> peers = m_host->peers.values();
    std::sort(peers.begin(), peers.end(), [](const QJsonObject &a, const QJsonObject &b) {
        return a.value("label").toString().localeAwareCompare(b.value("label").toString()) < 0;
    });
    for (const QJsonObject &peer : std::as_const(peers))
        if (peer.value("id").toString() != runsOn)
            list.append(QVariantMap{{"id", peer.value("id").toString()}, {"label", peer.value("label").toString()}});
    return list;
}

void Workspace::openOnHost(const QString &blockId, const QString &id, const QString &host) {
    m_newShellHost = host;
    performOnPane(blockId, id);
    m_newShellHost.reset();
}

void Workspace::moveLayer(const QString &layerId, qreal x, qreal y) {
    if (!m_area || m_area->width() <= 0 || m_area->height() <= 0)
        return;
    for (const QJsonValue &l : activeWindowObject().value("layers").toArray()) {
        const QJsonObject layer = l.toObject();
        if (layer.value("layer_id").toString() != layerId)
            continue;
        const QJsonArray b = layer.value("bounds").toArray();
        const qreal bw = b.at(2).toDouble(), bh = b.at(3).toDouble();
        // The server refuses bounds that leave the window.
        const qreal fx = qBound(0.0, x / m_area->width(), 1.0 - bw);
        const qreal fy = qBound(0.0, y / m_area->height(), 1.0 - bh);
        m_rex->call("session.resize_layer", {{"session_id", m_sessionId}, {"layer_id", layerId},
                                            {"bounds", QJsonArray{fx, fy, bw, bh}}});
    }
}

void Workspace::dragLayer(const QString &layerId, qreal x, qreal y) {
    const auto it = m_layerPanes.constFind(layerId);
    if (it == m_layerPanes.constEnd())
        return;
    // Whole-pixel steps keep the text sharp while it moves.
    const QPointF offset(qRound(x - it->frame.x()), qRound(y - it->frame.y()));
    for (const auto &[blockId, origin] : it->panes) {
        const Pane pane = m_panes.value(blockId);
        if (pane.terminal)
            pane.terminal->setPosition(origin + offset + QPointF(kBorder + kPadding, kBorder + kHeader));
        if (pane.border)
            pane.border->setPosition(origin + offset);
    }
    // The drag handles follow too.
    QVariantList slotList = m_paneSlots;
    for (QVariant &v : slotList) {
        QVariantMap slot = v.toMap();
        for (const auto &[blockId, origin] : it->panes)
            if (slot.value("block_id").toString() == blockId) {
                slot.insert("x", origin.x() + offset.x());
                slot.insert("y", origin.y() + offset.y());
            }
        v = slot;
    }
    m_paneSlots = slotList;
    emit paneSlotsChanged();
}

void Workspace::updatePaneSlot(const QString &blockId, const QString &key, const QVariant &value) {
    // Titles change often (some programs animate them), so this touches only
    // the one entry, not the layout, which would also move focus around.
    QVariantList slotList = m_paneSlots;
    for (QVariant &v : slotList) {
        QVariantMap slot = v.toMap();
        if (slot.value("block_id").toString() != blockId || slot.value(key) == value)
            continue;
        slot.insert(key, value);
        v = slot;
        m_paneSlots = slotList;
        emit paneSlotsChanged();
        return;
    }
}

QQuickItem *Workspace::paneItem(const QString &blockId) const {
    return m_panes.value(blockId).terminal;
}

void Workspace::dropPane(const QString &blockId, const QString &targetId, const QString &zone) {
    if (!m_rex || blockId.isEmpty() || targetId.isEmpty() || blockId == targetId)
        return;
    auto report = [this](const QJsonObject &, const QJsonObject &error) {
        if (!error.isEmpty())
            flashStatus(tr("Couldn't move the pane: %1").arg(error.value("message").toString()));
    };
    if (zone == "center") {
        m_rex->call("session.swap_blocks", {{"session_id", m_sessionId}, {"block_id", blockId}, {"other_block_id", targetId}},
                    report);
        return;
    }
    // The same rule as floating: moving the layout's last pane into a
    // floating window would leave nothing to dock back beside.
    const QJsonObject from = layerOf(blockId), to = layerOf(targetId);
    if (from.value("kind").toString() == "tiled" && to.value("kind").toString() != "tiled" &&
        from.value("blocks").toArray().size() <= 1) {
        flashStatus(tr("This is the last pane in the layout, so it stays docked."));
        return;
    }
    const bool sideways = zone == "left" || zone == "right";
    m_rex->call("session.move_block", {{"session_id", m_sessionId}, {"block_id", blockId}, {"anchor_block_id", targetId},
                                       {"direction", sideways ? "horizontal" : "vertical"},
                                       {"side", zone == "left" || zone == "up" ? "before" : "after"}},
                report);
}

void Workspace::dropTab(const QString &windowId, const QString &targetId, const QString &zone) {
    if (!m_rex || windowId.isEmpty() || targetId.isEmpty() || zone == "center")
        return;
    // ponytail: only the tab's layout moves; a floating pane stays behind and keeps that tab open.
    QStringList blocks;
    for (const QJsonValue &w : m_view.value("windows").toArray())
        if (w.toObject().value("window_id").toString() == windowId)
            for (const QJsonValue &l : w.toObject().value("layers").toArray())
                if (l.toObject().value("kind").toString() == "tiled")
                    for (const QJsonValue &b : l.toObject().value("blocks").toArray())
                        blocks.append(b.toObject().value("block_id").toString());
    if (blocks.isEmpty() || blocks.contains(targetId))
        return;
    // The first pane goes on the side it was dropped on, the rest after it in
    // a row, one at a time. The emptied tab closes by itself.
    const QString session = m_sessionId;
    const bool sideways = zone == "left" || zone == "right";
    auto step = std::make_shared<std::function<void(int)>>();
    *step = [=, this](int i) {
        if (i == blocks.size())
            return;
        m_rex->call("session.move_block", {{"session_id", session}, {"block_id", blocks.at(i)},
                                           {"anchor_block_id", i == 0 ? targetId : blocks.at(i - 1)},
                                           {"direction", sideways ? "horizontal" : "vertical"},
                                           {"side", i == 0 && (zone == "left" || zone == "up") ? "before" : "after"}},
                    [=, this](const QJsonObject &, const QJsonObject &error) {
            if (!error.isEmpty())
                return flashStatus(tr("Couldn't move the tab: %1").arg(error.value("message").toString()));
            (*step)(i + 1);
        });
    };
    (*step)(0);
}

void Workspace::paneToTab(const QString &blockId) {
    if (!m_rex || blockId.isEmpty())
        return;
    // Rex can't put a pane in a tab of its own, only beside another pane: open
    // a tab with a placeholder shell, move the pane in beside it, close the shell.
    // ponytail: the new tab goes last; move_window it next to the old one if that's missed.
    const QString session = m_sessionId;
    auto fail = [this](const QJsonObject &error) {
        flashStatus(tr("Couldn't make a tab of the pane: %1").arg(error.value("message").toString()));
    };
    const QJsonObject shell{{"block", QJsonObject{{"flavor", "com.superlogical.terminal.shell"}}}};
    m_rex->call("session.new_window", {{"session_id", session}, {"layout", shell}, {"focus", true}},
                [=, this](const QJsonObject &created, const QJsonObject &error) {
        if (!error.isEmpty())
            return fail(error);
        const QString placeholder = created.value("block_ids").toArray().first().toString();
        m_rex->call("session.move_block", {{"session_id", session}, {"block_id", blockId}, {"anchor_block_id", placeholder}},
                    [=, this](const QJsonObject &, const QJsonObject &error) {
            // Moved or not, the placeholder goes: a failed move leaves the pane where it was.
            m_rex->call("block.close", {{"session_id", session}, {"block_id", placeholder}});
            if (!error.isEmpty())
                fail(error);
        });
    });
}

void Workspace::addRemoteHost(const QString &label, const QString &address) {
    const QString name = label.trimmed(), where = address.trimmed();
    if (name.isEmpty() || where.isEmpty())
        return emit hostAddFinished(false, tr("Give the host a name and an address."));
    for (const Host *host : std::as_const(m_hosts))
        if (host->label.compare(name, Qt::CaseInsensitive) == 0)
            return emit hostAddFinished(false, tr("A host named “%1” already exists.").arg(name));
    Host *local = m_hosts.value(0);
    if (!local)
        return emit hostAddFinished(false, tr("This machine's Rex server isn't connected."));

    // A throwaway connection proves the address answers as a Rex server
    // that lets us in, before anything is saved.
    auto *probe = new RexClient(this);
    auto *timeout = new QTimer(probe);
    timeout->setSingleShot(true);
    auto finish = [this, probe](bool ok, const QString &message) {
        if (probe->property("done").toBool())
            return;
        probe->setProperty("done", true);
        probe->deleteLater();
        emit hostAddFinished(ok, message);
    };
    // A bare host name tries three endpoints at up to 5 seconds each.
    timeout->start(20000);
    connect(timeout, &QTimer::timeout, this, [finish, where] {
        finish(false, tr("%1 didn't answer in time.").arg(where));
    });
    connect(probe, &RexClient::closed, this, [finish](const QString &reason) {
        finish(false, tr("Couldn't connect: %1").arg(reason));
    });
    connect(probe, &RexClient::ready, this, [this, finish, local, name, where, probe] {
        if (probe->property("done").toBool())
            return;
        const QJsonObject host{{"id", "host:" + QUuid::createUuidV7().toString(QUuid::WithoutBraces)},
                               {"label", name},
                               {"endpoints", QJsonArray{where}},
                               {"added_from", QSysInfo::machineHostName()}};
        local->rex->call("hosts.put", {{"host", host}}, [finish, name](const QJsonObject &, const QJsonObject &error) {
            if (!error.isEmpty())
                return finish(false, tr("Connected, but couldn't save the host: %1").arg(error.value("message").toString()));
            // hosts_changed brings it into the sidebar.
            finish(true, tr("Added %1.").arg(name));
        });
    });
    probe->open(where);
}

void Workspace::resizeSplit(const QString &beforeBlock, const QString &afterBlock, bool sideBySide, qreal ratio) {
    if (!m_rex || beforeBlock.isEmpty() || afterBlock.isEmpty())
        return;
    // The server finds the innermost split with these blocks on either side.
    m_rex->call("session.resize_pane", {{"session_id", m_sessionId}, {"before_block_id", beforeBlock},
                                        {"after_block_id", afterBlock},
                                        {"direction", sideBySide ? "horizontal" : "vertical"},
                                        {"ratio", qBound(0.1, ratio, 0.9)}},
                [this](const QJsonObject &, const QJsonObject &error) {
        if (!error.isEmpty())
            flashStatus(tr("Couldn't resize: %1").arg(error.value("message").toString()));
    });
}

void Workspace::dockLayer(const QString &layerId) {
    // The frame's button docks its own panes, whichever pane has focus; going
    // through "the focused pane" would float a pane of the layout instead.
    for (const QJsonValue &l : activeWindowObject().value("layers").toArray())
        if (l.toObject().value("layer_id").toString() == layerId)
            for (const QJsonValue &b : l.toObject().value("blocks").toArray())
                performOnPane(b.toObject().value("block_id").toString(), "pane.float");
}

void Workspace::raiseLayer(const QString &layerId) {
    m_rex->call("session.raise_layer", {{"session_id", m_sessionId}, {"layer_id", layerId}});
}

void Workspace::setLayerMinimized(const QString &layerId, bool minimized) {
    m_rex->call("session.set_layer_state", {{"session_id", m_sessionId}, {"layer_id", layerId},
                                           {"state", minimized ? "minimized" : "normal"}, {"focus", !minimized}});
}

void Workspace::showPathPreview() {
    BlockStream *stream = m_panes.value(m_previewBlock).stream;
    if (!stream || m_previewPath.isEmpty())
        return;
    const QString block = m_previewBlock, path = m_previewPath, name = QFileInfo(QDir::cleanPath(path)).fileName();
    const TerminalItem *terminal = m_panes.value(block).terminal;
    const bool shift = terminal && terminal->programTakesMouse();
    static const QStringList images{"png", "jpg", "jpeg", "gif", "webp", "svg", "bmp"};
    if (!images.contains(QFileInfo(path).suffix().toLower()))
        return emit pathPreview(name, QString(), shift, m_previewAt.x(), m_previewAt.y());
    stream->download(path, [this, block, path, name, shift](const QString &file, const QString &) {
        if (block != m_previewBlock || path != m_previewPath)
            return; // the pointer has moved on
        emit pathPreview(name, file.isEmpty() ? QString() : QUrl::fromLocalFile(file).toString(), shift,
                         m_previewAt.x(), m_previewAt.y());
    });
}

void Workspace::setKeepEmptySessions(bool on) {
    if (on == m_keepEmpty)
        return;
    m_keepEmpty = on;
    QSettings().setValue("sessions/keepEmpty", on);
    emit settingsChanged();
}

void Workspace::setUndoSeconds(int seconds) {
    seconds = qBound(0, seconds, 600);
    if (seconds == m_undoSecs)
        return;
    m_undoSecs = seconds;
    QSettings().setValue("undo/seconds", seconds);
    emit settingsChanged();
}

void Workspace::dropFiles(BlockStream *stream, const Host *host, const QString &sessionId, const QStringList &paths, QPoint cell) {
    if (!stream || !host)
        return;
    const QString blockId = stream->blockId();
    const QJsonObject info = blockInfo(host, sessionId, blockId);
    if (!info.contains("drop")) {
        // A server from before drops takes files the old way; a newer one
        // leaves drop out of a block that takes nothing.
        if (host->rex->revision() < 52)
            return stream->upload(paths);
        return flashStatus(tr("This pane doesn't take files"));
    }
    const QJsonArray takes = info.value("drop").toArray();
    QStringList accepted;
    for (const QString &path : paths) {
        const bool folder = QFileInfo(path).isDir();
        if (takes.contains(folder ? "directory" : "file"))
            accepted << path;
        else
            flashStatus(folder ? tr("This pane doesn't take folders, such as %1").arg(QFileInfo(path).fileName())
                               : tr("This pane doesn't take files, such as %1").arg(QFileInfo(path).fileName()));
    }
    if (!accepted.isEmpty())
        stream->drop(accepted, cell, runsHere(host, sessionId, blockId));
}

// What another pane makes of a machine: two blocks are on one machine when
// these match. A block with no host_id runs on its session's server.
static QString machineOf(const QJsonObject &info, const QString &serverKey) {
    const QString id = info.value("host_id").toString();
    return id.isEmpty() ? "server:" + serverKey : id;
}

void Workspace::offerDrag(const QString &blockId, QPoint cell) {
    if (!m_host)
        return;
    Host *host = m_host;
    const QString session = m_sessionId;
    host->rex->callBlock("drag", {{"session_id", session}, {"block_id", blockId},
                                  {"args", QJsonObject{{"at", QJsonObject{{"x", cell.x()}, {"y", cell.y()}}}}}},
                         [this, host, session, blockId](const QJsonObject &result, const QJsonObject &) {
        const QJsonArray items = result.value("items").toArray();
        TerminalItem *terminal = m_panes.value(blockId).terminal;
        if (items.isEmpty() || !terminal || host != m_host || session != m_sessionId)
            return;
        // Other apps get the files themselves, when they're on this machine.
        QList<QUrl> urls;
        if (runsHere(host, session, blockId))
            for (const QJsonValue &item : items)
                if (!item.toObject().value("path").toString().isEmpty())
                    urls << QUrl::fromLocalFile(item.toObject().value("path").toString());
        const QJsonObject offer{{"session_id", session}, {"block_id", blockId},
                                {"machine", machineOf(blockInfo(host, session, blockId), host->key)}, {"items", items}};
        terminal->offerDrag(QJsonDocument(offer).toJson(QJsonDocument::Compact), urls);
    });
}

void Workspace::dropItems(const QString &blockId, const QByteArray &json, QPoint cell) {
    const QJsonObject offer = QJsonDocument::fromJson(json).object();
    BlockStream *stream = m_panes.value(blockId).stream;
    const QString from = offer.value("block_id").toString();
    if (!stream || !m_host || from == blockId)
        return;
    // ponytail: only between panes of the session on screen, which is all a
    // drag inside one orex window can reach.
    if (offer.value("session_id").toString() != m_sessionId)
        return flashStatus(tr("Drag items between panes of one session"));
    const QJsonObject info = blockInfo(m_host, m_sessionId, blockId);
    const QJsonArray takes = info.value("drop").toArray();
    QJsonArray items;
    for (const QJsonValue &item : offer.value("items").toArray())
        if (takes.contains(item.toObject().value("kind")))
            items.append(item);
    if (items.isEmpty())
        return flashStatus(tr("This pane doesn't take these"));
    stream->dropItems(from, items, cell, offer.value("machine").toString() == machineOf(info, m_host->key));
}

void Workspace::openInApp(BlockStream *stream, const QString &path) {
    const QString name = QFileInfo(path).fileName();
    flashStatus(tr("Opening %1…").arg(name));
    // Fetched from the pane's machine, so a path on m5 works too.
    stream->download(path, [this, name](const QString &file, const QString &error) {
        if (!error.isEmpty())
            return flashStatus(tr("Couldn't open %1: %2").arg(name, error));
        QDesktopServices::openUrl(QUrl::fromLocalFile(file));
    });
}

void Workspace::openPath(const QString &blockId, const QString &path, bool inApp) {
    BlockStream *stream = m_panes.value(blockId).stream;
    if (!stream || !m_host)
        return;
    m_previewTimer.stop();
    emit pathPreviewHidden();
    const QString name = QFileInfo(path).fileName();
    auto failed = [this, name](const QString &why) { flashStatus(tr("Couldn't open %1: %2").arg(name, why)); };
    // The server opens only its own machine's files beside a pane, so a pane
    // that runs on another host (`rex split --host`) gets the desktop's app.
    if (inApp || m_host->rex->revision() < 64 || !blockHost(m_host, m_sessionId, blockId).isEmpty())
        return openInApp(stream, path);
    RexClient *rex = m_rex;
    const QString session = m_sessionId;
    auto open = [this, rex = QPointer<RexClient>(rex), session, blockId, failed](const QString &kind, const QJsonValue &path) {
        if (!rex)
            return;
        const QJsonObject item{{"kind", kind}, {"path", path}};
        // The next file takes the place of the last one, if that's still on
        // screen: it opens beside it, which then closes. The server picks the
        // block by type, so the old one's open method might be the wrong one.
        const QString last = m_openedBlock;
        const bool replace = last != blockId && std::any_of(m_placed.cbegin(), m_placed.cend(),
                                                            [&last](const auto &placed) { return placed.first == last; });
        rex->call("session.open_items", {{"session_id", session}, {"opener", replace ? last : blockId},
                                         {"items", QJsonArray{item}}},
                  [this, rex, session, last, replace, failed](const QJsonObject &opened, const QJsonObject &error) {
            if (!error.isEmpty())
                return failed(error.value("message").toString());
            m_openedBlock = opened.value("block_id").toString();
            if (replace && rex)
                rex->call("block.close", {{"session_id", session}, {"block_id", last}});
        });
    };
    // open_items takes absolute paths only. download_begin answers with one,
    // found from the program's directory; its ticket goes unused. It refuses a
    // folder, so list_dir answers for those.
    const QJsonObject args{{"ref", "download:" + QUuid::createUuid().toString(QUuid::WithoutBraces)}, {"path", path}};
    rex->callBlock("download_begin", {{"session_id", session}, {"block_id", blockId}, {"args", args}},
                   [rex = QPointer<RexClient>(rex), session, blockId, path, open, failed](const QJsonObject &file, const QJsonObject &error) {
        if (error.isEmpty())
            return open("file", file.value("path"));
        if (!rex)
            return;
        const QString why = error.value("message").toString();
        rex->callBlock("list_dir", {{"session_id", session}, {"block_id", blockId},
                                    {"args", QJsonObject{{"path", path}, {"limit", 1}}}},
                       [open, failed, why](const QJsonObject &folder, const QJsonObject &error) {
            if (!error.isEmpty() || folder.value("status").toString() != "ok")
                return failed(why);
            open("directory", folder.value("path"));
        });
    });
}

void Workspace::cancelUpload(const QString &blockId, int id) {
    if (BlockStream *stream = m_panes.value(blockId).stream)
        stream->cancelUpload(id);
}

bool Workspace::runsHere(const Host *host, const QString &sessionId, const QString &blockId) const {
    const QString hostId = blockInfo(host, sessionId, blockId).value("host_id").toString();
    if (!hostId.isEmpty() && !m_localHostId.isEmpty())
        return hostId == m_localHostId;
    return host->key == "local" && blockHost(host, sessionId, blockId).isEmpty();
}

// A web server that a program on another machine runs on its localhost
// isn't reachable from here, so its link opens through a forward to it,
// kept until orex quits.
void Workspace::openLink(Host *host, const QString &sessionId, const QString &blockId, const QUrl &url) {
    static const QStringList loopback{"localhost", "127.0.0.1", "::1", "0.0.0.0"};
    if (runsHere(host, sessionId, blockId) || !url.scheme().startsWith("http") || !loopback.contains(url.host())) {
        QDesktopServices::openUrl(url);
        return;
    }
    // A block run with --host has that machine's localhost, so the forward
    // goes through its server rather than the session's.
    const QJsonObject runsOn = blockHost(host, sessionId, blockId);
    const QString endpoint = runsOn.isEmpty() ? host->endpoint : runsOn.value("endpoints").toArray().first().toString();
    const QString label = runsOn.isEmpty() ? host->label : runsOn.value("label").toString();
    if (endpoint.isEmpty())
        return flashStatus(tr("Couldn't forward %1: %2 isn't in the host list any more").arg(url.authority(), label));
    auto through = [url](const QUrl &forward) {
        QUrl local = url;
        local.setHost(forward.host());
        local.setPort(forward.port());
        return local;
    };
    const QString key = endpoint + ' ' + QString::number(url.port(url.scheme() == "https" ? 443 : 80));
    if (m_forwards.contains(key)) {
        // ponytail: a click while the forward is still starting is dropped.
        if (m_forwards.value(key).isValid())
            QDesktopServices::openUrl(through(m_forwards.value(key)));
        return;
    }
    m_forwards.insert(key, QUrl());
    auto *process = new QProcess(this);
    process->setObjectName("forward");
    process->setProperty("key", key);
    process->setProperty("title", tr("%1 on %2").arg(url.authority(), label));
    connect(process, &QProcess::readyReadStandardOutput, this, [=, this] {
        const QUrl forward(QString::fromUtf8(process->readAllStandardOutput()).section('\n', 0, 0).trimmed());
        if (forward.port() < 0 || m_forwards.value(key).isValid())
            return;
        m_forwards.insert(key, forward);
        emit forwardsChanged();
        QDesktopServices::openUrl(through(forward));
    });
    auto ended = [=, this] {
        if (!m_forwards.value(key).isValid()) {
            const QString why = QString::fromUtf8(process->readAllStandardError()).trimmed().section('\n', 0, 0);
            flashStatus(tr("Couldn't forward %1 from %2: %3").arg(url.authority(), label,
                                                                    why.isEmpty() ? process->errorString() : why));
        }
        if (m_forwards.take(key).isValid())
            emit forwardsChanged();
        process->deleteLater();
    };
    connect(process, &QProcess::finished, this, ended);
    connect(process, &QProcess::errorOccurred, this, [=](QProcess::ProcessError e) { if (e == QProcess::FailedToStart) ended(); });
    QStringList args{"-S", endpoint, "forward", "open", "--url-only"};
    // The forward's block stays in the session, on the server that has it.
    if (!sessionId.isEmpty() && runsOn.isEmpty())
        args << "-s" << sessionId;
    process->start("rex", args << url.toString());
}

QVariantList Workspace::forwards() const {
    QVariantList list;
    for (QProcess *process : findChildren<QProcess *>("forward", Qt::FindDirectChildrenOnly)) {
        const QUrl at = m_forwards.value(process->property("key").toString());
        if (at.isValid())
            list.append(QVariantMap{{"id", process->property("key")}, {"title", process->property("title")},
                                    {"shortcut", at.authority()}});
    }
    return list;
}

void Workspace::closeForward(const QString &id) {
    // Asked to stop, rex closes the forward and exits, and the process's
    // end takes it out of forwards().
    for (QProcess *process : findChildren<QProcess *>("forward", Qt::FindDirectChildrenOnly))
        if (process->property("key").toString() == id)
            process->terminate();
}

void Workspace::performRequested(Host *host, const QJsonObject &request) {
    // The caller waits for the answer, and so does every later request to
    // orex, so answer before anything slow.
    auto reply = [rex = QPointer<RexClient>(host->rex), callId = request.value("call_id").toString()](
                     const QString &code = {}, const QString &message = {}) {
        if (!rex)
            return;
        QJsonObject answer{{"call_id", callId}};
        if (code.isEmpty())
            answer.insert("result", QJsonValue::Null);
        else
            answer.insert("error", QJsonObject{{"code", code}, {"message", message}});
        rex->call("client.reply", answer);
    };
    const QString action = request.value("action").toString();
    if (action != "client.url.open")
        return reply("not_supported", tr("orex has no action %1").arg(action));
    const QUrl url(request.value("args").toObject().value("url").toString());
    const QString sessionId = request.value("session_id").toString();
    const QString blockId = request.value("block_id").toString();
    if (QStringList{"http", "https", "mailto"}.contains(url.scheme())) {
        openLink(host, sessionId.isEmpty() && host == m_host ? m_sessionId : sessionId, blockId, url);
        return reply();
    }
    if (!url.isLocalFile())
        return reply("refused", tr("orex opens web, mail, and file links only"));
    // A link from afar doesn't get to run anything here.
    auto runnable = [](const QString &file) {
        const QFileInfo info(file);
        return info.suffix().compare("desktop", Qt::CaseInsensitive) == 0 || (info.isFile() && info.isExecutable());
    };
    const QString name = url.fileName();
    // A request with no block, such as `rex open` outside any terminal, is
    // the server's own machine's.
    if (blockId.isEmpty() ? host->key == "local" : runsHere(host, sessionId, blockId)) {
        if (runnable(url.toLocalFile()))
            return reply("refused", tr("%1 could run a program, so orex won't open it").arg(name));
        QDesktopServices::openUrl(url);
        return reply();
    }
    // Another machine's file comes over first, through the terminal that asked.
    reply();
    flashStatus(tr("Opening %1…").arg(name));
    BlockStream::download(host->rex, this, sessionId, blockId,
                          url.toLocalFile(), [this, name, runnable](const QString &file, const QString &error) {
        if (!error.isEmpty())
            return flashStatus(tr("Couldn't open %1: %2").arg(name, error));
        if (runnable(file))
            return flashStatus(tr("%1 could run a program, so orex didn't open it").arg(name));
        QDesktopServices::openUrl(QUrl::fromLocalFile(file));
    });
}

void Workspace::navigate(bool back) {
    RexClient *rex = m_rex ? m_rex : m_hosts.isEmpty() ? nullptr : m_hosts.first()->rex;
    if (!rex)
        return;
    // Pressed again where the last step landed (or before the view caught up
    // with it), it goes on; anywhere else, it starts over from here.
    const bool going = !m_navBlock.isEmpty() &&
                       (focusedBlock() == m_navBlock || QDateTime::currentMSecsSinceEpoch() - m_navAt < 1500);
    if (!going) {
        m_forward.clear();
        m_navCursor = -1;
    }
    m_navAt = QDateTime::currentMSecsSinceEpoch();
    if (!back) {
        if (m_forward.isEmpty())
            return flashStatus(tr("Nothing to go forward to"));
        const auto [session, block] = m_forward.takeLast();
        m_navBlock = block;
        // Focusing it is a new step in the server's history, so Back starts
        // from there again.
        m_navCursor = -1;
        return focusPane(session, block);
    }
    QJsonObject args;
    if (m_navCursor >= 0)
        args.insert("cursor", m_navCursor);
    const QPair<QString, QString> here{m_sessionId, focusedBlock()};
    rex->call("focus_history.reverse", args, [this, here](const QJsonObject &result, const QJsonObject &error) {
        if (!error.isEmpty())
            return flashStatus(error.value("message").toString());
        if (!result.value("reversed").toBool())
            return flashStatus(tr("Nothing to go back to"));
        if (!here.second.isEmpty())
            m_forward.append(here);
        m_navCursor = result.value("cursor").toInteger();
        m_navBlock = result.value("block_id").toString();
        m_navAt = QDateTime::currentMSecsSinceEpoch();
        // The server has moved focus, and switched that session's tab; a
        // session that isn't on screen still has to be shown.
        const QString session = result.value("session_id").toString();
        if (session != m_sessionId)
            selectSession(session);
    });
}

// A QR code for text, as a PNG data URL: dark modules on white, with the
// quiet zone scanners need.
static QString qrDataUrl(const QString &text) {
    QRcode *code = QRcode_encodeString(text.toUtf8().constData(), 0, QR_ECLEVEL_M, QR_MODE_8, 1);
    if (!code)
        return {};
    constexpr int quiet = 4;
    QImage image(code->width + 2 * quiet, code->width + 2 * quiet, QImage::Format_RGB32);
    image.fill(Qt::white);
    for (int y = 0; y < code->width; ++y)
        for (int x = 0; x < code->width; ++x)
            if (code->data[y * code->width + x] & 1)
                image.setPixel(x + quiet, y + quiet, qRgb(0, 0, 0));
    QRcode_free(code);
    QByteArray png;
    QBuffer buffer(&png);
    image.scaled(image.width() * 8, image.height() * 8).save(&buffer, "PNG");
    return QStringLiteral("data:image/png;base64,") + QString::fromLatin1(png.toBase64());
}

QString Workspace::pairAddress() const {
    const QString saved = QSettings().value("pairing/address").toString();
    return saved.isEmpty() ? m_tailnetUrl : saved;
}

void Workspace::updatePairing() {
    const QString address = pairAddress();
    m_pairingQr = address.isEmpty() ? QString() : qrDataUrl(address);
    emit pairingChanged();
}

void Workspace::refreshPairing() {
    Host *local = m_hosts.value(0);
    if (!local)
        return;
    local->rex->call("server.status", {}, [this](const QJsonObject &result, const QJsonObject &error) {
        if (!error.isEmpty())
            return;
        m_tailnetUrl = result.value("tailscale").toObject().value("https").toObject().value("url").toString();
        updatePairing();
    });
}

void Workspace::openPairing() {
    Host *local = m_hosts.value(0);
    if (!local || m_pairing.value("busy").toBool())
        return;
    m_pairPoll.stop();
    m_pairing = {{"busy", true}};
    emit pairingChanged();
    // Bringing pairing online can take the server up to 30 seconds.
    local->rex->call("server.pairing.open", {}, [this, rex = local->rex](const QJsonObject &result, const QJsonObject &error) {
        // Closed while it was coming: close the window it opened, too.
        if (!m_pairing.value("busy").toBool())
            return error.isEmpty() ? rex->call("server.pairing.close", {}) : void();
        if (!error.isEmpty()) {
            m_pairing = {{"problem", error.value("message").toString()}};
        } else {
            m_pairLink = result.value("link").toString();
            m_pairing = {{"qr", qrDataUrl(m_pairLink)}};
            m_pairPoll.start();
        }
        emit pairingChanged();
    });
}

void Workspace::answerPairing(bool allow) {
    Host *local = m_hosts.value(0);
    const QVariantMap request = m_pairing.value("request").toMap();
    if (!local || request.value("device_id").toString().isEmpty())
        return;
    local->rex->call(allow ? "server.pairing.confirm" : "server.pairing.reject",
                     {{"device_id", request.value("device_id").toString()}},
                     [this, allow, request](const QJsonObject &, const QJsonObject &error) {
        if (!error.isEmpty()) {
            m_pairPoll.stop();
            m_pairing = {{"problem", error.value("message").toString()}};
        } else if (allow) {
            // Allowing one device closes the window.
            m_pairPoll.stop();
            m_pairLink.clear();
            m_pairing = {{"paired", request.value("name").toString().isEmpty() ? tr("the device")
                                                                                : request.value("name").toString()}};
        } else {
            m_pairing.remove("request");  // the window stays open for another
        }
        emit pairingChanged();
    });
}

void Workspace::closePairing() {
    const bool open = m_pairing.contains("qr") || m_pairing.contains("request");
    m_pairPoll.stop();
    m_pairLink.clear();
    m_pairing.clear();
    emit pairingChanged();
    if (Host *local = m_hosts.value(0); local && open)
        local->rex->call("server.pairing.close", {});
}

void Workspace::copyPairingLink() {
    if (!m_pairLink.isEmpty())
        QGuiApplication::clipboard()->setText(m_pairLink);
}

void Workspace::setPairAddress(const QString &address) {
    QString text = address.trimmed();
    if (!text.isEmpty() && !text.contains("://"))
        text.prepend("https://");
    if (text.isEmpty())
        QSettings().remove("pairing/address");
    else
        QSettings().setValue("pairing/address", text);
    updatePairing();
}
