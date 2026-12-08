#pragma once

// Connects one Rex terminal block to one TerminalItem: streams the block's
// output into the item over a data connection, and types the item's input
// into the block over the control connection.

#include <QByteArray>
#include <QElapsedTimer>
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
    void start();
    void stop();
    // Becomes the block's owner again, so the pty takes this pane's size and
    // colors. The Mac app takes blocks back while you use it, so orex claims
    // them when you come back to orex.
    void claim();
    // Asks Rex to give the pty these default colors, as set_theme arguments.
    // Rex applies them while this client owns the block.
    void setTheme(const QJsonObject &theme);
    // Sends a left click at a cell to the server's terminal, which reports a
    // link under it with url_clicked.
    void click(int column, int row, const QString &mods);
    // Uploads local files to the terminal's machine as one batch. Once all
    // have arrived, the terminal types their paths.
    void upload(const QStringList &paths);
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

    // How this client claims the pty's size: "take" or "request".
    static QString ownershipMode();

signals:
    void childExited(int exitCode);
    void ended(const QString &reason);
    // Something went wrong with an upload, for the status line.
    void uploadFailed(const QString &message);

private:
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
};
