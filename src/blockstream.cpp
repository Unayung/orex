#include "blockstream.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QMimeDatabase>
#include <QProcess>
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
    m_busyTimer.setSingleShot(true);
    m_busyTimer.setInterval(100);
    connect(&m_busyTimer, &QTimer::timeout, this, &BlockStream::open);
    connect(terminal, &TerminalItem::input, this, &BlockStream::sendInput);
    connect(terminal, &TerminalItem::gridSizeChanged, this, &BlockStream::requestSize);
    m_resizeTimer.setSingleShot(true);
    m_resizeTimer.setInterval(120);
    connect(&m_resizeTimer, &QTimer::timeout, this, &BlockStream::sendSize);
    m_uploadTick.setSingleShot(true);
    m_uploadTick.setInterval(150);
    connect(&m_uploadTick, &QTimer::timeout, this, &BlockStream::uploadsChanged);
}

void BlockStream::start(bool take) {
    if (m_finishing)
        return;
    open();
    claim(take);
}

void BlockStream::open() {
    m_stopped = m_ended = false;
    m_busyTimer.stop();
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
    m_rex->call("data.connect", args, whileHere([this](const QJsonObject &payload, const QJsonObject &error) {
        if (m_stopped)
            return;
        if (!error.isEmpty())
            return end(error.value("message").toString());
        m_handshake = QByteArray(1, '\x01') + QByteArray::fromBase64(
            payload.value("ticket").toString().toLatin1(),
            QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
        m_rex->openData(m_data, "/api/data", "rex.data.terminal.v1");
    }));
}

void BlockStream::claim(bool take) {
    m_rex->call("session.own_block",
                {{"session_id", m_sessionId},
                 {"block_ids", QJsonArray{m_blockId}},
                 {"mode", take ? "take" : "request"}},
                whileHere([this](const QJsonObject &, const QJsonObject &) {
                    // Size and colors apply once we own the block, so send
                    // ours again: another client may have changed both.
                    if (m_terminal && m_terminal->cols() > 0)
                        requestSize(m_terminal->cols(), m_terminal->rows());
                    if (!m_theme.isEmpty())
                        setTheme(m_theme);
                }));
}

void BlockStream::setTheme(const QJsonObject &theme) {
    m_theme = theme;
    if (theme.isEmpty())
        return;
    if (m_terminal)
        m_terminal->setTheme(theme);
    m_rex->callBlock("set_theme",
                {{"session_id", m_sessionId}, {"block_id", m_blockId}, {"args", theme}});
}

void BlockStream::stop() {
    pause();
    // Giving the block back lets the Mac app size it again.
    m_rex->call("session.disown_block", {{"session_id", m_sessionId}, {"block_ids", QJsonArray{m_blockId}}});
}

void BlockStream::pause() {
    m_stopped = true;
    m_resumeTimer.stop();
    m_busyTimer.stop();
    m_data.close();
}

void BlockStream::finish(bool release) {
    if (release)
        stop();
    else
        pause();
    m_finishing = true;
    setParent(m_rex);  // the terminal may go before the last write is out
    flushInput();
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
    m_busyTries = 0;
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
        // 0x02: this client has a stream of the block already, which is the one
        // a card or a pane just closed, if the server hasn't noticed yet.
        if (reason == 0x02 && m_busyTries++ < 30) {
            m_data.close();
            return m_busyTimer.start();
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
        // The snapshot carries the pty's colors, which may be another client's.
        else if (m_terminal && !m_theme.isEmpty())
            m_terminal->setTheme(m_theme);
        m_buffer.remove(0, end);
        m_phase = Phase::Live;
        emit started();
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
        // Rex echoes the pty's colors, which are the owner's: another client,
        // such as the Mac app, while it owns the pane. With a theme of our
        // own the pane keeps it, so colors don't flip with ownership; size
        // still follows the owner.
        if (m_terminal)
            m_terminal->setTheme(m_theme.isEmpty() ? message : m_theme);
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
    if (m_writing)
        return;
    if (m_unsentInput.isEmpty()) {
        if (m_finishing)
            deleteLater();
        return;
    }
    m_writing = true;
    const QString data = QString::fromUtf8(std::exchange(m_unsentInput, {}));
    m_rex->callBlock("write",
                {{"session_id", m_sessionId}, {"block_id", m_blockId}, {"args", QJsonObject{{"data", data}}}},
                whileHere([this](const QJsonObject &, const QJsonObject &) {
                    m_writing = false;
                    flushInput();
                }));
}

void BlockStream::requestSize(int cols, int rows) {
    // Paused, an overview card shows the block, at the card's size.
    if (m_stopped || cols <= 0 || rows <= 0)
        return;
    // A drag of the window or the sidebar edge changes the size many times a
    // second; each resize makes the program redraw, so send only where the
    // size settles.
    m_pendingSize = QSize(cols, rows);
    m_resizeTimer.start();
}

void BlockStream::sendSize() {
    if (m_stopped || m_pendingSize.isEmpty() || !m_terminal)
        return;
    // A resize makes the program redraw, which would end a selection being
    // dragged, so it waits for the mouse button.
    if (m_terminal->mouseHeld())
        return m_resizeTimer.start();
    // The cell's size goes along because a program that asks for the mouse in
    // pixels (mode 1016), as Claude Code does, turns them back into cells with
    // the pty's. Without it that's another client's or a default, and a
    // selection lands further off the further it is from the top left.
    const QSize cell = m_terminal->cellSize();
    m_rex->callBlock("resize",
                {{"session_id", m_sessionId},
                 {"block_id", m_blockId},
                 {"args", QJsonObject{{"columns", m_pendingSize.width()}, {"rows", m_pendingSize.height()},
                                      {"cell_width_px", cell.width()}, {"cell_height_px", cell.height()}}}});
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

namespace {
// Bytes from one data stream on their way to another, as a device that
// sendBytes reads like a file: written as they come, at its end once end()
// says no more are coming.
class Pipe : public QIODevice {
public:
    Pipe() { open(QIODevice::ReadWrite | QIODevice::Unbuffered); }
    bool isSequential() const override { return true; }
    qint64 bytesAvailable() const override { return m_buffer.size(); }
    bool atEnd() const override { return m_ended && m_buffer.isEmpty(); }
    void end() {
        m_ended = true;
        emit readyRead();
    }

protected:
    qint64 readData(char *data, qint64 max) override {
        const qint64 n = qMin(max, qint64(m_buffer.size()));
        memcpy(data, m_buffer.constData(), n);
        m_buffer.remove(0, n);
        return n;
    }
    qint64 writeData(const char *data, qint64 size) override {
        m_buffer.append(data, size);
        emit readyRead();
        return size;
    }

private:
    QByteArray m_buffer;
    bool m_ended = false;
};
}  // namespace

static QByteArray ticketOf(const QJsonObject &result) {
    return QByteArray::fromBase64(result.value("ticket").toString().toLatin1(),
                                  QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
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
        m_rex->callBlock("upload_begin",
                    {{"session_id", m_sessionId}, {"block_id", m_blockId}, {"args", args}},
                    whileHere([this, info](const QJsonObject &result, const QJsonObject &error) {
            if (!error.isEmpty())
                return emit uploadFailed(error.value("message").toString());
            sendFile(info.fileName(), info.filePath(), ticketOf(result));
        }));
    }
}

void BlockStream::drop(const QStringList &paths, QPoint cell, bool here) {
    QJsonArray items;
    QList<QFileInfo> infos;
    const QMimeDatabase mimes;
    for (const QString &path : paths) {
        const QFileInfo info(path);
        if (!info.exists())
            continue;
        QJsonObject item{{"kind", info.isDir() ? "directory" : "file"}, {"name", info.fileName()}};
        if (!info.isDir()) {
            item.insert("size", info.size());
            const QMimeType mime = mimes.mimeTypeForFile(info, QMimeDatabase::MatchExtension);
            if (!mime.isDefault())
                item.insert("mime", mime.name());
        }
        // A path is only any use to a block on this machine.
        if (here)
            item.insert("path", info.absoluteFilePath());
        items.append(item);
        infos.append(info);
    }
    if (items.isEmpty())
        return;
    QJsonObject args{{"items", items}};
    if (cell.x() >= 0)
        args.insert("at", QJsonObject{{"x", cell.x()}, {"y", cell.y()}});
    m_rex->callBlock("drop", {{"session_id", m_sessionId}, {"block_id", m_blockId}, {"args", args}},
                     whileHere([this, infos](const QJsonObject &result, const QJsonObject &error) {
        if (!error.isEmpty())
            return emit uploadFailed(error.value("message").toString());
        for (const QJsonValue &value : result.value("send").toArray()) {
            const int i = value.toObject().value("item").toInt(-1);
            if (i >= 0 && i < infos.size())
                sendItem(infos.at(i), value.toObject().value("ref").toString());
        }
    }));
}

void BlockStream::dropItems(const QString &fromBlock, const QJsonArray &items, QPoint cell, bool sameMachine) {
    // The target gets the items as the source described them, but never
    // their refs, and their paths only if it can open them.
    QJsonArray offered;
    for (const QJsonValue &value : items) {
        QJsonObject item = value.toObject();
        item.remove("ref");
        if (!sameMachine)
            item.remove("path");
        offered.append(item);
    }
    QJsonObject args{{"items", offered}};
    if (cell.x() >= 0)
        args.insert("at", QJsonObject{{"x", cell.x()}, {"y", cell.y()}});
    m_rex->callBlock("drop", {{"session_id", m_sessionId}, {"block_id", m_blockId}, {"args", args}},
                     [this, fromBlock, items](const QJsonObject &result, const QJsonObject &error) {
        if (!error.isEmpty())
            return emit uploadFailed(error.value("message").toString());
        for (const QJsonValue &value : result.value("send").toArray()) {
            const QJsonObject item = items.at(value.toObject().value("item").toInt(-1)).toObject();
            if (!item.value("ref").toString().isEmpty())
                relay(item.value("name").toString(), item.value("size").toInteger(), fromBlock,
                      item.value("ref").toString(), value.toObject().value("ref").toString());
        }
    });
}

void BlockStream::sendItem(const QFileInfo &info, const QString &ref) {
    m_queue.append([this, info, ref](std::function<void()> next) {
        m_rex->call("data.connect", {{"session_id", m_sessionId}, {"block_id", m_blockId},
                                     {"data_ref_id", ref}, {"subprotocol", "rex.data.bytes.v1"}},
                    whileHere([this, info, next](const QJsonObject &result, const QJsonObject &error) {
            const QString name = info.fileName();
            if (!error.isEmpty()) {
                emit uploadFailed(tr("%1 couldn't be sent: %2").arg(name, error.value("message").toString()));
                return next();
            }
            // The content is a tar with the item as its one top-level entry,
            // file or folder alike; the block names the copy after the item.
            // ponytail: QProcess buffers tar's output without a limit, so a
            // folder much bigger than RAM on a slow link would pile up; pause
            // reading (or use a pipe we own) if that matters.
            auto *tar = new QProcess;
            tar->setReadChannel(QProcess::StandardOutput);
            const int id = sendBytes(name, info.isDir() ? 0 : info.size(), tar, ticketOf(result), [tar, next] {
                QObject::disconnect(tar, nullptr, nullptr, nullptr);
                if (tar->state() != QProcess::NotRunning) {
                    tar->kill();
                    tar->waitForFinished(500);
                }
                next();
            });
            auto failed = [this, tar, id, name](const QString &why) {
                emit uploadFailed(tr("Couldn't read %1: %2").arg(name, why));
                cancelUpload(id);
            };
            connect(tar, &QProcess::finished, this, [tar, failed](int code, QProcess::ExitStatus status) {
                if (status != QProcess::NormalExit || code != 0)
                    failed(QString::fromUtf8(tar->readAllStandardError()).trimmed().section('\n', 0, 0));
            });
            connect(tar, &QProcess::errorOccurred, this, [tar, failed](QProcess::ProcessError e) {
                if (e == QProcess::FailedToStart)
                    failed(tar->errorString());
            });
            tar->start("tar", {"-cf", "-", "-C", info.absolutePath(), info.fileName()});
        }));
    });
    sendQueued();
}

void BlockStream::relay(const QString &name, qint64 size, const QString &fromBlock, const QString &fromRef,
                        const QString &toRef) {
    m_queue.append([=, this](std::function<void()> next) {
        auto failed = [this, name, next](const QJsonObject &error) {
            emit uploadFailed(tr("%1 couldn't be copied: %2").arg(name, error.value("message").toString()));
            next();
        };
        auto refOn = [this](const QString &block, const QString &ref) {
            return QJsonObject{{"session_id", m_sessionId}, {"block_id", block}, {"data_ref_id", ref},
                               {"subprotocol", "rex.data.bytes.v1"}};
        };
        m_rex->call("data.connect", refOn(fromBlock, fromRef), [=, this](const QJsonObject &source, const QJsonObject &error) {
            if (!error.isEmpty())
                return failed(error);
            m_rex->call("data.connect", refOn(m_blockId, toRef), [=, this](const QJsonObject &target, const QJsonObject &error) {
                if (!error.isEmpty())
                    return failed(error);
                // The source block writes the item, already a tar, and it goes
                // on to the target as it comes; the blocks never talk.
                auto *pipe = new Pipe;
                auto *in = new WsClient(pipe);
                const int id = sendBytes(name, size, pipe, ticketOf(target), [in, next] {
                    in->close();
                    next();
                });
                auto welcomed = std::make_shared<bool>(false);
                connect(in, &WsClient::opened, in, [in, ticket = ticketOf(source)] {
                    in->sendBinary(QByteArray(1, '\x01') + ticket);
                });
                connect(in, &WsClient::binaryMessage, in, [=, this](const QByteArray &bytes) {
                    if (*welcomed) {
                        pipe->write(bytes);
                        return;
                    }
                    *welcomed = true;
                    if (bytes.isEmpty() || uchar(bytes[0]) != 0x81) {
                        emit uploadFailed(tr("%1 couldn't be read from its pane").arg(name));
                        return cancelUpload(id);
                    }
                    in->sendBinary({});  // the source reads nothing
                });
                connect(in, &WsClient::closed, in, [=, this](int status, const QString &) {
                    if (status == 1000)
                        return pipe->end();
                    emit uploadFailed(tr("%1 couldn't be read from its pane").arg(name));
                    cancelUpload(id);
                });
                m_rex->openData(*in, "/api/data", "rex.data.bytes.v1");
            });
        });
    });
    sendQueued();
}

void BlockStream::sendQueued() {
    // A few streams at a time, as Rex asks, so a drop of hundreds of files
    // doesn't open hundreds of connections at once.
    while (m_sending < 8 && !m_queue.isEmpty()) {
        ++m_sending;
        m_queue.takeFirst()([this] {
            --m_sending;
            sendQueued();
        });
    }
}

void BlockStream::sendFile(const QString &name, const QString &path, const QByteArray &ticket) {
    auto *file = new QFile(path);
    if (!file->open(QIODevice::ReadOnly)) {
        delete file;
        return emit uploadFailed(tr("Can't read %1").arg(name));
    }
    sendBytes(name, file->size(), file, ticket, {});
}

int BlockStream::sendBytes(const QString &name, qint64 size, QIODevice *source, const QByteArray &ticket,
                           std::function<void()> ended) {
    auto *ws = new WsClient(this);
    source->setParent(ws);
    auto *process = qobject_cast<QProcess *>(source);
    const int id = m_nextUpload++;
    auto welcomed = std::make_shared<bool>(false);
    auto done = std::make_shared<bool>(false);  // nothing more to send
    auto over = std::make_shared<bool>(false);
    // However the upload ends, once: the server closed the stream, refused
    // it, or it was cancelled, which closes it from this side, and WsClient
    // reports nothing for that. A failure not explained yet gets a message.
    auto finish = [this, ws, id, ended, done, over](const QString &failure) {
        if (std::exchange(*over, true))
            return;
        *done = true;
        m_uploads.removeIf([id](const Upload &upload) { return upload.id == id; });
        m_uploadTick.start();
        if (!failure.isEmpty())
            emit uploadFailed(failure);
        if (ended)
            ended();
        ws->close();
        // Long enough for what's queued and the close to go out, so the
        // server ends the stream now rather than wait a minute for a resume.
        QTimer::singleShot(5000, ws, &QObject::deleteLater);
    };
    m_uploads.append({id, name, 0, size, [finish] { finish({}); }});
    m_uploadTick.start();
    // After the WELCOME the client sends the content, a window of it at a
    // time so its progress shows, and an empty message ends the input.
    auto pump = [this, ws, source, process, id, welcomed, done] {
        if (!*welcomed || *done)
            return;
        qint64 sent = 0;
        while (ws->bufferedBytes() < 1024 * 1024) {
            const QByteArray chunk = source->read(64 * 1024);
            if (chunk.isEmpty())
                break;
            ws->sendBinary(chunk);
            sent += chunk.size();
        }
        if (sent > 0) {
            for (Upload &upload : m_uploads)
                if (upload.id == id)
                    upload.sent += sent;
            if (!m_uploadTick.isActive())
                m_uploadTick.start();
        }
        const bool exhausted = process ? process->state() == QProcess::NotRunning && process->bytesAvailable() == 0
                                       : source->atEnd();
        if (exhausted) {
            *done = true;
            ws->sendBinary({});
        }
    };
    connect(ws, &WsClient::opened, ws, [ws, ticket] { ws->sendBinary(QByteArray(1, '\x01') + ticket); });
    connect(ws, &WsClient::binaryMessage, ws, [this, name, welcomed, pump, finish](const QByteArray &bytes) {
        // A target writes nothing after its WELCOME but the end of its output.
        if (*welcomed)
            return;
        if (bytes.isEmpty() || uchar(bytes[0]) != 0x81)
            return finish(tr("%1 couldn't be uploaded").arg(name));
        *welcomed = true;
        pump();
    });
    connect(ws, &WsClient::written, ws, pump);
    connect(source, &QIODevice::readyRead, ws, pump);
    if (process)
        connect(process, &QProcess::finished, ws, pump);
    // Rex's close codes carry no message for a drop, so say it here.
    connect(ws, &WsClient::closed, ws, [this, name, finish](int status, const QString &reason) {
        finish(status == 1000 ? QString()
                              : tr("%1 didn't finish uploading: %2").arg(name, reason.isEmpty() ? QString::number(status) : reason));
    });
    m_rex->openData(*ws, "/api/data", "rex.data.bytes.v1");
    return id;
}

QVariantList BlockStream::uploads() const {
    QVariantList list;
    for (const Upload &upload : m_uploads)
        list.append(QVariantMap{{"id", upload.id}, {"name", upload.name}, {"sent", upload.sent}, {"size", upload.size}});
    return list;
}

void BlockStream::cancelUpload(int id) {
    for (const Upload &upload : std::as_const(m_uploads))
        if (upload.id == id) {
            // A copy: it removes the upload, and itself with it, as it runs.
            const auto cancel = upload.cancel;
            return cancel();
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
    rex->callBlock("download_begin",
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
