#include "blockstream.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QStandardPaths>
#include <QUuid>
#include <memory>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtEndian>

#include "rexclient.h"
#include "terminalitem.h"

BlockStream::BlockStream(RexClient *rex, const QString &sessionId, const QString &blockId,
                         TerminalItem *terminal, QObject *parent)
    : QObject(parent), m_rex(rex), m_sessionId(sessionId), m_blockId(blockId), m_terminal(terminal) {
    connect(&m_data, &WsClient::binaryMessage, this, &BlockStream::onBinary);
    connect(&m_data, &WsClient::opened, this, [this] { m_data.sendBinary(m_handshake); });
    connect(&m_data, &WsClient::closed, this, [this](int status, const QString &reason) {
        if (m_stopped)
            return;
        // Without a close frame (a laptop asleep, a network gone) or after
        // missed pings, the server holds the stream for a resume.
        const bool dropped = status == 1006 || reason == QLatin1String("keepalive timeout");
        if (dropped && !m_token.isEmpty())
            return resume();
        end(QStringLiteral("%1 %2").arg(status).arg(reason));
    });
    m_resumeTimer.setSingleShot(true);
    connect(&m_resumeTimer, &QTimer::timeout, this, &BlockStream::sendResume);
    connect(terminal, &TerminalItem::input, this, &BlockStream::sendInput);
    connect(terminal, &TerminalItem::gridSizeChanged, this, &BlockStream::requestSize);
    m_resizeTimer.setSingleShot(true);
    m_resizeTimer.setInterval(120);
    connect(&m_resizeTimer, &QTimer::timeout, this, &BlockStream::sendSize);
}

QString BlockStream::ownershipMode() {
    // The machine you sit at decides the size: orex takes the pty when it
    // attaches, and stop() gives it back so the Mac app can size it again.
    // "request" would instead leave a block with the Mac app while it's there.
    return QStringLiteral("take");
}

