#pragma once

// Connects one Rex terminal block to one TerminalItem: streams the block's
// output into the item over a data connection, and types the item's input
// into the block over the control connection.

#include <QByteArray>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QIODevice>
#include <QPoint>
#include <QVariantList>
#include <functional>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QSize>
#include <QTimer>

#include "wsclient.h"

class RexClient;
class TerminalItem;

class BlockStream : public QObject {
    Q_OBJECT

public:
    BlockStream(RexClient *rex, const QString &sessionId, const QString &blockId,
                TerminalItem *terminal, QObject *parent = nullptr);

    // The session must already be attached with session.attach.
    // `take` says someone is using this orex, so it takes the block. Otherwise
    // it only gets a block nobody has, and one in use elsewhere stays there.
    void start(bool take = false);
    void stop();
    // Stops streaming but stays the block's owner, until start(). A client
    // gets one stream of a block at a time, so a pane out of sight lends its
    // own to an overview card.
    void pause();
    // Stops, or pauses unless `release`, and deletes the stream once what was
    // typed has been sent.
    void finish(bool release);
    // Becomes the block's owner, so the pty takes this pane's size and colors.
    // The Mac app and orex on another computer take blocks while you use them
    // there, so orex claims them when you come back to it. Without `take` it
    // only waits in line, for when the owner gives the block up.
    void claim(bool take = true);
    // Asks Rex to give the pty these default colors, as set_theme arguments.
    // Rex applies them while this client owns the block.
    void setTheme(const QJsonObject &theme);
    // Sends a left click at a cell to the server's terminal, which reports a
    // link under it with url_clicked.
    void click(int column, int row, const QString &mods);
    // Uploads local files to the terminal's machine as one batch. Once all
    // have arrived, the terminal types their paths. For servers older than
    // the block drop method.
    void upload(const QStringList &paths);
    // Drops local files and folders on the block, at a cell (or none, for a
    // paste: x < 0). `here` says the block runs on this machine, so it gets
    // their paths; elsewhere it asks for their content, which goes over a
    // data stream each, and the block puts them where it chooses, such as a
    // shell's current folder, and types their paths.
    void drop(const QStringList &paths, QPoint cell, bool here);
    // Drops Rex items dragged out of another block of the session, as its
    // drag method gave them, refs and all. `sameMachine` says both blocks run
    // on one machine, so the target gets their paths. Whatever content the
    // target asks for is copied from the source block's streams.
    void dropItems(const QString &fromBlock, const QJsonArray &items, QPoint cell, bool sameMachine);
    // Files on their way to the block: id, name, sent and size in bytes.
    QVariantList uploads() const;
    void cancelUpload(int id);
    // Fetches a file from the terminal's machine into orex's cache, then calls
    // done with its local path, or with why it couldn't. A relative path is
    // relative to where the terminal's program runs, as agents print them.
    void download(const QString &path, std::function<void(const QString &file, const QString &error)> done);
    // The same for any block of an attached session, streamed or not, such
    // as one whose program asked orex to open a file with `rex open`.
    static void download(RexClient *rex, QObject *context, const QString &sessionId, const QString &blockId,
                         const QString &path, std::function<void(const QString &file, const QString &error)> done);

    QString blockId() const { return m_blockId; }
    // Whether the stream ended for good, rather than dropped and resumed, so
    // the pane shows nothing new until start() runs again.
    bool hasEnded() const { return m_ended; }

signals:
    // The block's screen has arrived and shows in the terminal.
    void started();
    void childExited(int exitCode);
    void ended(const QString &reason);
    // Something went wrong with an upload, for the status line.
    void uploadFailed(const QString &message);
    // uploads() changed: one started, made progress, or ended.
    void uploadsChanged();

private:
    // Streams `source` over a rex.data.bytes.v1 connection opened with
    // `ticket`, a piece at a time, listed in uploads() until it ends, then
    // calls `ended`. A QProcess source is done when it exits. Returns the
    // upload's id.
    int sendBytes(const QString &name, qint64 size, QIODevice *source, const QByteArray &ticket,
                  std::function<void()> ended);
    // A local file, for upload_begin's ticket.
    void sendFile(const QString &name, const QString &path, const QByteArray &ticket);
    // Queue one dropped item's content for the data ref the block named:
    // a local file or folder, or what another block's ref serves.
    void sendItem(const QFileInfo &info, const QString &ref);
    void relay(const QString &name, qint64 size, const QString &fromBlock, const QString &fromRef, const QString &toRef);
    void sendQueued();
    // Items waiting for a stream; each starts when called, and calls its
    // argument once its stream has ended.
    QList<std::function<void(std::function<void()>)>> m_queue;
    int m_sending = 0;
    struct Upload {
        int id;
        QString name;
        qint64 sent = 0, size = 0;
        std::function<void()> cancel;
    };
    QList<Upload> m_uploads;
    int m_nextUpload = 1;
    QTimer m_uploadTick;  // coalesces progress into a few uploadsChanged a second
    // Opens the block's stream from the beginning.
    void open();
    void onBinary(const QByteArray &bytes);
    void onWelcome(const QByteArray &welcome);
    // After a drop: sends a RESUME on a new connection, again every so often
    // while the server still holds the stream, then starts over.
    void resume();
    void sendResume();
    void end(const QString &reason);
    void handleLive();
    void handleRexMessage(const QByteArray &json);
    void sendInput(const QByteArray &bytes);
    void flushInput();
    // A reply handler that does nothing once this stream is gone: a card's
    // goes as soon as the overview closes, maybe before the reply is here.
    template <typename F> auto whileHere(F f) {
        return [self = QPointer<BlockStream>(this), f](const QJsonObject &result, const QJsonObject &error) {
            if (self)
                f(result, error);
        };
    }
    void requestSize(int cols, int rows);
    void sendSize();

    RexClient *m_rex;
    QString m_sessionId;
    QString m_blockId;
    QPointer<TerminalItem> m_terminal;
    WsClient m_data;

    enum class Phase { Snapshot, Live } m_phase = Phase::Snapshot;
    bool m_handshaking = true;  // waiting for a WELCOME
    QByteArray m_handshake;     // the HELLO or RESUME to send once connected
    QByteArray m_token;         // the latest WELCOME's reconnect token; never logged
    quint64 m_received = 0;     // stream bytes used, across every connection
    int m_holdMs = 0;           // how long the server keeps a dropped stream
    QElapsedTimer m_dropped;
    QTimer m_busyTimer;         // tries again while our last stream of the block closes
    int m_busyTries = 0;
    QTimer m_resumeTimer;
    bool m_stopped = false;
    bool m_ended = false;
    // ESC _ rex1;<nonce>; which starts every message Rex puts in the stream.
    QByteArray m_marker;
    QByteArray m_buffer;

    QJsonObject m_theme;
    QSize m_pendingSize;
    QTimer m_resizeTimer;
    QByteArray m_unsentInput;
    bool m_writing = false;
    bool m_finishing = false;
};
