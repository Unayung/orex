#include "rexclient.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QJsonDocument>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <utility>
#include <unistd.h>

// The API revision this client was written against. The server translates
// older and newer shapes, so this only moves when orex uses something new.
static constexpr int kApiRevision = 64; // 13: download_begin; 37: undoable closes; 52: block host, ui, drag, drop; 64: open_items

RexClient::RexClient(QObject *parent) : QObject(parent) {
    connect(&m_ws, &WsClient::opened, this, [this] {
        m_opened = true;
        m_candidates.clear();
        QJsonObject hello{
            {"type", "hello"},
            {"api_revision", kApiRevision},
            {"client", QJsonObject{{"kind", "app"},
                                   {"platform", "linux"},
                                   {"name", "orex"},
                                   {"version", QCoreApplication::applicationVersion()}}},
        };
        // Continues the client the last connection served, so the server
        // kept its attachments and streams if it dropped less than 60 s ago.
        if (!m_token.isEmpty())
            hello.insert("reconnect_token", m_token);
        m_ws.sendText(QJsonDocument(hello).toJson(QJsonDocument::Compact));
    });
    connect(&m_ws, &WsClient::textMessage, this, &RexClient::onText);
    connect(&m_ws, &WsClient::closed, this, [this](int status, const QString &reason) {
        if (m_opened) {
            m_live = false;
            // Their responses are lost with the connection; tell each caller,
            // so none waits for one forever.
            for (const Callback &done : std::exchange(m_pending, {}))
                done({}, lostError());
            emit closed(QStringLiteral("%1 %2").arg(status).arg(reason));
            return;
        }
        m_failures << reason;
        if (m_candidates.isEmpty()) {
            emit closed(m_failures.join(QStringLiteral("; ")));
            return;
        }
        // The socket that failed may still be inside its own signal, so the
        // next attempt waits for the event loop instead of reusing it here.
        QMetaObject::invokeMethod(this, [this, generation = m_generation] {
            if (generation == m_generation)
                tryNext();
        }, Qt::QueuedConnection);
    });
}

QString RexClient::defaultServer() {
    const QString fromEnv = qEnvironmentVariable("REX_SERVER");
    if (!fromEnv.isEmpty())
        return fromEnv;
    return QStringLiteral("/run/user/%1/rex/server.sock").arg(getuid());
}

void RexClient::open(const QString &address) {
    ++m_generation;
    m_opened = false;
    m_failures.clear();
    stopTunnel();
    if (address.trimmed().startsWith(QLatin1String("ssh://")))
        return openSsh(address.trimmed());
    QString error;
    m_candidates = parseEndpoint(address, &error);
    if (m_candidates.isEmpty())
        return fail(error);
    tryNext();
}

RexClient::~RexClient() { stopTunnel(); }

void RexClient::close() {
    ++m_generation;
    m_candidates.clear();
    m_ws.close();
    stopTunnel();
    m_opened = m_live = false;
    for (const Callback &done : std::exchange(m_pending, {}))
        done({}, lostError());
}

void RexClient::stopTunnel() {
    if (!m_tunnel)
        return;
    m_tunnel->disconnect(this);
    m_tunnel->kill();
    m_tunnel->waitForFinished(1000);
    // A killed ssh leaves its listening socket behind.
    QFile::remove(m_tunnel->property("socket").toString());
    m_tunnel->deleteLater();
    m_tunnel = nullptr;
}

void RexClient::fail(const QString &reason) {
    // Like a failed connection, this is reported after open() returns.
    QMetaObject::invokeMethod(this, [this, reason, generation = m_generation] {
        if (generation == m_generation)
            emit closed(reason);
    }, Qt::QueuedConnection);
}