void BlockStream::start() {
    m_stopped = m_ended = false;
    m_handshaking = true;
    m_phase = Phase::Snapshot;
    m_buffer.clear();
    m_token.clear();
    m_received = 0;
    m_dropped.invalidate();
    m_resumeTimer.stop();
    const QJsonObject args{{"session_id", m_sessionId},
                           {"block_id", m_blockId},
                           {"data_ref_id", "terminal"},
                           {"subprotocol", "rex.data.terminal.v1"}};
    m_rex->call("data.connect", args, [this](const QJsonObject &payload, const QJsonObject &error) {
        if (!error.isEmpty())
            return end(error.value("message").toString());
        m_handshake = QByteArray(1, '\x01') + QByteArray::fromBase64(
            payload.value("ticket").toString().toLatin1(),
            QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
        m_rex->openData(m_data, "/api/data", "rex.data.terminal.v1");
    });

    claim();
}

void BlockStream::claim() {
    m_rex->call("session.own_block",
                {{"session_id", m_sessionId},
                 {"block_ids", QJsonArray{m_blockId}},
                 {"mode", ownershipMode()}},
                [this](const QJsonObject &, const QJsonObject &) {
                    // Size and colors apply once we own the block, so send
                    // ours again: another client may have changed both.
                    if (m_terminal && m_terminal->cols() > 0)
                        requestSize(m_terminal->cols(), m_terminal->rows());
                    if (!m_theme.isEmpty())
                        setTheme(m_theme);
                });
}

void BlockStream::setTheme(const QJsonObject &theme) {
    m_theme = theme;
    if (theme.isEmpty())
        return;
    m_rex->call("com.superlogical.terminal.set_theme",
                {{"session_id", m_sessionId}, {"block_id", m_blockId}, {"args", theme}});
}

void BlockStream::stop() {
    // Giving the block back lets the Mac app size it again.
    m_stopped = true;
    m_resumeTimer.stop();
    m_rex->call("session.disown_block", {{"session_id", m_sessionId}, {"block_ids", QJsonArray{m_blockId}}});
    m_data.close();
}

void BlockStream::end(const QString &reason) {
    if (m_ended)
        return;
    m_ended = true;
    m_resumeTimer.stop();
    emit ended(reason);
}

void BlockStream::resume() {
    if (!m_dropped.isValid())
        m_dropped.start();
    if (m_dropped.elapsed() >= m_holdMs) {
        // The server has let the stream go: start over from a snapshot.
        qInfo("orex: %s: stream not resumed in time, starting over", qPrintable(m_blockId));
        return start();
    }
    // Quickly at first, then every two seconds: a machine that just woke up
    // takes a moment to get its network back.
    m_resumeTimer.start(m_dropped.elapsed() < 1000 ? 100 : 2000);
}

void BlockStream::sendResume() {
    QByteArray count(8, Qt::Uninitialized);
    qToLittleEndian<quint64>(m_received, count.data());
    m_handshake = QByteArray(1, '\x02') + m_token + count;
    m_handshaking = true;
    m_rex->openData(m_data, "/api/data", "rex.data.terminal.v1");
}

void BlockStream::onWelcome(const QByteArray &welcome) {
    const bool resumed = m_dropped.isValid();
    m_token = welcome.mid(1, 16);
    m_holdMs = int(qFromLittleEndian<quint32>(welcome.constData() + 20));
    m_dropped.invalidate();
    m_handshaking = false;
    if (resumed) {
        // Same stream, same nonce: carry on from where the bytes stopped.
        qInfo("orex: %s: stream resumed at byte %llu", qPrintable(m_blockId), (unsigned long long)m_received);
        return;
    }
    const quint64 nonce = qFromLittleEndian<quint64>(welcome.constData() + 24);
    m_marker = "\x1b_rex1;" + QByteArray::number(nonce) + ";";
}

void BlockStream::onBinary(const QByteArray &bytes) {
    if (m_handshaking) {
        if (bytes.size() == 32 && uchar(bytes[0]) == 0x81)
            return onWelcome(bytes);
        const int reason = bytes.size() > 1 ? uchar(bytes[1]) : 0;
        if (m_dropped.isValid()) {
            // A refused RESUME: the stream is gone, or the count was off.
            qInfo("orex: %s: resume refused (0x%02x), starting over", qPrintable(m_blockId), reason);
            m_data.close();   // so the server closing it doesn't end the new stream
            return start();
        }
        return end(QStringLiteral("data handshake rejected, reason 0x%1").arg(reason, 2, 16, QChar('0')));
    }

    m_received += bytes.size();
    m_buffer += bytes;
    if (m_phase == Phase::Snapshot) {
        // Rex sends a resize message right after the snapshot, so the first
        // marker is where the snapshot ends and live output begins.
        const qsizetype end = m_buffer.indexOf(m_marker);
        if (end < 0)
            return;
        if (m_terminal && !m_terminal->restoreSnapshot(m_buffer.left(end)))
            this->end(QStringLiteral("could not read the terminal snapshot"));
        m_buffer.remove(0, end);
        m_phase = Phase::Live;
    }
    handleLive();
}

void BlockStream::handleLive() {
    for (;;) {
        const qsizetype start = m_buffer.indexOf(m_marker);
        if (start < 0) {
            // Hold back a tail that could be the start of a marker split
            // across two messages, and feed the rest.
            qsizetype keep = qMin<qsizetype>(m_marker.size() - 1, m_buffer.size());
            while (keep > 0 && !m_buffer.endsWith(m_marker.left(keep)))
                --keep;
            if (m_terminal && m_buffer.size() > keep)
                m_terminal->feed(m_buffer.left(m_buffer.size() - keep));
            m_buffer.remove(0, m_buffer.size() - keep);
            return;
        }
        if (start > 0 && m_terminal)
            m_terminal->feed(m_buffer.left(start));
        const qsizetype end = m_buffer.indexOf("\x1b\\", start + m_marker.size());
        if (end < 0) {
            m_buffer.remove(0, start);
            return; // the rest of the message hasn't arrived yet
        }
        handleRexMessage(m_buffer.mid(start + m_marker.size(), end - start - m_marker.size()));
        m_buffer.remove(0, end + 2);
    }
}

void BlockStream::handleRexMessage(const QByteArray &json) {
    const QJsonObject message = QJsonDocument::fromJson(json).object();
    const QString type = message.value("type").toString();
    if (type == "resize") {
        if (m_terminal)
            m_terminal->resizeGrid(message.value("cols").toInt(), message.value("rows").toInt());
    } else if (type == "theme") {
        // Rex echoes the pty's colors, whoever set them, so the pane always
        // draws what programs in it see when they ask.
        if (m_terminal)
            m_terminal->setTheme(message);
    } else if (type == "child_exited") {
        emit childExited(message.value("exit_code").toInt());
    }
}

void BlockStream::sendInput(const QByteArray &bytes) {
    m_unsentInput += bytes;
    flushInput();
}

void BlockStream::flushInput() {
    // Block methods run concurrently on the server, so two writes in flight
    // could arrive out of order. Send one at a time and batch what piles up.
    if (m_writing || m_unsentInput.isEmpty())
        return;
    m_writing = true;
    const QString data = QString::fromUtf8(std::exchange(m_unsentInput, {}));
    m_rex->call("com.superlogical.terminal.write",
                {{"session_id", m_sessionId}, {"block_id", m_blockId}, {"args", QJsonObject{{"data", data}}}},
                [this](const QJsonObject &, const QJsonObject &) {
                    m_writing = false;
                    flushInput();
                });
}

void BlockStream::requestSize(int cols, int rows) {
    if (cols <= 0 || rows <= 0)
        return;
    // A drag of the window or the sidebar edge changes the size many times a
    // second; each resize makes the program redraw, so send only where the
    // size settles.
    m_pendingSize = QSize(cols, rows);
    m_resizeTimer.start();
}

void BlockStream::sendSize() {
    if (m_pendingSize.isEmpty())
        return;
    m_rex->call("com.superlogical.terminal.resize",
                {{"session_id", m_sessionId},
                 {"block_id", m_blockId},
                 {"args", QJsonObject{{"columns", m_pendingSize.width()}, {"rows", m_pendingSize.height()}}}});
}

void BlockStream::click(int column, int row, const QString &mods) {
    for (const char *action : {"press", "release"})
        m_rex->call("block.event", {{"session_id", m_sessionId},
                                    {"block_id", m_blockId},
                                    {"event", QJsonObject{{"type", "mouse"},
                                                          {"payload", QJsonObject{{"action", action},
                                                                                  {"button", "left"},
                                                                                  {"mods", mods},
                                                                                  {"x", column},
                                                                                  {"y", row}}}}}});
}

void BlockStream::upload(const QStringList &paths) {
    // Only regular files can go; a folder would need its own batch format.
    QList<QFileInfo> files;
    for (const QString &path : paths) {
        const QFileInfo info(path);
        if (info.isFile())
            files << info;
        else
            emit uploadFailed(tr("Only files can be dropped, not %1").arg(info.fileName()));
    }
    const QString batch = QUuid::createUuid().toString(QUuid::WithoutBraces);
    for (int i = 0; i < files.size(); ++i) {
        const QFileInfo info = files.at(i);
        const QString ref = "upload:" + QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QJsonObject args{{"ref", ref}, {"name", info.fileName()}, {"size", info.size()},
                               {"batch", batch}, {"index", i}, {"count", files.size()}};
        m_rex->call("com.superlogical.terminal.upload_begin",
                    {{"session_id", m_sessionId}, {"block_id", m_blockId}, {"args", args}},
                    [this, info](const QJsonObject &result, const QJsonObject &error) {
            if (!error.isEmpty())
                return emit uploadFailed(error.value("message").toString());
            const QByteArray ticket = QByteArray::fromBase64(
                result.value("ticket").toString().toLatin1(),
                QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
            // The handshake is the terminal stream's; after the WELCOME the
            // client sends the file, and an empty message says it's all there.
            auto *ws = new WsClient(this);
            connect(ws, &WsClient::opened, ws, [ws, ticket] { ws->sendBinary(QByteArray(1, '\x01') + ticket); });
            auto answered = std::make_shared<bool>(false);
            connect(ws, &WsClient::binaryMessage, ws, [this, ws, info, answered](const QByteArray &bytes) {
                if (std::exchange(*answered, true))
                    return;
                if (bytes.isEmpty() || uchar(bytes[0]) != 0x81) {
                    emit uploadFailed(tr("%1 couldn't be uploaded").arg(info.fileName()));
                    return ws->close();
                }
                QFile file(info.filePath());
                if (!file.open(QIODevice::ReadOnly)) {
                    emit uploadFailed(tr("Can't read %1").arg(info.fileName()));
                    return ws->close();
                }
                // ponytail: the whole file is queued on the socket at once;
                // stream it with bytesWritten if multi-GB drops matter.
                while (!file.atEnd())
                    ws->sendBinary(file.read(64 * 1024));
                ws->sendBinary({});
            });
            connect(ws, &WsClient::closed, ws, [this, ws, info](int status, const QString &) {
                if (status != 1000)
                    emit uploadFailed(tr("%1 didn't finish uploading").arg(info.fileName()));
                ws->deleteLater();
            });
            m_rex->openData(*ws, "/api/data", "rex.data.bytes.v1");
        });
    }
}

void BlockStream::download(const QString &path, std::function<void(const QString &, const QString &)> done) {
    download(m_rex, this, m_sessionId, m_blockId, path, std::move(done));
}

void BlockStream::download(RexClient *rex, QObject *context, const QString &sessionId, const QString &blockId,
                           const QString &path, std::function<void(const QString &, const QString &)> done) {
    // One folder per pane and path, so two files with the same name don't
    // overwrite each other. ponytail: versions are kept for this run only; a
    // restart fetches each file once more.
    static QHash<QString, QString> versions;
    const QString key = blockId + '|' + path;
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/downloads/" +
                        QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
    const QString file = dir + '/' + QFileInfo(path).fileName();
    QJsonObject args{{"ref", "download:" + QUuid::createUuid().toString(QUuid::WithoutBraces)}, {"path", path}};
    if (versions.contains(key) && QFile::exists(file))
        args["if_none_match"] = versions.value(key);
    rex->call("com.superlogical.terminal.download_begin",
              {{"session_id", sessionId}, {"block_id", blockId}, {"args", args}},
              [rex, context = QPointer<QObject>(context), key, dir, file, done](const QJsonObject &result, const QJsonObject &error) {
        if (!error.isEmpty())
            return done({}, error.value("message").toString());
        if (result.value("not_modified").toBool())
            return done(file, {});
        const QByteArray ticket = QByteArray::fromBase64(result.value("ticket").toString().toLatin1(),
                                                         QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
        const QString version = result.value("version").toString();
        // The terminal stream's handshake; then the file's bytes. How it ends
        // isn't written down: an empty message, as uploads end, or a close.
        if (!context)
            return;
        auto *ws = new WsClient(context);
        auto bytes = std::make_shared<QByteArray>();
        auto welcomed = std::make_shared<bool>(false);
        auto finished = std::make_shared<bool>(false);
        auto finish = [ws, bytes, finished, key, dir, file, version, done](const QString &problem) {
            if (std::exchange(*finished, true))
                return;
            QString why = problem;
            if (why.isEmpty()) {
                QDir().mkpath(dir);
                QFile out(file);
                if (out.open(QIODevice::WriteOnly) && out.write(*bytes) == bytes->size()) {
                    if (version.isEmpty())
                        versions.remove(key); // the server can't vouch for it
                    else
                        versions.insert(key, version);
                } else {
                    why = QObject::tr("can't write %1").arg(file);
                }
            }
            done(why.isEmpty() ? file : QString(), why);
            ws->close();
        };
        connect(ws, &WsClient::opened, ws, [ws, ticket] { ws->sendBinary(QByteArray(1, '\x01') + ticket); });
        connect(ws, &WsClient::binaryMessage, ws, [bytes, welcomed, finish](const QByteArray &message) {
            if (!std::exchange(*welcomed, true)) {
                if (message.isEmpty() || uchar(message[0]) != 0x81)
                    finish(QObject::tr("the server refused it"));
                return;
            }
            if (message.isEmpty())
                return finish({});
            bytes->append(message);
        });
        connect(ws, &WsClient::closed, ws, [ws, welcomed, finish](int status, const QString &) {
            finish(*welcomed && status == 1000 ? QString() : QObject::tr("it stopped partway (%1)").arg(status));
            ws->deleteLater();
        });
        rex->openData(*ws, "/api/data", "rex.data.bytes.v1");
    });
}
