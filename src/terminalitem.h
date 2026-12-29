#pragma once

// One terminal screen, drawn from a libghostty-vt terminal. It knows nothing
// about Rex: something else feeds it bytes and carries its input away.

#include <QByteArray>
#include <QColor>
#include <QJsonObject>
#include <QQuickPaintedItem>
#include <QUrl>

typedef struct GhosttyTerminalImpl *GhosttyTerminal;

class TerminalItem : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(int cols READ cols NOTIFY gridSizeChanged)
    Q_PROPERTY(int rows READ rows NOTIFY gridSizeChanged)
    // The background of selected cells. Left unset, selected cells swap
    // their foreground and background instead.
    Q_PROPERTY(QColor selectionColor READ selectionColor WRITE setSelectionColor NOTIFY selectionColorChanged)
    // In points. Changing it refits the grid, which resizes the pty.
    Q_PROPERTY(qreal fontSize READ fontSize WRITE setFontSize NOTIFY fontSizeChanged)
    // Whether a finished selection also goes to the clipboard; it always goes
    // to the primary selection.
    Q_PROPERTY(bool copyOnSelect MEMBER m_copyOnSelect)
    // A picture of a terminal somebody else sizes: the text shrinks, down to
    // what can still be read, until the terminal's width fits the item. When
    // its height doesn't, the rows around the cursor show, where programs
    // write, and scrolling up goes through the rest. fontSize is then the
    // largest the text gets.
    Q_PROPERTY(bool preview READ preview WRITE setPreview NOTIFY previewChanged)

public:
    explicit TerminalItem(QQuickItem *parent = nullptr);
    ~TerminalItem() override;

    int cols() const;
    // One cell in the units mouse positions are reported in.
    QSize cellSize() const;
    int rows() const;

    QColor selectionColor() const;
    qreal fontSize() const;
    void setFontSize(qreal points);
    bool preview() const;
    void setPreview(bool on);
    void setSelectionColor(const QColor &color);

    // Replaces the terminal with one restored from a Ghostty snapshot
    // (the bytes starting with "GHOSTSNP"). Returns false if it can't be read.
    Q_INVOKABLE bool restoreSnapshot(const QByteArray &snapshot);

    // Program output, in VT bytes, applied after the snapshot.
    Q_INVOKABLE void feed(const QByteArray &vt);

    // The size the program's pty really has. The server decides it, so the
    // local terminal follows this rather than the item's geometry.
    Q_INVOKABLE void resizeGrid(int cols, int rows);
    // The pty's cell in pixels, for a preview: programs that ask for the
    // mouse in pixels count in the pty's cells, not in the smaller ones here.
    void setPtyCell(QSize cell);

    // For the pane's context menu.
    Q_INVOKABLE bool hasSelection() const;
    Q_INVOKABLE void copySelection();
    Q_INVOKABLE void paste();

    // Rex's "theme" message: default foreground, background and cursor as
    // RRGGBB or #RRGGBB, and "palette" as "index=RRGGBB" changes to the
    // 256-color palette. A color left out is the built-in one, and each
    // call replaces the theme before it. A restored snapshot keeps its own
    // colors until the next call; Rex sends a theme after each snapshot.
    Q_INVOKABLE void setTheme(const QJsonObject &theme);

    void paint(QPainter *painter) override;

    // Rex's look settings: a bar or underline cursor's thickness in pixels
    // (0 for one that follows the font), rounded cursor corners, and bold
    // text in the eight basic colors drawn in their bright versions.
    void setLook(int cursorThickness, bool roundCursor, bool boldIsBright);

    // For a block whose items can be dragged out, such as a file browser:
    // a left press asks for what's under it with dragRequested, and once
    // offerDrag answers, moving away drags that out as Rex items (and as
    // local files, when `urls` has any), instead of selecting text.
    void setDragSource(bool on) { m_dragSource = on; }
    void offerDrag(const QByteArray &items, const QList<QUrl> &urls);
    // Whether the program has the mouse, as Claude Code does, so that a click
    // is orex's only with Shift.
    bool programTakesMouse() const;
    // Whether a mouse button that went down on this pane is still down.
    bool mouseHeld() const { return m_mouseHeld; }
    static constexpr char kItemsMime[] = "application/x-orex-rex-items";

signals:
    // A right click, at a point in the item, for the pane's context menu.
    void contextMenuRequested(QPointF position);
    void fontSizeChanged();
    void previewChanged();
    // The pointer came into the pane, for focus that follows the mouse.
    void pointerEntered();
    // Bytes to send to the program: encoded keys, pastes, mouse reports.
    void input(const QByteArray &bytes);
    // The cols and rows that fit the item at its current size and font.
    // The owner of the pty asks the server for this size.
    void gridSizeChanged(int cols, int rows);
    void selectionColorChanged();
    // A left click that selected nothing, at a cell of the screen as the
    // server sees it, with mods written the way Rex writes them ("ctrl+alt").
    // The server decides whether a link was hit and says so in url_clicked.
    void clicked(int column, int row, const QString &mods);
    // Local files and folders dropped on the terminal at a cell, to hand to
    // its block. A pasted image comes with no cell: (-1, -1).
    void filesDropped(const QStringList &paths, QPoint cell);
    // A left press on a drag source, at a cell, for offerDrag.
    void dragRequested(QPoint cell);
    // Items dragged out of a pane of orex dropped here, as offerDrag got them.
    void itemsDropped(const QByteArray &items, QPoint cell);
    // The pointer is over a file path on screen (empty when it leaves one), at a
    // point in the item. The path is as the program printed it, maybe relative.
    void pathHovered(const QString &path, QPointF position);
    // A click on a file path, instead of a click sent to the server. With Ctrl
    // it asks for the desktop's app.
    void pathClicked(const QString &path, bool inApp);

protected:
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
    void geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) override;
    void focusInEvent(QFocusEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseUngrabEvent() override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void hoverMoveEvent(QHoverEvent *event) override;
    void hoverEnterEvent(QHoverEvent *event) override;
    void hoverLeaveEvent(QHoverEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private:
    void startDrag(QPointF pos);
    bool m_copyOnSelect = true;
    bool m_dragSource = false;
    bool m_mouseHeld = false;
    QByteArray m_dragItems;  // the offer for the press in progress
    QList<QUrl> m_dragUrls;
    QPointF m_pressPos;
    struct Private;
    Private *d;
};