// ssh://[USER@]HOST[:PORT][/SOCKET], reached the way the rex CLI reaches it:
// the system ssh, so ~/.ssh/config, keys, and the agent apply, asks the remote
// rex for its socket (starting the server, unless REX_AUTOSTART says not to),
// then forwards that socket to a local one, an ordinary Unix endpoint. The
// connection's data streams share the forward.
void RexClient::openSsh(const QString &address) {
    const QUrl url(address, QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty())
        return fail(QStringLiteral("%1: not an ssh address").arg(address));
    // From the text, not the QUrl, which lowercases the host: ~/.ssh/config
    // matches Host aliases case-sensitively.
    const QString rest = address.mid(6);
    const QString target = QStringLiteral("ssh://") + rest.left(rest.indexOf(QLatin1Char('/')));
    const QStringList common{"-T", "-o", "BatchMode=yes", "-o", "ConnectTimeout=10",
                             "-o", "ServerAliveInterval=15", "-o", "ServerAliveCountMax=5"};
    const quint64 generation = m_generation;

    auto forward = [this, address, target, common, generation](const QString &remote) {
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
        const QString local = QStringLiteral("%1/orex-ssh-%2.sock").arg(dir,
            QString::fromLatin1(QCryptographicHash::hash(address.toUtf8(), QCryptographicHash::Sha1).toHex().left(16)));
        QFile::remove(local);
        m_tunnel = new QProcess(this);
        m_tunnel->setProperty("socket", local);
        m_tunnel->setProcessChannelMode(QProcess::ForwardedOutputChannel);
        auto *poll = new QTimer(m_tunnel);
        connect(poll, &QTimer::timeout, this, [this, poll, local] {
            if (!QFile::exists(local))
                return;
            poll->stop();
            Endpoint e;
            e.socketPath = local;
            m_candidates = {e};
            tryNext();
        });
        connect(m_tunnel, &QProcess::finished, this, [this, poll, target, generation] {
            if (generation != m_generation)
                return;
            const QString why = QString::fromLocal8Bit(m_tunnel->readAllStandardError()).trimmed();
            // Once connected, the closed socket reports the loss instead.
            if (poll->isActive())
                fail(QStringLiteral("ssh %1: %2").arg(target, why.isEmpty() ? QStringLiteral("forwarding failed") : why));
        });
        m_tunnel->start("ssh", QStringList(common) << "-N" << "-o" << "ExitOnForwardFailure=yes"
                        << "-o" << "StreamLocalBindUnlink=yes" << "-o" << "StreamLocalBindMask=0177"
                        << "-L" << local + ':' + remote << "--" << target);
        poll->start(100);
    };

    if (url.path().length() > 1)
        return forward(url.path());

    // The same check the rex CLI runs; ~/.local/bin is where an
    // unprivileged install puts rex, and a non-login shell may not have it.
    auto *ask = new QProcess(this);
    connect(ask, &QProcess::finished, this, [this, ask, target, forward, generation](int code) {
        ask->deleteLater();
        if (generation != m_generation)
            return;
        const QByteArray out = ask->readAllStandardOutput();
        const QString remote = QJsonDocument::fromJson(out).object().value("endpoint").toString();
        if (code != 0 || !remote.startsWith(QLatin1String("unix://"))) {
            const QString why = QString::fromLocal8Bit(ask->readAllStandardError()).trimmed();
            return fail(QStringLiteral("ssh %1: %2").arg(target, why.isEmpty() ? QStringLiteral("no Rex server there") : why));
        }
        // A URL, so decoded: on macOS the path has "Application%20Support" in it.
        forward(QUrl(remote).path());
    });
    ask->start("ssh", QStringList(common) << "-o" << "ClearAllForwardings=yes" << "--" << target
               << "sh -c 'PATH=\"$PATH:$HOME/.local/bin\"; case \"${REX_AUTOSTART-}\" in \"\"|1|t|T|true|TRUE|True) "
                  "GODEBUG= rex server start --json;; *) GODEBUG= rex server status --json;; esac'");
}

void RexClient::tryNext() {
    m_endpoint = m_candidates.takeFirst();
    m_ws.open(m_endpoint, "/api/control", "rex.control.v1");
}

void RexClient::openData(WsClient &ws, const QString &path, const QString &subprotocol) const {
    ws.open(m_endpoint, path, subprotocol);
}

QJsonObject RexClient::lostError() { return {{"message", QStringLiteral("not connected")}}; }

void RexClient::call(const QString &method, const QJsonObject &payload, Callback done) {
    if (!m_live) {
        if (done)
            QMetaObject::invokeMethod(this, [done] { done({}, lostError()); }, Qt::QueuedConnection);
        return;
    }
    const QString id = QString::number(m_nextId++);
    if (done)
        m_pending.insert(id, std::move(done));
    const QJsonObject request{{"type", "request"}, {"id", id}, {"method", method}, {"payload", payload}};
    m_ws.sendText(QJsonDocument(request).toJson(QJsonDocument::Compact));
}

void RexClient::callBlock(const QString &method, QJsonObject payload, Callback done) {
    payload.insert("method", method);
    call("block.method", payload, std::move(done));
}

void RexClient::onText(const QByteArray &utf8) {
    const QJsonObject message = QJsonDocument::fromJson(utf8).object();
    const QString type = message.value("type").toString();
    if (type == "welcome") {
        const QJsonObject client = message.value("client").toObject();
        m_token = client.value("reconnect_token").toString();
        m_clientId = client.value("id").toString();
        m_resumed = client.value("resumed").toBool();
        m_revision = message.value("api_revision").toInt();
        m_live = true;
        emit ready();
    } else if (type == "response") {
        const Callback done = m_pending.take(message.value("id").toString());
        if (done)
            done(message.value("payload").toObject(), message.value("error").toObject());
    } else if (type == "event") {
        emit serverEvent(message.value("payload").toObject());
    }
    // Other types come from newer servers; the protocol says to skip them.
}
