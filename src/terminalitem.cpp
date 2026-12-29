#include "terminalitem.h"

#include "filepaths.h"

// libghostty has struct fields named "emit", which Qt defines as an empty
// macro, so the macro is set aside while its headers are read.
#pragma push_macro("emit")
#undef emit
#include <ghostty/vt.h>
#pragma pop_macro("emit")

#include <QClipboard>
#include <QCursor>
#include <QDateTime>
#include <QDrag>
#include <QImage>
#include <QStandardPaths>
#include <QDropEvent>
#include <QMimeData>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QHoverEvent>
#include <QInputMethod>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QStyleHints>
#include <QTimer>
#include <QtMath>

#include <utility>
#include <vector>

namespace {

QColor toColor(GhosttyColorRgb c)
{
    return QColor(c.r, c.g, c.b);
}

// libghostty-vt leaves PNG decoding to its host, and an image a program
// sends with the Kitty graphics protocol is usually a PNG.
bool decodePng(void *, const GhosttyAllocator *allocator, const uint8_t *data, size_t len, GhosttySysImage *out)
{
    const QImage image = QImage::fromData(data, int(len), "PNG").convertToFormat(QImage::Format_RGBA8888);
    if (image.isNull())
        return false;
    const size_t size = size_t(image.width()) * size_t(image.height()) * 4;
    out->data = ghostty_alloc(allocator, size);
    if (!out->data)
        return false;
    for (int y = 0; y < image.height(); ++y)
        memcpy(out->data + size_t(y) * image.width() * 4, image.constScanLine(y), size_t(image.width()) * 4);
    out->width = uint32_t(image.width());
    out->height = uint32_t(image.height());
    out->data_len = size;
    return true;
}

// Ghostty names keys by their place on a US keyboard, and Qt names them by
// the character they produce, so the shifted punctuation keys are listed
// under the key that types them on a US layout. The unshifted codepoint is
// what the Kitty keyboard protocol reports as the key's identity.
struct KeyMapping {
    GhosttyKey key = GHOSTTY_KEY_UNIDENTIFIED;
    char32_t unshifted = 0;
};

KeyMapping mapKey(int key, bool keypad)
{
    if (key >= Qt::Key_A && key <= Qt::Key_Z)
        return {GhosttyKey(GHOSTTY_KEY_A + (key - Qt::Key_A)), char32_t('a' + (key - Qt::Key_A))};
    if (key >= Qt::Key_0 && key <= Qt::Key_9) {
        const int n = key - Qt::Key_0;
        return {GhosttyKey((keypad ? GHOSTTY_KEY_NUMPAD_0 : GHOSTTY_KEY_DIGIT_0) + n), char32_t('0' + n)};
    }
    if (key >= Qt::Key_F1 && key <= Qt::Key_F25)
        return {GhosttyKey(GHOSTTY_KEY_F1 + (key - Qt::Key_F1)), 0};

    if (keypad) {
        switch (key) {
        case Qt::Key_Plus: return {GHOSTTY_KEY_NUMPAD_ADD, '+'};
        case Qt::Key_Minus: return {GHOSTTY_KEY_NUMPAD_SUBTRACT, '-'};
        case Qt::Key_Asterisk: return {GHOSTTY_KEY_NUMPAD_MULTIPLY, '*'};
        case Qt::Key_Slash: return {GHOSTTY_KEY_NUMPAD_DIVIDE, '/'};
        case Qt::Key_Period: return {GHOSTTY_KEY_NUMPAD_DECIMAL, '.'};
        case Qt::Key_Comma: return {GHOSTTY_KEY_NUMPAD_COMMA, ','};
        case Qt::Key_Equal: return {GHOSTTY_KEY_NUMPAD_EQUAL, '='};
        case Qt::Key_Enter: return {GHOSTTY_KEY_NUMPAD_ENTER, 0};
        default: break;
        }
    }

    switch (key) {
    case Qt::Key_QuoteLeft: case Qt::Key_AsciiTilde: return {GHOSTTY_KEY_BACKQUOTE, '`'};
    case Qt::Key_Backslash: case Qt::Key_Bar: return {GHOSTTY_KEY_BACKSLASH, '\\'};
    case Qt::Key_BracketLeft: case Qt::Key_BraceLeft: return {GHOSTTY_KEY_BRACKET_LEFT, '['};
    case Qt::Key_BracketRight: case Qt::Key_BraceRight: return {GHOSTTY_KEY_BRACKET_RIGHT, ']'};
    case Qt::Key_Comma: case Qt::Key_Less: return {GHOSTTY_KEY_COMMA, ','};
    case Qt::Key_Equal: case Qt::Key_Plus: return {GHOSTTY_KEY_EQUAL, '='};
    case Qt::Key_Minus: case Qt::Key_Underscore: return {GHOSTTY_KEY_MINUS, '-'};
    case Qt::Key_Period: case Qt::Key_Greater: return {GHOSTTY_KEY_PERIOD, '.'};
    case Qt::Key_Apostrophe: case Qt::Key_QuoteDbl: return {GHOSTTY_KEY_QUOTE, '\''};
    case Qt::Key_Semicolon: case Qt::Key_Colon: return {GHOSTTY_KEY_SEMICOLON, ';'};
    case Qt::Key_Slash: case Qt::Key_Question: return {GHOSTTY_KEY_SLASH, '/'};
    case Qt::Key_Exclam: return {GHOSTTY_KEY_DIGIT_1, '1'};
    case Qt::Key_At: return {GHOSTTY_KEY_DIGIT_2, '2'};
    case Qt::Key_NumberSign: return {GHOSTTY_KEY_DIGIT_3, '3'};
    case Qt::Key_Dollar: return {GHOSTTY_KEY_DIGIT_4, '4'};
    case Qt::Key_Percent: return {GHOSTTY_KEY_DIGIT_5, '5'};
    case Qt::Key_AsciiCircum: return {GHOSTTY_KEY_DIGIT_6, '6'};
    case Qt::Key_Ampersand: return {GHOSTTY_KEY_DIGIT_7, '7'};
    case Qt::Key_Asterisk: return {GHOSTTY_KEY_DIGIT_8, '8'};
    case Qt::Key_ParenLeft: return {GHOSTTY_KEY_DIGIT_9, '9'};
    case Qt::Key_ParenRight: return {GHOSTTY_KEY_DIGIT_0, '0'};
    case Qt::Key_Space: return {GHOSTTY_KEY_SPACE, ' '};

    case Qt::Key_Backspace: return {GHOSTTY_KEY_BACKSPACE, 0};
    // Qt reports Shift+Tab as its own key; the Shift modifier is still set.
    case Qt::Key_Tab: case Qt::Key_Backtab: return {GHOSTTY_KEY_TAB, 0};
    case Qt::Key_Return: case Qt::Key_Enter: return {GHOSTTY_KEY_ENTER, 0};
    case Qt::Key_Escape: return {GHOSTTY_KEY_ESCAPE, 0};
    case Qt::Key_Insert: return {GHOSTTY_KEY_INSERT, 0};
    case Qt::Key_Delete: return {GHOSTTY_KEY_DELETE, 0};
    case Qt::Key_Home: return {GHOSTTY_KEY_HOME, 0};
    case Qt::Key_End: return {GHOSTTY_KEY_END, 0};
    case Qt::Key_PageUp: return {GHOSTTY_KEY_PAGE_UP, 0};
    case Qt::Key_PageDown: return {GHOSTTY_KEY_PAGE_DOWN, 0};
    case Qt::Key_Up: return {GHOSTTY_KEY_ARROW_UP, 0};
    case Qt::Key_Down: return {GHOSTTY_KEY_ARROW_DOWN, 0};
    case Qt::Key_Left: return {GHOSTTY_KEY_ARROW_LEFT, 0};
    case Qt::Key_Right: return {GHOSTTY_KEY_ARROW_RIGHT, 0};

    // Modifier keys produce nothing in legacy mode, but the Kitty protocol
    // can ask for them, so they need real key codes too.
    case Qt::Key_Shift: return {GHOSTTY_KEY_SHIFT_LEFT, 0};
    case Qt::Key_Control: return {GHOSTTY_KEY_CONTROL_LEFT, 0};
    case Qt::Key_Alt: return {GHOSTTY_KEY_ALT_LEFT, 0};
    case Qt::Key_Meta: case Qt::Key_Super_L: return {GHOSTTY_KEY_META_LEFT, 0};
    case Qt::Key_Super_R: return {GHOSTTY_KEY_META_RIGHT, 0};
    case Qt::Key_CapsLock: return {GHOSTTY_KEY_CAPS_LOCK, 0};
    case Qt::Key_NumLock: return {GHOSTTY_KEY_NUM_LOCK, 0};
    case Qt::Key_ScrollLock: return {GHOSTTY_KEY_SCROLL_LOCK, 0};
    case Qt::Key_Menu: return {GHOSTTY_KEY_CONTEXT_MENU, 0};
    case Qt::Key_Print: return {GHOSTTY_KEY_PRINT_SCREEN, 0};
    case Qt::Key_Pause: return {GHOSTTY_KEY_PAUSE, 0};
    default: return {};
    }
}

GhosttyMods mapMods(Qt::KeyboardModifiers m)
{
    GhosttyMods mods = 0;
    if (m & Qt::ShiftModifier) mods |= GHOSTTY_MODS_SHIFT;
    if (m & Qt::ControlModifier) mods |= GHOSTTY_MODS_CTRL;
    if (m & Qt::AltModifier) mods |= GHOSTTY_MODS_ALT;
    if (m & Qt::MetaModifier) mods |= GHOSTTY_MODS_SUPER;
    return mods;
}

// The encoder wants the text a key types before Ctrl turns it into a control
// character, and it must not see control characters at all. Qt gives "\x03"
// for Ctrl+C, so such text is dropped and the encoder works from the key.
bool isPrintable(const QString &text)
{
    if (text.isEmpty())
        return false;
    for (QChar c : text) {
        if (c.unicode() < 0x20 || c.unicode() == 0x7f)
            return false;
    }
    return true;
}

bool modeEnabled(GhosttyTerminal term, GhosttyMode mode)
{
    GhosttyTerminalModeConfig config{mode, false};
    return ghostty_terminal_get(term, GHOSTTY_TERMINAL_DATA_MODE, &config) == GHOSTTY_SUCCESS
        && config.value;
}

GhosttyMouseButton mapButton(Qt::MouseButton button)
{
    switch (button) {
    case Qt::LeftButton: return GHOSTTY_MOUSE_BUTTON_LEFT;
    case Qt::RightButton: return GHOSTTY_MOUSE_BUTTON_RIGHT;
    case Qt::MiddleButton: return GHOSTTY_MOUSE_BUTTON_MIDDLE;
    default: return GHOSTTY_MOUSE_BUTTON_UNKNOWN;
    }
}

} // namespace

struct TerminalItem::Private {
    TerminalItem *q = nullptr;

    GhosttyTerminal term = nullptr;
    GhosttyRenderState render = nullptr;
    GhosttyRenderStateRowIterator rowIter = nullptr;
    GhosttyRenderStateRowCells rowCells = nullptr;
    GhosttyKeyEncoder encoder = nullptr;
    GhosttyKeyEvent keyEvent = nullptr;
    GhosttyMouseEncoder mouseEncoder = nullptr;
    GhosttyMouseEvent mouseEvent = nullptr;
    GhosttySelectionGesture gesture = nullptr;
    GhosttySelectionGestureEvent gesturePress = nullptr;
    GhosttySelectionGestureEvent gestureDrag = nullptr;
    GhosttySelectionGestureEvent gestureRelease = nullptr;
    GhosttyRenderStateImageIterator imageIter = nullptr;

    // Kitty graphics images on screen, decoded once per change of their
    // pixels: the key is the image ID, the value its generation and image.
    QHash<uint32_t, std::pair<uint64_t, QImage>> images;
    struct Placement {
        QRectF target, source;
        uint32_t id;
        bool aboveText;
    };
    QList<Placement> placements;
    void readPlacements();
    void drawPlacements(QPainter *p, bool aboveText);

    // Index 0 is regular; bit 0 adds bold and bit 1 adds italic.
    QFont fonts[4];
    int cellWidth = 1;
    int cellHeight = 1;
    qreal baseline = 0;
    qreal underlineOffset = 0;
    qreal strikeOffset = 0;
    qreal lineWidth = 1;

    int fitCols = 0;
    int fitRows = 0;

    // True while an update() is already waiting for the next frame, so a
    // burst of feed() calls asks the scene graph for one repaint, not many.
    bool repaintQueued = false;

    QString preedit;
    QColor selectionColor;

    // libghostty's own default colors, which a theme falls back to.
    GhosttyColorRgb builtinFg{};
    GhosttyColorRgb builtinBg{};
    bool hasSelection = false;

    // True while the program holds the screen with synchronized output. The
    // render state then keeps the frame captured when the hold began.
    bool held = false;
    QTimer holdTimer;

    QTimer blinkTimer;
    bool blinkOn = true;
    bool cursorBlinks = false;

    // True while a button press went to the program as a mouse report, so
    // its drag and release go there too even if Shift changes midway.
    bool pressReported = false;
    int wheelAngle = 0;

    // One cell of the row being painted, already resolved to colors.
    struct Cell {
        int x = 0;
        int width = 1;
        QString text;
        QColor fg;
        QColor bg;
        bool hasBg = false;
        int font = 0;
        bool faint = false;
        bool invisible = false;
        bool underline = false;
        bool strike = false;
        QColor underlineColor;
    };
    std::vector<Cell> line;
    QByteArray textBuf = QByteArray(64, Qt::Uninitialized);

    // The text of each row as last painted, a string per cell, for finding
    // file paths under the pointer in what's actually on screen.
    QList<QStringList> screen;
    // The file path under the pointer, and the cells it covers (x1..x2 on row y).
    QPointF hoverPos;
    QString hoverPath;
    QList<QLine> hoverCells;
    QString pathAt(int column, int row, QList<QLine> *cells) const;
    void updateHover(QPointF pos);

    static void onRenderHold(GhosttyTerminal terminal, void *userdata, bool held);
    void installCallbacks();
    void endHold();
    void setupFont(qreal points);
    // Recomputes the cols and rows that fit, and announces a change.
    void refit(TerminalItem *q);
    qreal pointSize = 12;
    bool preview = false;
    // Picks the preview's text size for the item's width and the terminal's.
    void fitPreview();
    // The terminal's row at the preview's top edge: the one that keeps the
    // cursor in view (follow), or where scrolling put it (panned).
    int top = 0;
    int follow = 0;
    bool panned = false;
    QSize ptyCell;
    // How many of the terminal's rows don't fit the preview's height.
    int hiddenRows() const;
    // A point of the item as one on the terminal's screen.
    QPointF onGrid(QPointF pos) const { return pos + QPointF(0, top * cellHeight); }
    void scheduleRepaint();
    void resetBlink();
    void readCell(int x, const GhosttyRenderStateColors &colors, int selStart, int selEnd);
    void drawLine(QPainter *p, int y);

    QByteArray encodeKey(GhosttyKeyAction action, GhosttyKey key, GhosttyMods mods,
                         const QByteArray &utf8, char32_t unshifted);
    void sendKey(QKeyEvent *e, GhosttyKeyAction action);
    void sendUserInput(const QByteArray &bytes);
    void paste(QClipboard::Mode mode);
    bool pasteImage(QClipboard::Mode mode);
    void reportFocus(GhosttyFocusEvent event);

    bool mouseTracking(Qt::KeyboardModifiers mods) const;
    void sendMouse(GhosttyMouseAction action, GhosttyMouseButton button, Qt::KeyboardModifiers mods,
                   QPointF pos, bool anyPressed);
    void scrollViewport(intptr_t rows);
    void scrollToBottom();

    // The scrollbar floats over the right edge while the view is scrolled
    // back, the pointer is near that edge, or its thumb is being dragged.
    static constexpr int kBarZone = 12;
    bool barHover = false;
    bool barDrag = false;
    int cursorThickness = 0;  // 0: follows the font
    bool roundCursor = false;
    bool boldIsBright = false;
    QRectF barThumb(qreal width, qreal height) const;
    void dragBar(qreal y, qreal height);

    bool gridRefAt(QPointF pos, GhosttyGridRef *ref) const;
    void applySelection(const GhosttySelection *selection);
    QByteArray selectionText() const;
    void copySelection(QClipboard::Mode mode);
};

void TerminalItem::Private::onRenderHold(GhosttyTerminal, void *userdata, bool held)
{
    auto *d = static_cast<Private *>(userdata);
    if (held) {
        // Nothing after the start of the hold has been applied yet, so this
        // is the finished frame the program wants left on screen.
        ghostty_render_state_update(d->render, d->term);
        d->held = true;
        d->holdTimer.start();
    } else {
        d->held = false;
        d->holdTimer.stop();
        d->scheduleRepaint();
    }
}

void TerminalItem::Private::installCallbacks()
{
    ghostty_terminal_set(term, GHOSTTY_TERMINAL_OPT_USERDATA, this);
    ghostty_terminal_set(term, GHOSTTY_TERMINAL_OPT_RENDER_HOLD,
                         reinterpret_cast<const void *>(&Private::onRenderHold));
}

// The terminal has no clock, so a program that never releases its hold
// would freeze the pane. This also runs when the user scrolls or selects,
// since showing what they asked for matters more than a tidy frame.
void TerminalItem::Private::endHold()
{
    if (!held)
        return;
    // Setting the mode directly doesn't call the hold callback.
    GhosttyTerminalModeConfig config{GHOSTTY_MODE_SYNCHRONIZED_OUTPUT, false};
    ghostty_terminal_set(term, GHOSTTY_TERMINAL_OPT_MODE, &config);
    held = false;
    holdTimer.stop();
    scheduleRepaint();
}

void TerminalItem::Private::setupFont(qreal points)
{
    QFont base = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    base.setPointSizeF(points);
    base.setKerning(false);

    // The grid uses whole pixels so that cell backgrounds meet without seams,
    // but a font's advance is rarely a whole number. Letter spacing makes up
    // the difference, so a run of ASCII drawn in one call lands on the grid.
    const QFontMetricsF fm(base);
    cellWidth = qMax(1, qCeil(fm.horizontalAdvance(QLatin1Char('M'))));
    cellHeight = qMax(1, qCeil(fm.height()));
    baseline = fm.ascent() + (cellHeight - fm.height()) / 2;
    underlineOffset = fm.underlinePos();
    strikeOffset = -fm.strikeOutPos();
    lineWidth = qMax<qreal>(1, fm.lineWidth());

    for (int i = 0; i < 4; ++i) {
        QFont f = base;
        f.setBold(i & 1);
        f.setItalic(i & 2);
        const qreal advance = QFontMetricsF(f).horizontalAdvance(QLatin1Char('M'));
        f.setLetterSpacing(QFont::AbsoluteSpacing, cellWidth - advance);
        fonts[i] = f;
    }
}

void TerminalItem::Private::scheduleRepaint()
{
    // During a hold the captured frame stays on screen; the end of the hold
    // asks for the repaint.
    if (repaintQueued || held)
        return;
    repaintQueued = true;
    q->update();
    // The input method places its candidate window from the cursor
    // rectangle, which moves with program output.
    if (q->hasActiveFocus())
        QGuiApplication::inputMethod()->update(Qt::ImCursorRectangle);
}

// A cursor that just moved or was typed at is shown at once, and the blink
// starts over from there.
void TerminalItem::Private::resetBlink()
{
    if (!blinkOn) {
        blinkOn = true;
        q->update();
    }
    if (blinkTimer.isActive())
        blinkTimer.start();
}

void TerminalItem::Private::readCell(int x, const GhosttyRenderStateColors &colors, int selStart, int selEnd)
{
    GhosttyCell raw = 0;
    ghostty_render_state_row_cells_get(rowCells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_RAW, &raw);
    GhosttyCellWide wide = GHOSTTY_CELL_WIDE_NARROW;
    ghostty_cell_get(raw, GHOSTTY_CELL_DATA_WIDE, &wide);
    // The wide character before this spacer already covers it.
    if (wide == GHOSTTY_CELL_WIDE_SPACER_TAIL)
        return;

    GhosttyStyle style{};
    ghostty_render_state_row_cells_get(rowCells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE, &style);

    Cell cell;
    cell.x = x;
    cell.width = wide == GHOSTTY_CELL_WIDE_WIDE ? 2 : 1;

    GhosttyBuffer buf{reinterpret_cast<uint8_t *>(textBuf.data()), size_t(textBuf.size()), 0};
    GhosttyResult r = ghostty_render_state_row_cells_get(
        rowCells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_UTF8, &buf);
    if (r == GHOSTTY_OUT_OF_SPACE) {
        textBuf.resize(qsizetype(buf.len));
        buf = {reinterpret_cast<uint8_t *>(textBuf.data()), size_t(textBuf.size()), 0};
        r = ghostty_render_state_row_cells_get(
            rowCells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_UTF8, &buf);
    }
    if (r == GHOSTTY_SUCCESS && buf.len > 0)
        cell.text = QString::fromUtf8(textBuf.constData(), qsizetype(buf.len));

    // A cell without its own color takes the terminal's default, which the
    // render state reports with the palette.
    GhosttyColorRgb rgb;
    cell.fg = ghostty_render_state_row_cells_get(rowCells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_FG_COLOR, &rgb)
            == GHOSTTY_SUCCESS
        ? toColor(rgb)
        : toColor(colors.foreground);
    cell.hasBg = ghostty_render_state_row_cells_get(rowCells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_BG_COLOR, &rgb)
        == GHOSTTY_SUCCESS;
    cell.bg = cell.hasBg ? toColor(rgb) : toColor(colors.background);
    if (style.flags & GHOSTTY_STYLE_FLAG_INVERSE) {
        std::swap(cell.fg, cell.bg);
        cell.hasBg = true;
    }
    if (x >= selStart && x <= selEnd) {
        if (selectionColor.isValid())
            cell.bg = selectionColor;
        else
            std::swap(cell.fg, cell.bg);
        cell.hasBg = true;
    }

    // libghostty leaves bold colors to the client: with Rex's "Bold text
    // uses bright colors", the eight basic colors turn bright when bold.
    if (boldIsBright && (style.flags & GHOSTTY_STYLE_FLAG_BOLD) && style.fg_color.tag == GHOSTTY_STYLE_COLOR_PALETTE &&
        style.fg_color.value.palette < 8 && !(style.flags & GHOSTTY_STYLE_FLAG_INVERSE))
        cell.fg = toColor(colors.palette[style.fg_color.value.palette + 8]);
    cell.font = (style.flags & GHOSTTY_STYLE_FLAG_BOLD ? 1 : 0) | (style.flags & GHOSTTY_STYLE_FLAG_ITALIC ? 2 : 0);
    cell.faint = style.flags & GHOSTTY_STYLE_FLAG_FAINT;
    // Kitty's Unicode placeholders (U+10EEEE, as Claude Code shows images)
    // only mark where an image goes; the image is drawn there instead.
    cell.invisible = (style.flags & GHOSTTY_STYLE_FLAG_INVISIBLE) || cell.text.startsWith(QStringLiteral("\U0010EEEE"));
    cell.strike = style.flags & GHOSTTY_STYLE_FLAG_STRIKETHROUGH;
    cell.underline = GHOSTTY_STYLE_UNDERLINE(style) != GHOSTTY_SGR_UNDERLINE_NONE;
    switch (style.underline_color.tag) {
    case GHOSTTY_STYLE_COLOR_PALETTE:
        cell.underlineColor = toColor(colors.palette[style.underline_color.value.palette]);
        break;
    case GHOSTTY_STYLE_COLOR_RGB:
        cell.underlineColor = toColor(style.underline_color.value.rgb);
        break;
    default:
        cell.underlineColor = cell.fg;
        break;
    }
    line.push_back(std::move(cell));
}

void TerminalItem::Private::drawLine(QPainter *p, int y)
{
    const int top = y * cellHeight;
    for (const Cell &c : line) {
        if (c.hasBg)
            p->fillRect(c.x * cellWidth, top, c.width * cellWidth, cellHeight, c.bg);
    }

    auto penColor = [](const Cell &c) {
        QColor color = c.fg;
        if (c.faint)
            color.setAlphaF(0.5f);
        return color;
    };

    // Plain ASCII in one font and color is drawn as one string, because a
    // drawText call per cell is slow on a full screen. Anything else may come
    // from a fallback font with its own advance, so it gets a call per cell
    // to stay on the grid.
    QString run;
    const Cell *runStart = nullptr;
    auto flush = [&] {
        if (runStart && !run.trimmed().isEmpty()) {
            p->setFont(fonts[runStart->font]);
            p->setPen(penColor(*runStart));
            p->drawText(QPointF(runStart->x * cellWidth, top + baseline), run);
        }
        run.clear();
        runStart = nullptr;
    };
    for (const Cell &c : line) {
        if (c.invisible || c.text.isEmpty()) {
            flush();
            continue;
        }
        const bool ascii = c.text.size() == 1 && c.text[0].unicode() >= 0x20 && c.text[0].unicode() < 0x7f;
        if (ascii && runStart && runStart->font == c.font && runStart->fg == c.fg
            && runStart->faint == c.faint && runStart->x + run.size() == c.x) {
            run += c.text;
            continue;
        }
        flush();
        if (ascii) {
            runStart = &c;
            run = c.text;
            continue;
        }
        p->setFont(fonts[c.font]);
        p->setPen(penColor(c));
        p->drawText(QPointF(c.x * cellWidth, top + baseline), c.text);
    }
    flush();

    for (const Cell &c : line) {
        const qreal left = c.x * cellWidth;
        const qreal width = c.width * cellWidth;
        if (c.underline)
            p->fillRect(QRectF(left, top + baseline + underlineOffset, width, lineWidth), c.underlineColor);
        if (c.strike)
            p->fillRect(QRectF(left, top + baseline + strikeOffset, width, lineWidth), penColor(c));
    }
}

QByteArray TerminalItem::Private::encodeKey(GhosttyKeyAction action, GhosttyKey key, GhosttyMods mods,
                                            const QByteArray &utf8, char32_t unshifted)
{
    ghostty_key_event_set_action(keyEvent, action);
    ghostty_key_event_set_key(keyEvent, key);
    ghostty_key_event_set_mods(keyEvent, mods);
    // Shift is spent on choosing the character when the key types one, so
    // the encoder must not report it again as a modifier.
    ghostty_key_event_set_consumed_mods(keyEvent, utf8.isEmpty() ? 0 : (mods & GHOSTTY_MODS_SHIFT));
    ghostty_key_event_set_composing(keyEvent, false);
    ghostty_key_event_set_utf8(keyEvent, utf8.isEmpty() ? GhosttyString{} : GhosttyString{reinterpret_cast<const uint8_t *>(utf8.constData()), size_t(utf8.size())});
    ghostty_key_event_set_unshifted_codepoint(keyEvent, unshifted);

    // The program can switch cursor-key or Kitty keyboard modes at any time,
    // so the encoder is brought up to date before every key.
    ghostty_key_encoder_set_from_terminal(encoder, term);

    char buf[128];
    size_t len = 0;
    GhosttyResult r = ghostty_key_encoder_encode(encoder, keyEvent, reinterpret_cast<uint8_t *>(buf), sizeof buf, &len);
    if (r == GHOSTTY_OUT_OF_SPACE) {
        QByteArray big(qsizetype(len), Qt::Uninitialized);
        r = ghostty_key_encoder_encode(encoder, keyEvent, reinterpret_cast<uint8_t *>(big.data()), size_t(big.size()), &len);
        return r == GHOSTTY_SUCCESS ? big.left(qsizetype(len)) : QByteArray();
    }
    return r == GHOSTTY_SUCCESS ? QByteArray(buf, qsizetype(len)) : QByteArray();
}

void TerminalItem::Private::sendKey(QKeyEvent *e, GhosttyKeyAction action)
{
    const KeyMapping mapping = mapKey(e->key(), e->modifiers() & Qt::KeypadModifier);
    const QString text = isPrintable(e->text()) ? e->text() : QString();
    char32_t unshifted = mapping.unshifted;
    if (!unshifted && !text.isEmpty())
        unshifted = text.toLower().toUcs4().value(0);

    const QByteArray bytes = encodeKey(action, mapping.key, mapMods(e->modifiers()), text.toUtf8(), unshifted);
    if (bytes.isEmpty())
        return;
    // A release only reaches the program under the Kitty protocol. It isn't
    // typing, so it leaves the selection and the scroll position alone.
    if (action == GHOSTTY_KEY_ACTION_RELEASE)
        emit q->input(bytes);
    else
        sendUserInput(bytes);
}

// What the user types goes to the live screen: the view returns to the
// bottom, a selection made for copying is done with, and the cursor shows.
void TerminalItem::Private::sendUserInput(const QByteArray &bytes)
{
    applySelection(nullptr);
    scrollToBottom();
    resetBlink();
    emit q->input(bytes);
}

void TerminalItem::Private::paste(QClipboard::Mode mode)
{
    QByteArray data = QGuiApplication::clipboard()->text(mode).toUtf8();
    if (data.isEmpty()) {
        pasteImage(mode);
        return;
    }

    // ghostty_terminal_paste would need a write-pty callback, and that would
    // also make this local copy answer the program's queries, which the
    // server's terminal already does. The encoder alone does the framing.
    const bool bracketed = modeEnabled(term, GHOSTTY_MODE_BRACKETED_PASTE);
    // Bracketing adds "\e[200~" and "\e[201~"; nothing else grows.
    QByteArray out(data.size() + 12, Qt::Uninitialized);
    size_t written = 0;
    GhosttyResult r = ghostty_paste_encode(data.data(), size_t(data.size()), bracketed,
                                           reinterpret_cast<uint8_t *>(out.data()), size_t(out.size()), &written);
    if (r == GHOSTTY_OUT_OF_SPACE) {
        out.resize(qsizetype(written));
        r = ghostty_paste_encode(data.data(), size_t(data.size()), bracketed,
                                 reinterpret_cast<uint8_t *>(out.data()), size_t(out.size()), &written);
    }
    if (r != GHOSTTY_SUCCESS || written == 0)
        return;
    // Pasting the selection is the usual reason to have one, so the paste
    // keeps it, unlike typing.
    scrollToBottom();
    emit q->input(out.left(qsizetype(written)));
}

// An image on the clipboard, such as a screenshot, goes up as a file the way
// a dropped one does, and the terminal types its path: the program can't read
// this machine's clipboard, and may not even run on it.
bool TerminalItem::Private::pasteImage(QClipboard::Mode mode)
{
    const QImage image = QGuiApplication::clipboard()->image(mode);
    if (image.isNull())
        return false;
    // ponytail: runtime dir is tmpfs and cleared at logout, so these are never deleted by hand.
    const QString path = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)
        + QDateTime::currentDateTime().toString("/'paste-'yyyyMMdd-hhmmss-zzz'.png'");
    if (!image.save(path))
        return false;
    emit q->filesDropped({path}, QPoint(-1, -1));
    return true;
}

void TerminalItem::Private::reportFocus(GhosttyFocusEvent event)
{
    if (!modeEnabled(term, GHOSTTY_MODE_FOCUS_EVENT))
        return;
    char buf[8];
    size_t len = 0;
    if (ghostty_focus_encode(event, reinterpret_cast<uint8_t *>(buf), sizeof buf, &len) == GHOSTTY_SUCCESS && len > 0)
        emit q->input(QByteArray(buf, qsizetype(len)));
}

// Shift keeps the mouse for selecting even when the program wants it, as in
// most terminals.
bool TerminalItem::Private::mouseTracking(Qt::KeyboardModifiers mods) const
{
    bool tracking = false;
    ghostty_terminal_get(term, GHOSTTY_TERMINAL_DATA_MOUSE_TRACKING, &tracking);
    // Shift selects even over a program that takes the mouse, and so does
    // Alt, for a rectangle: Claude Code takes the mouse.
    return tracking && !(mods & (Qt::ShiftModifier | Qt::AltModifier));
}

void TerminalItem::Private::sendMouse(GhosttyMouseAction action, GhosttyMouseButton button,
                                      Qt::KeyboardModifiers mods, QPointF pos, bool anyPressed)
{
    // The program picks the tracking mode and report format, so they are
    // read from the terminal for every event, like the key encoder's modes.
    ghostty_mouse_encoder_set_from_terminal(mouseEncoder, term);
    GhosttyMouseEncoderSize size = GHOSTTY_INIT_SIZED(GhosttyMouseEncoderSize);
    size.screen_width = uint32_t(qMax(1.0, q->width()));
    size.screen_height = uint32_t(qMax(1.0, q->height()));
    size.cell_width = uint32_t(cellWidth);
    size.cell_height = uint32_t(cellHeight);
    if (preview) {
        uint16_t cols = 0;
        uint16_t rows = 0;
        ghostty_terminal_get(term, GHOSTTY_TERMINAL_DATA_COLS, &cols);
        ghostty_terminal_get(term, GHOSTTY_TERMINAL_DATA_ROWS, &rows);
        const QSize cell = ptyCell.isEmpty() ? QSize(cellWidth, cellHeight) : ptyCell;
        pos = QPointF(pos.x() * cell.width() / cellWidth, pos.y() * cell.height() / cellHeight);
        size.screen_width = uint32_t(cols * cell.width());
        size.screen_height = uint32_t(rows * cell.height());
        size.cell_width = uint32_t(cell.width());
        size.cell_height = uint32_t(cell.height());
    }
    ghostty_mouse_encoder_set(mouseEncoder, GHOSTTY_MOUSE_ENCODER_OPT_SIZE, &size);
    ghostty_mouse_encoder_set(mouseEncoder, GHOSTTY_MOUSE_ENCODER_OPT_ANY_BUTTON_PRESSED, &anyPressed);
    const bool trackLastCell = true;
    ghostty_mouse_encoder_set(mouseEncoder, GHOSTTY_MOUSE_ENCODER_OPT_TRACK_LAST_CELL, &trackLastCell);

    ghostty_mouse_event_set_action(mouseEvent, action);
    if (button == GHOSTTY_MOUSE_BUTTON_UNKNOWN)
        ghostty_mouse_event_clear_button(mouseEvent);
    else
        ghostty_mouse_event_set_button(mouseEvent, button);
    ghostty_mouse_event_set_mods(mouseEvent, mapMods(mods));
    ghostty_mouse_event_set_position(mouseEvent, GhosttyMousePosition{float(pos.x()), float(pos.y())});

    char buf[64];
    size_t len = 0;
    if (ghostty_mouse_encoder_encode(mouseEncoder, mouseEvent, reinterpret_cast<uint8_t *>(buf), sizeof buf, &len) == GHOSTTY_SUCCESS && len > 0)
        emit q->input(QByteArray(buf, qsizetype(len)));
}

void TerminalItem::Private::scrollViewport(intptr_t rows)
{
    // Up through the rows a preview hides before the scrollback, and back
    // down in the opposite order.
    if (const int hidden = hiddenRows()) {
        GhosttyTerminalScrollbar bar{};
        ghostty_terminal_get(term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &bar);
        const intptr_t below = intptr_t(bar.total) - intptr_t(bar.len) - intptr_t(bar.offset);
        const intptr_t scroll = rows < 0 ? qMin<intptr_t>(0, rows + top) : qMin(rows, below);
        top = qBound(0, int(top + rows - scroll), hidden);
        panned = rows < 0 || scroll < below || top < follow;
        rows = scroll;
    }
    GhosttyTerminalScrollViewport scroll{};
    scroll.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA;
    scroll.value.delta = rows;
    ghostty_terminal_scroll_viewport(term, scroll);
    endHold();
    scheduleRepaint();
}

void TerminalItem::Private::scrollToBottom()
{
    if (std::exchange(panned, false))
        scheduleRepaint();
    bool atBottom = true;
    ghostty_terminal_get(term, GHOSTTY_TERMINAL_DATA_VIEWPORT_ACTIVE, &atBottom);
    if (atBottom)
        return;
    GhosttyTerminalScrollViewport scroll{};
    scroll.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM;
    ghostty_terminal_scroll_viewport(term, scroll);
    scheduleRepaint();
}

QRectF TerminalItem::Private::barThumb(qreal width, qreal height) const
{
    GhosttyTerminalScrollbar bar{};
    if (ghostty_terminal_get(term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &bar) != GHOSTTY_SUCCESS || bar.total <= bar.len)
        return {};
    const qreal h = qMax(24.0, height * qreal(bar.len) / qreal(bar.total));
    const qreal y = (height - h) * qreal(bar.offset) / qreal(bar.total - bar.len);
    return QRectF(width - 9, y + 2, 6, h - 4);
}

// Puts the thumb's middle under the pointer.
void TerminalItem::Private::dragBar(qreal y, qreal height)
{
    GhosttyTerminalScrollbar bar{};
    ghostty_terminal_get(term, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &bar);
    if (bar.total <= bar.len)
        return;
    const qreal h = qMax(24.0, height * qreal(bar.len) / qreal(bar.total));
    const qreal f = qBound(0.0, (y - h / 2) / qMax(1.0, height - h), 1.0);
    GhosttyTerminalScrollViewport scroll{};
    scroll.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_ROW;
    scroll.value.row = size_t(qRound64(f * qreal(bar.total - bar.len)));
    ghostty_terminal_scroll_viewport(term, scroll);
    if (preview) {
        top = qRound(f * hiddenRows());
        panned = f < 1;
    }
    endHold();
    scheduleRepaint();
}

// The cell under a point, clamped to the grid so that a drag past an edge
// still selects up to that edge.
bool TerminalItem::Private::gridRefAt(QPointF pos, GhosttyGridRef *ref) const
{
    uint16_t cols = 0;
    uint16_t rows = 0;
    ghostty_terminal_get(term, GHOSTTY_TERMINAL_DATA_COLS, &cols);
    ghostty_terminal_get(term, GHOSTTY_TERMINAL_DATA_ROWS, &rows);
    if (cols == 0 || rows == 0)
        return false;
    GhosttyPoint point{};
    point.tag = GHOSTTY_POINT_TAG_VIEWPORT;
    point.value.coordinate.x = uint16_t(qBound(0, qFloor(pos.x() / cellWidth), cols - 1));
    point.value.coordinate.y = uint32_t(qBound(0, qFloor(pos.y() / cellHeight), rows - 1));
    *ref = GhosttyGridRef{};
    return ghostty_terminal_grid_ref(term, point, ref) == GHOSTTY_SUCCESS;
}

// The terminal keeps the selection as tracked references, so it follows its
// text through new output and scrolling, and the render state marks it.
void TerminalItem::Private::applySelection(const GhosttySelection *selection)
{
    if (!selection && !hasSelection)
        return;
    ghostty_terminal_set(term, GHOSTTY_TERMINAL_OPT_SELECTION, selection);
    hasSelection = selection != nullptr;
    endHold();
    scheduleRepaint();
}

// A row the terminal carried on to the next: written to its last column.
// Where this frame's images go, read from the render state, which already
// resolved every kind of placement to cells on screen.
void TerminalItem::Private::readPlacements()
{
    placements.clear();
    if (ghostty_render_state_get(render, GHOSTTY_RENDER_STATE_DATA_IMAGE_ITERATOR, &imageIter) != GHOSTTY_SUCCESS)
        return;
    GhosttyKittyGraphics graphics = nullptr;
    ghostty_terminal_get(term, GHOSTTY_TERMINAL_DATA_KITTY_GRAPHICS, &graphics);
    QHash<uint32_t, std::pair<uint64_t, QImage>> seen;
    while (ghostty_render_state_image_iterator_next(imageIter)) {
        auto get = [this](GhosttyRenderStateImageData key, auto value) {
            ghostty_render_state_image_get(imageIter, key, &value);
            return value;
        };
        if (get(GHOSTTY_RENDER_STATE_IMAGE_DATA_PROTOCOL, GhosttyImageProtocol{}) != GHOSTTY_IMAGE_PROTOCOL_KITTY)
            continue;
        const uint32_t id = get(GHOSTTY_RENDER_STATE_IMAGE_DATA_IMAGE_ID, uint32_t(0));
        const uint64_t generation = get(GHOSTTY_RENDER_STATE_IMAGE_DATA_IMAGE_GENERATION, uint64_t(0));
        auto cached = images.value(id);
        if (cached.first != generation || cached.second.isNull()) {
            GhosttyKittyGraphicsImage image = ghostty_kitty_graphics_image(graphics, id);
            uint32_t w = 0, h = 0;
            GhosttyKittyImageFormat format{};
            GhosttyString pixels{};
            ghostty_kitty_graphics_image_get(image, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_WIDTH, &w);
            ghostty_kitty_graphics_image_get(image, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_HEIGHT, &h);
            ghostty_kitty_graphics_image_get(image, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_FORMAT, &format);
            if (!image || ghostty_kitty_graphics_image_get(image, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_PIXELS, &pixels) != GHOSTTY_SUCCESS)
                continue;  // its pixels are still on the way
            // ponytail: gray-with-alpha images aren't drawn; PNGs arrive as RGBA.
            const QImage::Format qformat = format == GHOSTTY_KITTY_IMAGE_FORMAT_RGBA ? QImage::Format_RGBA8888
                                         : format == GHOSTTY_KITTY_IMAGE_FORMAT_RGB  ? QImage::Format_RGB888
                                         : format == GHOSTTY_KITTY_IMAGE_FORMAT_GRAY ? QImage::Format_Grayscale8
                                                                                     : QImage::Format_Invalid;
            const int depth = format == GHOSTTY_KITTY_IMAGE_FORMAT_RGBA ? 4 : format == GHOSTTY_KITTY_IMAGE_FORMAT_RGB ? 3 : 1;
            if (qformat == QImage::Format_Invalid || pixels.len < size_t(w) * h * depth)
                continue;
            cached = {generation, QImage(pixels.ptr, int(w), int(h), int(w) * depth, qformat).copy()};
        }
        seen.insert(id, cached);
        const qreal left = get(GHOSTTY_RENDER_STATE_IMAGE_DATA_VIEWPORT_COL, int32_t(0)) * cellWidth +
                           get(GHOSTTY_RENDER_STATE_IMAGE_DATA_CELL_OFFSET_X, uint32_t(0));
        const qreal top = get(GHOSTTY_RENDER_STATE_IMAGE_DATA_VIEWPORT_ROW, int32_t(0)) * cellHeight +
                          get(GHOSTTY_RENDER_STATE_IMAGE_DATA_CELL_OFFSET_Y, uint32_t(0));
        placements.append({QRectF(left, top, get(GHOSTTY_RENDER_STATE_IMAGE_DATA_PIXEL_WIDTH, uint32_t(0)),
                                  get(GHOSTTY_RENDER_STATE_IMAGE_DATA_PIXEL_HEIGHT, uint32_t(0))),
                           QRectF(get(GHOSTTY_RENDER_STATE_IMAGE_DATA_SOURCE_X, uint32_t(0)),
                                  get(GHOSTTY_RENDER_STATE_IMAGE_DATA_SOURCE_Y, uint32_t(0)),
                                  get(GHOSTTY_RENDER_STATE_IMAGE_DATA_SOURCE_WIDTH, uint32_t(0)),
                                  get(GHOSTTY_RENDER_STATE_IMAGE_DATA_SOURCE_HEIGHT, uint32_t(0))),
                           id, get(GHOSTTY_RENDER_STATE_IMAGE_DATA_LAYER, GhosttyImageLayer{}) == GHOSTTY_IMAGE_LAYER_ABOVE_TEXT});
    }
    images = seen;  // an image no longer on screen is decoded again if it comes back
}

// ponytail: images below the background are drawn with those below the
// text, so a cell with its own background color covers both.
void TerminalItem::Private::drawPlacements(QPainter *p, bool aboveText)
{
    for (const Placement &placement : std::as_const(placements))
        if (placement.aboveText == aboveText)
            p->drawImage(placement.target, images.value(placement.id).second, placement.source);
}

static bool wraps(const QStringList &row)
{
    return !row.isEmpty() && !row.last().isEmpty() && row.last() != QStringLiteral(" ");
}

// The path at a cell, whole even where the terminal wrapped it onto more rows.
QString TerminalItem::Private::pathAt(int column, int row, QList<QLine> *cells) const
{
    if (row < 0 || row >= screen.size())
        return {};
    int first = row, last = row;
    while (first > 0 && wraps(screen.at(first - 1)))
        --first;
    while (last < screen.size() - 1 && wraps(screen.at(last)))
        ++last;
    QStringList joined;
    QList<int> starts; // where each row begins in joined
    for (int r = first; r <= last; ++r) {
        starts << joined.size();
        joined += screen.at(r);
    }
    const int at = starts.at(row - first) + column;
    for (const FilePaths::Hit &hit : FilePaths::find(joined)) {
        if (at < hit.start || at >= hit.end)
            continue;
        if (cells)
            for (int r = first; r <= last; ++r) {
                const int from = qMax(hit.start, starts.at(r - first));
                const int to = qMin(hit.end, starts.at(r - first) + int(screen.at(r).size()));
                if (from < to)
                    cells->append(QLine(from - starts.at(r - first), r, to - starts.at(r - first), r));
            }
        return hit.path;
    }
    return {};
}

void TerminalItem::Private::updateHover(QPointF pos)
{
    hoverPos = pos;
    QList<QLine> cells;
    const QString path = pathAt(qFloor(pos.x() / cellWidth), qFloor(pos.y() / cellHeight), &cells);
    if (path == hoverPath && cells == hoverCells)
        return;
    const bool changed = path != hoverPath;
    hoverPath = path;
    hoverCells = cells;
    if (path.isEmpty())
        q->unsetCursor();
    else
        q->setCursor(QCursor(Qt::PointingHandCursor));
    q->update();
    if (changed)
        emit q->pathHovered(path, pos);
}

bool TerminalItem::programTakesMouse() const
{
    return d->mouseTracking(Qt::NoModifier);
}

QByteArray TerminalItem::Private::selectionText() const
{
    if (!hasSelection)
        return {};
    // Plain text with soft wraps joined and trailing blanks trimmed is what
    // Ghostty itself copies. A new formatter already emits plain text.
    GhosttySelection selection{};
    if (ghostty_terminal_get(term, GHOSTTY_TERMINAL_DATA_SELECTION, &selection) != GHOSTTY_SUCCESS)
        return {};
    GhosttyFormatter formatter = nullptr;
    if (ghostty_formatter_terminal_new(nullptr, &formatter, term) != GHOSTTY_SUCCESS)
        return {};
    const bool on = true;
    ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_UNWRAP, &on);
    ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_TRIM, &on);
    ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_SELECTION, &selection);
    uint8_t *ptr = nullptr;
    size_t len = 0;
    const GhosttyResult r = ghostty_formatter_format_alloc(formatter, nullptr, &ptr, &len);
    ghostty_formatter_free(formatter);
    if (r != GHOSTTY_SUCCESS)
        return {};
    const QByteArray text(reinterpret_cast<const char *>(ptr), qsizetype(len));
    ghostty_free(nullptr, ptr, len);
    return text;
}

void TerminalItem::Private::copySelection(QClipboard::Mode mode)
{
    QClipboard *clipboard = QGuiApplication::clipboard();
    if (mode == QClipboard::Selection && !clipboard->supportsSelection())
        return;
    const QByteArray text = selectionText();
    if (!text.isEmpty())
        clipboard->setText(QString::fromUtf8(text), mode);
}

TerminalItem::TerminalItem(QQuickItem *parent)
    : QQuickPaintedItem(parent)
    , d(new Private)
{
    d->q = this;
    setFlag(ItemAcceptsInputMethod, true);
    setFlag(ItemAcceptsDrops, true);
    setAcceptedMouseButtons(Qt::LeftButton | Qt::MiddleButton | Qt::RightButton);
    // Any-event mouse tracking reports motion with no button held.
    setAcceptHoverEvents(true);
    setOpaquePainting(true);

    // Until a snapshot arrives, output still needs somewhere to go.
    ghostty_terminal_new(nullptr, &d->term, 80, 24);
    d->installCallbacks();
    ghostty_render_state_new(nullptr, &d->render);
    GhosttyRenderStateColors colors = GHOSTTY_INIT_SIZED(GhosttyRenderStateColors);
    ghostty_render_state_update(d->render, d->term);
    ghostty_render_state_get(d->render, GHOSTTY_RENDER_STATE_DATA_COLORS, &colors);
    d->builtinFg = colors.foreground;
    d->builtinBg = colors.background;
    ghostty_render_state_row_iterator_new(nullptr, &d->rowIter);
    ghostty_render_state_image_iterator_new(nullptr, &d->imageIter);
    static const bool pngDecoder = ghostty_sys_set(GHOSTTY_SYS_OPT_DECODE_PNG, reinterpret_cast<const void *>(&decodePng)) == GHOSTTY_SUCCESS;
    Q_UNUSED(pngDecoder)
    ghostty_render_state_row_cells_new(nullptr, &d->rowCells);
    ghostty_key_encoder_new(nullptr, &d->encoder);
    ghostty_key_event_new(nullptr, &d->keyEvent);
    ghostty_mouse_encoder_new(nullptr, &d->mouseEncoder);
    ghostty_mouse_event_new(nullptr, &d->mouseEvent);
    ghostty_selection_gesture_new(nullptr, &d->gesture);
    ghostty_selection_gesture_event_new(nullptr, &d->gesturePress, GHOSTTY_SELECTION_GESTURE_EVENT_TYPE_PRESS);
    ghostty_selection_gesture_event_new(nullptr, &d->gestureDrag, GHOSTTY_SELECTION_GESTURE_EVENT_TYPE_DRAG);
    ghostty_selection_gesture_event_new(nullptr, &d->gestureRelease, GHOSTTY_SELECTION_GESTURE_EVENT_TYPE_RELEASE);
    d->setupFont(d->pointSize);

    d->holdTimer.setSingleShot(true);
    d->holdTimer.setInterval(1000);
    connect(&d->holdTimer, &QTimer::timeout, this, [this] { d->endHold(); });

    d->blinkTimer.setInterval(600);
    connect(&d->blinkTimer, &QTimer::timeout, this, [this] {
        // The timer runs whenever the item has focus; it only redraws when
        // the program asked for a blinking cursor.
        if (!d->cursorBlinks && d->blinkOn)
            return;
        d->blinkOn = !d->blinkOn || !d->cursorBlinks;
        update();
    });

    // A hidden item or one without a window may never paint, so the pending
    // repaint is forgotten here; otherwise later output would never ask for
    // another frame.
    auto resetRepaint = [this] {
        d->repaintQueued = false;
        update();
    };
    connect(this, &QQuickItem::visibleChanged, this, resetRepaint);
    connect(this, &QQuickItem::windowChanged, this, resetRepaint);
}

TerminalItem::~TerminalItem()
{
    // QQuickItem's destructor leaves the window and emits windowChanged after
    // this body has run, so the handlers that use d must go first.
    disconnect(this, &QQuickItem::visibleChanged, this, nullptr);
    disconnect(this, &QQuickItem::windowChanged, this, nullptr);
    ghostty_selection_gesture_event_free(d->gestureRelease);
    ghostty_selection_gesture_event_free(d->gestureDrag);
    ghostty_selection_gesture_event_free(d->gesturePress);
    // The gesture holds tracked references into the terminal, so it goes
    // first and is told which terminal they belong to.
    ghostty_selection_gesture_free(d->gesture, d->term);
    ghostty_mouse_event_free(d->mouseEvent);
    ghostty_mouse_encoder_free(d->mouseEncoder);
    ghostty_key_event_free(d->keyEvent);
    ghostty_key_encoder_free(d->encoder);
    ghostty_render_state_row_cells_free(d->rowCells);
    ghostty_render_state_row_iterator_free(d->rowIter);
    ghostty_render_state_image_iterator_free(d->imageIter);
    ghostty_render_state_free(d->render);
    ghostty_terminal_free(d->term);
    delete d;
}

QSize TerminalItem::cellSize() const
{
    return QSize(d->cellWidth, d->cellHeight);
}

// The properties report the grid that fits the item, which is what
// gridSizeChanged announces, not the size the server last gave resizeGrid.
int TerminalItem::cols() const
{
    return d->fitCols;
}

int TerminalItem::rows() const
{
    return d->fitRows;
}

QColor TerminalItem::selectionColor() const
{
    return d->selectionColor;
}

void TerminalItem::setSelectionColor(const QColor &color)
{
    if (d->selectionColor == color)
        return;
    d->selectionColor = color;
    emit selectionColorChanged();
    update();
}

bool TerminalItem::restoreSnapshot(const QByteArray &snapshot)
{
    const auto *bytes = reinterpret_cast<const uint8_t *>(snapshot.constData());
    GhosttySnapshotDecoder decoder = nullptr;
    if (ghostty_snapshot_decoder_new_buf(nullptr, &decoder, bytes, size_t(snapshot.size())) != GHOSTTY_SUCCESS)
        return false;

    // READY gives a terminal that can already be drawn; the loop then adds
    // the older scrollback until FINISH, which next() reports as NO_VALUE.
    GhosttyTerminal restored = nullptr;
    GhosttyResult r = ghostty_snapshot_decoder_ready(decoder, &restored);
    if (r == GHOSTTY_SUCCESS) {
        while ((r = ghostty_snapshot_decoder_next(decoder)) == GHOSTTY_SUCCESS) {
        }
    }
    size_t end = 0;
    const bool ok = r == GHOSTTY_NO_VALUE
        && ghostty_snapshot_decoder_get(decoder, GHOSTTY_SNAPSHOT_DECODER_DATA_SOURCE_OFFSET, &end)
            == GHOSTTY_SUCCESS;
    ghostty_snapshot_decoder_free(decoder);
    if (!ok) {
        // A half-restored terminal would show a screen with history missing,
        // so the old one stays until a whole snapshot arrives.
        ghostty_terminal_free(restored);
        return false;
    }

    // Selection and hold state belong to the old terminal and go with it.
    ghostty_selection_gesture_reset(d->gesture, d->term);
    d->hasSelection = false;
    d->held = false;
    d->holdTimer.stop();
    d->pressReported = false;

    // The render state is built for one terminal and keeps per-row data from
    // it, so it is replaced along with the terminal.
    GhosttyRenderState render = nullptr;
    ghostty_render_state_new(nullptr, &render);
    ghostty_render_state_free(d->render);
    d->render = render;
    ghostty_terminal_free(d->term);
    d->term = restored;
    d->installCallbacks();
    d->fitPreview();

    // The caller can't know where the snapshot ends without decoding it, so
    // any live bytes that came in the same buffer are applied here.
    if (end < size_t(snapshot.size()))
        ghostty_terminal_vt_write(d->term, bytes + end, size_t(snapshot.size()) - end);
    d->scheduleRepaint();
    return true;
}

void TerminalItem::feed(const QByteArray &vt)
{
    // A selection stays while output goes elsewhere, but once its own text
    // changes it no longer shows what the user picked.
    const QByteArray selected = d->selectionText();
    ghostty_terminal_vt_write(d->term, reinterpret_cast<const uint8_t *>(vt.constData()), size_t(vt.size()));
    if (d->hasSelection && d->selectionText() != selected)
        d->applySelection(nullptr);
    d->resetBlink();
    d->scheduleRepaint();
}

void TerminalItem::resizeGrid(int cols, int rows)
{
    if (cols < 1 || rows < 1 || cols > UINT16_MAX || rows > UINT16_MAX)
        return;
    ghostty_terminal_resize(d->term, uint16_t(cols), uint16_t(rows), uint32_t(d->cellWidth),
                            uint32_t(d->cellHeight));
    d->fitPreview();
    d->scheduleRepaint();
}

void TerminalItem::setTheme(const QJsonObject &theme)
{
    // "scheme" is left alone: it only answers the program's color scheme
    // query, and the server's terminal answers that.
    auto parse = [&theme](QLatin1StringView key, GhosttyColorRgb *rgb) {
        const QByteArray text = theme.value(key).toString().toUtf8();
        return !text.isEmpty() && ghostty_color_parse(text.constData(), size_t(text.size()), rgb) == GHOSTTY_SUCCESS;
    };
    // The render state only takes the default foreground and background
    // while both are set, and keeps the old ones once they are cleared, so a
    // missing color is set to the built-in one rather than cleared.
    GhosttyColorRgb fg = d->builtinFg;
    GhosttyColorRgb bg = d->builtinBg;
    parse(QLatin1StringView("foreground"), &fg);
    parse(QLatin1StringView("background"), &bg);
    ghostty_terminal_set(d->term, GHOSTTY_TERMINAL_OPT_COLOR_FOREGROUND, &fg);
    ghostty_terminal_set(d->term, GHOSTTY_TERMINAL_OPT_COLOR_BACKGROUND, &bg);
    // Without a cursor color the cursor takes the foreground; clearing it
    // works as documented.
    GhosttyColorRgb cursor;
    const bool hasCursor = parse(QLatin1StringView("cursor"), &cursor);
    ghostty_terminal_set(d->term, GHOSTTY_TERMINAL_OPT_COLOR_CURSOR, hasCursor ? &cursor : nullptr);

    // The palette entries are changes to the built-in palette, so they are
    // applied to a fresh copy of it each time.
    GhosttyColorRgb palette[256];
    ghostty_color_palette_default(palette);
    bool changed = false;
    const QJsonArray entries = theme.value(QLatin1StringView("palette")).toArray();
    for (const QJsonValue &entry : entries) {
        const QByteArray text = entry.toString().toUtf8();
        uint8_t index = 0;
        GhosttyColorRgb rgb;
        if (ghostty_color_parse_palette_entry(text.constData(), size_t(text.size()), &index, &rgb) == GHOSTTY_SUCCESS) {
            palette[index] = rgb;
            changed = true;
        }
    }
    ghostty_terminal_set(d->term, GHOSTTY_TERMINAL_OPT_COLOR_PALETTE, changed ? palette : nullptr);
    d->scheduleRepaint();
}

// Qt Quick calls this during the sync phase, with the GUI thread blocked, so
// reading the terminal here does not race with feed().
void TerminalItem::paint(QPainter *painter)
{
    d->repaintQueued = false;
    // During a hold the render state already has the frame to show.
    if (!d->held && ghostty_render_state_update(d->render, d->term) != GHOSTTY_SUCCESS)
        return;

    GhosttyRenderStateColors colors = GHOSTTY_INIT_SIZED(GhosttyRenderStateColors);
    ghostty_render_state_get(d->render, GHOSTTY_RENDER_STATE_DATA_COLORS, &colors);
    GhosttyRenderStateCursor cursor = GHOSTTY_INIT_SIZED(GhosttyRenderStateCursor);
    ghostty_render_state_get(d->render, GHOSTTY_RENDER_STATE_DATA_CURSOR, &cursor);
    d->cursorBlinks = cursor.blinking;

    const QColor defaultFg = toColor(colors.foreground);
    const QColor defaultBg = toColor(colors.background);
    painter->fillRect(QRectF(0, 0, width(), height()), defaultBg);
    if (d->preview) {
        // A few rows below the cursor show too: agents keep their status
        // lines under the prompt.
        uint16_t rows = 0;
        ghostty_terminal_get(d->term, GHOSTTY_TERMINAL_DATA_ROWS, &rows);
        const int hidden = d->hiddenRows();
        const int last = cursor.viewport_has_value ? cursor.viewport_y + 6 : rows;
        d->follow = qBound(0, last - (rows - hidden), hidden);
        d->top = d->panned ? qMin(d->top, hidden) : d->follow;
        painter->translate(0, -d->top * d->cellHeight);
    } else {
        d->top = 0;
    }

    d->readPlacements();
    d->drawPlacements(painter, false);

    const bool showCursor = cursor.visible && cursor.viewport_has_value;
    const int cursorX = showCursor ? cursor.viewport_x - (cursor.wide_tail ? 1 : 0) : -1;
    Private::Cell cursorCell;
    cursorCell.x = cursorX;
    cursorCell.bg = defaultBg;

    // The whole texture is redrawn every frame, so every row is read and the
    // per-row dirty flags are only cleared, not used.
    ghostty_render_state_get(d->render, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &d->rowIter);
    d->screen.clear();
    int y = 0;
    while (ghostty_render_state_row_iterator_next(d->rowIter)) {
        ghostty_render_state_row_get(d->rowIter, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS, &d->rowCells);
        GhosttyRenderStateRowSelection selection = GHOSTTY_INIT_SIZED(GhosttyRenderStateRowSelection);
        const bool selected = ghostty_render_state_row_get(d->rowIter, GHOSTTY_RENDER_STATE_ROW_DATA_SELECTION,
                                                           &selection) == GHOSTTY_SUCCESS;
        d->line.clear();
        int x = 0;
        while (ghostty_render_state_row_cells_next(d->rowCells))
            d->readCell(x++, colors, selected ? selection.start_x : 1, selected ? selection.end_x : 0);
        d->drawLine(painter, y);
        QStringList text(qsizetype(d->line.size()));
        for (const Private::Cell &c : d->line)
            if (c.x >= 0 && c.x < text.size())
                text[c.x] = c.text;
        d->screen << text;
        if (showCursor && y == cursor.viewport_y) {
            for (const Private::Cell &c : d->line) {
                if (c.x == cursorX) {
                    cursorCell = c;
                    break;
                }
            }
        }
        ++y;
    }
    ghostty_render_state_clean(d->render);
    d->drawPlacements(painter, true);

    const int cw = d->cellWidth;
    const int ch = d->cellHeight;
    // The file path under the pointer, underlined, in the frame just drawn.
    if (!d->hoverPath.isEmpty()) {
        QList<QLine> cells;
        if (d->pathAt(qFloor(d->hoverPos.x() / cw), qFloor(d->hoverPos.y() / ch), &cells) == d->hoverPath)
            for (const QLine &l : cells)
                painter->fillRect(QRectF(l.x1() * cw, l.y1() * ch + d->baseline + d->underlineOffset,
                                         (l.x2() - l.x1()) * cw, d->lineWidth), defaultFg);
    }
    const qreal top = cursor.viewport_y * ch;

    bool atBottom = true;
    ghostty_terminal_get(d->term, GHOSTTY_TERMINAL_DATA_VIEWPORT_ACTIVE, &atBottom);
    if (!atBottom || d->barHover || d->barDrag) {
        const QRectF thumb = d->barThumb(width(), height()).translated(0, d->top * ch);
        if (!thumb.isEmpty()) {
            QColor c = defaultFg;
            c.setAlphaF(d->barDrag || d->barHover ? 0.55 : 0.3);
            painter->setRenderHint(QPainter::Antialiasing);
            painter->setPen(Qt::NoPen);
            painter->setBrush(c);
            painter->drawRoundedRect(thumb, 3, 3);
            painter->setRenderHint(QPainter::Antialiasing, false);
        }
    }

    if (!d->preedit.isEmpty() && cursor.viewport_has_value) {
        // Text the input method is still composing is drawn at the cursor,
        // underlined, until it is committed and sent to the program.
        painter->setFont(d->fonts[0]);
        const qreal w = QFontMetricsF(d->fonts[0]).horizontalAdvance(d->preedit);
        const qreal left = cursor.viewport_x * cw;
        painter->fillRect(QRectF(left, top, w, ch), defaultBg);
        painter->setPen(defaultFg);
        painter->drawText(QPointF(left, top + d->baseline), d->preedit);
        painter->fillRect(QRectF(left, top + d->baseline + d->underlineOffset, w, d->lineWidth), defaultFg);
        return;
    }
    const bool focused = hasActiveFocus();
    if (!showCursor || (focused && d->cursorBlinks && !d->blinkOn))
        return;

    const QColor cursorColor = colors.cursor_has_value ? toColor(colors.cursor) : defaultFg;
    const QRectF cell(cursorX * cw, top, cursorCell.width * cw, ch);
    auto style = cursor.visual_style;
    if (!focused)
        style = GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW;
    const qreal thick = d->cursorThickness > 0 ? d->cursorThickness : qMax<qreal>(2, d->lineWidth * 2);
    const qreal radius = d->roundCursor ? qMin<qreal>(cell.width(), ch) / 4 : 0;
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, radius > 0);
    auto fill = [&](const QRectF &r) {
        if (radius <= 0)
            return painter->fillRect(r, cursorColor);
        const qreal rr = qMin(radius, qMin(r.width(), r.height()) / 2);
        painter->setPen(Qt::NoPen);
        painter->setBrush(cursorColor);
        painter->drawRoundedRect(r, rr, rr);
    };
    switch (style) {
    case GHOSTTY_CURSOR_STYLE_BAR:
        fill(QRectF(cell.left(), top, thick, ch));
        break;
    case GHOSTTY_CURSOR_STYLE_UNDERLINE:
        fill(QRectF(cell.left(), cell.bottom() - thick, cell.width(), thick));
        break;
    case GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW:
        painter->setPen(QPen(cursorColor, 1));
        painter->setBrush(Qt::NoBrush);
        painter->drawRoundedRect(cell.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
        break;
    default:
        // A filled block hides the character, so it is drawn again on top in
        // the cell's background color, the way terminals invert it.
        fill(cell);
        if (!cursorCell.text.isEmpty() && !cursorCell.invisible) {
            painter->setFont(d->fonts[cursorCell.font]);
            painter->setPen(cursorCell.bg);
            painter->drawText(QPointF(cell.left(), top + d->baseline), cursorCell.text);
        }
        break;
    }
    painter->restore();
}

void TerminalItem::setLook(int cursorThickness, bool roundCursor, bool boldIsBright)
{
    d->cursorThickness = cursorThickness;
    d->roundCursor = roundCursor;
    d->boldIsBright = boldIsBright;
    update();
}

void TerminalItem::keyPressEvent(QKeyEvent *event)
{
    const auto mods = event->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier);
    const int key = event->key();
    // Shift+Insert pastes the clipboard too, as Ghostty does: voxtype types
    // dictation by putting it on the clipboard and pressing Shift+Insert.
    if ((key == Qt::Key_V && mods == (Qt::ControlModifier | Qt::ShiftModifier)) ||
        (key == Qt::Key_Insert && mods == Qt::ShiftModifier)) {
        d->paste(QClipboard::Clipboard);
        event->accept();
        return;
    }
    // Ctrl+V is the program's key, except with only an image to paste: that's
    // how Claude Code and the like take a screenshot.
    if (key == Qt::Key_V && mods == Qt::ControlModifier && QGuiApplication::clipboard()->text().isEmpty()
        && d->pasteImage(QClipboard::Clipboard)) {
        event->accept();
        return;
    }
    // Copy is taken even with nothing selected, so the program never sees a
    // shortcut the user meant for the terminal.
    // Ctrl+Insert copies too, the old CUA key the user's Ghostty also binds.
    if ((key == Qt::Key_C && mods == (Qt::ControlModifier | Qt::ShiftModifier)) ||
        (key == Qt::Key_Insert && mods == Qt::ControlModifier)) {
        d->copySelection(QClipboard::Clipboard);
        event->accept();
        return;
    }
    if ((key == Qt::Key_PageUp || key == Qt::Key_PageDown) && mods == Qt::ShiftModifier) {
        uint16_t rows = 0;
        ghostty_terminal_get(d->term, GHOSTTY_TERMINAL_DATA_ROWS, &rows);
        d->scrollViewport(key == Qt::Key_PageUp ? -intptr_t(rows) : intptr_t(rows));
        event->accept();
        return;
    }
    d->sendKey(event, event->isAutoRepeat() ? GHOSTTY_KEY_ACTION_REPEAT : GHOSTTY_KEY_ACTION_PRESS);
    // Every key belongs to the program, including ones that encode to
    // nothing, so none of them travel on to parent items.
    event->accept();
}

void TerminalItem::keyReleaseEvent(QKeyEvent *event)
{
    // Auto-repeat arrives as release and press pairs; only the press half
    // means anything, and the encoder reports it as a repeat.
    if (!event->isAutoRepeat())
        d->sendKey(event, GHOSTTY_KEY_ACTION_RELEASE);
    event->accept();
}

void TerminalItem::inputMethodEvent(QInputMethodEvent *event)
{
    // Committed text goes to the program as typed, the way a terminal sends
    // any other text.
    if (!event->commitString().isEmpty())
        d->sendUserInput(event->commitString().toUtf8());
    if (d->preedit != event->preeditString()) {
        d->preedit = event->preeditString();
        update();
    }
    event->accept();
}

QVariant TerminalItem::inputMethodQuery(Qt::InputMethodQuery query) const
{
    switch (query) {
    case Qt::ImEnabled:
        return true;
    case Qt::ImCursorRectangle: {
        uint16_t x = 0;
        uint16_t y = 0;
        ghostty_terminal_get(d->term, GHOSTTY_TERMINAL_DATA_CURSOR_X, &x);
        ghostty_terminal_get(d->term, GHOSTTY_TERMINAL_DATA_CURSOR_Y, &y);
        return QRectF(x * d->cellWidth, (y - d->top) * d->cellHeight, d->cellWidth, d->cellHeight);
    }
    case Qt::ImFont:
        return d->fonts[0];
    case Qt::ImHints:
        return int(Qt::ImhNoAutoUppercase | Qt::ImhNoPredictiveText);
    case Qt::ImSurroundingText:
        return QString();
    case Qt::ImCursorPosition:
    case Qt::ImAnchorPosition:
        return 0;
    default:
        return QQuickPaintedItem::inputMethodQuery(query);
    }
}

void TerminalItem::geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry)
{
    QQuickPaintedItem::geometryChange(newGeometry, oldGeometry);
    d->fitPreview();
    d->refit(this);
}

void TerminalItem::Private::fitPreview()
{
    if (!preview || q->width() <= 0)
        return;
    uint16_t cols = 0;
    uint16_t rows = 0;
    ghostty_terminal_get(term, GHOSTTY_TERMINAL_DATA_COLS, &cols);
    ghostty_terminal_get(term, GHOSTTY_TERMINAL_DATA_ROWS, &rows);
    // Below 7 points text is a texture, so a wider terminal loses its right
    // end instead, where programs rarely write.
    const QSize before(cellWidth, cellHeight);
    for (qreal points = pointSize; ; points -= 0.5) {
        setupFont(points);
        if (cols * cellWidth <= q->width() || points <= 7)
            break;
    }
    // Images are placed by the cell's size.
    if (cols > 0 && rows > 0 && QSize(cellWidth, cellHeight) != before)
        ghostty_terminal_resize(term, cols, rows, uint32_t(cellWidth), uint32_t(cellHeight));
    scheduleRepaint();
}

int TerminalItem::Private::hiddenRows() const
{
    if (!preview)
        return 0;
    uint16_t rows = 0;
    ghostty_terminal_get(term, GHOSTTY_TERMINAL_DATA_ROWS, &rows);
    return qMax(0, rows - qMax(1, qFloor(q->height() / cellHeight)));
}

void TerminalItem::setPtyCell(QSize cell)
{
    d->ptyCell = cell;
}

bool TerminalItem::preview() const
{
    return d->preview;
}

void TerminalItem::setPreview(bool on)
{
    if (on == d->preview)
        return;
    d->preview = on;
    d->setupFont(d->pointSize);
    d->fitPreview();
    update();
    emit previewChanged();
}

void TerminalItem::Private::refit(TerminalItem *q)
{
    const int cols = qFloor(q->width() / cellWidth);
    const int rows = qFloor(q->height() / cellHeight);
    if (cols < 1 || rows < 1 || (cols == fitCols && rows == fitRows))
        return;
    fitCols = cols;
    fitRows = rows;
    emit q->gridSizeChanged(cols, rows);
}

qreal TerminalItem::fontSize() const
{
    return d->pointSize;
}

void TerminalItem::setFontSize(qreal points)
{
    points = qBound<qreal>(6, points, 36);
    if (qFuzzyCompare(points, d->pointSize))
        return;
    d->pointSize = points;
    d->setupFont(points);
    d->fitPreview();
    // New cells change how many fit; the server's resize message then
    // brings the local terminal to the same size. The server wants the new
    // cell size even if the same number fit.
    d->fitCols = 0;
    d->refit(this);
    update();
    emit fontSizeChanged();
}

void TerminalItem::focusInEvent(QFocusEvent *event)
{
    QQuickPaintedItem::focusInEvent(event);
    d->reportFocus(GHOSTTY_FOCUS_GAINED);
    d->blinkOn = true;
    d->blinkTimer.start();
    update();
}

void TerminalItem::focusOutEvent(QFocusEvent *event)
{
    QQuickPaintedItem::focusOutEvent(event);
    d->reportFocus(GHOSTTY_FOCUS_LOST);
    d->blinkTimer.stop();
    d->blinkOn = true;
    update();
}

void TerminalItem::mousePressEvent(QMouseEvent *event)
{
    m_mouseHeld = true;
    forceActiveFocus(Qt::MouseFocusReason);
    event->accept();
    const QPointF at = event->position();
    const QPointF pos = d->onGrid(at);
    // A right click always opens orex's menu, even over a program that takes
    // the mouse: Claude Code turns mouse reporting on but has no use for it.
    if (event->button() == Qt::RightButton && !d->pressReported) {
        emit contextMenuRequested(at);
        return;
    }
    if (event->button() == Qt::LeftButton && !d->pressReported && at.x() >= width() - Private::kBarZone &&
        !d->barThumb(width(), height()).isEmpty()) {
        d->barDrag = true;
        d->dragBar(at.y(), height());
        return;
    }
    if (event->button() == Qt::LeftButton && m_dragSource) {
        m_dragItems.clear();
        m_dragUrls.clear();
        m_pressPos = pos;
        emit dragRequested(QPoint(qFloor(pos.x() / d->cellWidth), qFloor(pos.y() / d->cellHeight)));
    }
    if (d->pressReported || d->mouseTracking(event->modifiers())) {
        d->pressReported = true;
        d->sendMouse(GHOSTTY_MOUSE_ACTION_PRESS, mapButton(event->button()), event->modifiers(), pos, true);
        return;
    }
    if (event->button() == Qt::MiddleButton) {
        d->paste(QClipboard::Selection);
        return;
    }
    if (event->button() != Qt::LeftButton)
        return;

    GhosttyGridRef ref;
    if (!d->gridRefAt(pos, &ref))
        return;
    // The gesture counts clicks from the time and distance between presses,
    // which gives word selection on a double click and line on a triple.
    const GhosttySurfacePosition surface{pos.x(), pos.y()};
    const uint64_t timeNs = uint64_t(event->timestamp()) * 1000000u;
    const uint64_t intervalNs = uint64_t(QGuiApplication::styleHints()->mouseDoubleClickInterval()) * 1000000u;
    const double distance = QGuiApplication::styleHints()->mouseDoubleClickDistance();
    ghostty_selection_gesture_event_set(d->gesturePress, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_REF, &ref);
    ghostty_selection_gesture_event_set(d->gesturePress, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_POSITION, &surface);
    ghostty_selection_gesture_event_set(d->gesturePress, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_TIME_NS, &timeNs);
    ghostty_selection_gesture_event_set(d->gesturePress, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_REPEAT_INTERVAL_NS,
                                        &intervalNs);
    ghostty_selection_gesture_event_set(d->gesturePress, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_REPEAT_DISTANCE,
                                        &distance);
    GhosttySelection selection{};
    if (ghostty_selection_gesture_event(d->gesture, d->term, d->gesturePress, &selection) == GHOSTTY_SUCCESS)
        d->applySelection(&selection);
    else
        d->applySelection(nullptr);
}

void TerminalItem::mouseMoveEvent(QMouseEvent *event)
{
    event->accept();
    const QPointF pos = d->onGrid(event->position());
    if (d->barDrag) {
        d->dragBar(event->position().y(), height());
        return;
    }
    if ((event->buttons() & Qt::LeftButton) && !m_dragItems.isEmpty() &&
        (pos - m_pressPos).manhattanLength() >= QGuiApplication::styleHints()->startDragDistance()) {
        startDrag(pos);
        return;
    }
    if (d->pressReported) {
        GhosttyMouseButton button = GHOSTTY_MOUSE_BUTTON_UNKNOWN;
        for (Qt::MouseButton b : {Qt::LeftButton, Qt::MiddleButton, Qt::RightButton}) {
            if (event->buttons() & b) {
                button = mapButton(b);
                break;
            }
        }
        d->sendMouse(GHOSTTY_MOUSE_ACTION_MOTION, button, event->modifiers(), pos, true);
        return;
    }
    if (!(event->buttons() & Qt::LeftButton))
        return;

    GhosttyGridRef ref;
    if (!d->gridRefAt(pos, &ref))
        return;
    uint16_t cols = 0;
    ghostty_terminal_get(d->term, GHOSTTY_TERMINAL_DATA_COLS, &cols);
    GhosttySelectionGestureGeometry geometry{cols, uint32_t(d->cellWidth), 0,
                                             uint32_t(qMax(1.0, height() + d->hiddenRows() * d->cellHeight))};
    const GhosttySurfacePosition surface{pos.x(), pos.y()};
    ghostty_selection_gesture_event_set(d->gestureDrag, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_REF, &ref);
    ghostty_selection_gesture_event_set(d->gestureDrag, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_POSITION, &surface);
    ghostty_selection_gesture_event_set(d->gestureDrag, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_GEOMETRY, &geometry);
    // Alt picks a block of columns, as Option does in Rex and Ctrl+Alt does
    // in Ghostty and Kitty on Linux.
    const bool rectangle = event->modifiers() & Qt::AltModifier;
    ghostty_selection_gesture_event_set(d->gestureDrag, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_RECTANGLE, &rectangle);
    GhosttySelection selection{};
    if (ghostty_selection_gesture_event(d->gesture, d->term, d->gestureDrag, &selection) == GHOSTTY_SUCCESS)
        d->applySelection(&selection);
}

void TerminalItem::offerDrag(const QByteArray &items, const QList<QUrl> &urls)
{
    m_dragItems = items;
    m_dragUrls = urls;
}

void TerminalItem::startDrag(QPointF pos)
{
    auto *mime = new QMimeData;
    mime->setData(kItemsMime, std::exchange(m_dragItems, {}));
    if (!m_dragUrls.isEmpty())
        mime->setUrls(std::exchange(m_dragUrls, {}));
    auto *drag = new QDrag(this);
    drag->setMimeData(mime);
    drag->exec(Qt::CopyAction);
    m_mouseHeld = false;
    // The button came up wherever the drag ended, so finish the press here:
    // for the program that had it, or for the selection it began.
    if (d->pressReported) {
        d->sendMouse(GHOSTTY_MOUSE_ACTION_RELEASE, GHOSTTY_MOUSE_BUTTON_LEFT, {}, pos, false);
        d->pressReported = false;
    } else {
        ghostty_selection_gesture_event_set(d->gestureRelease, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_REF, nullptr);
        ghostty_selection_gesture_event(d->gesture, d->term, d->gestureRelease, nullptr);
        d->applySelection(nullptr);
    }
}

// The button's release goes elsewhere, such as to a drag and drop.
void TerminalItem::mouseUngrabEvent()
{
    m_mouseHeld = false;
    QQuickPaintedItem::mouseUngrabEvent();
}

void TerminalItem::mouseReleaseEvent(QMouseEvent *event)
{
    event->accept();
    m_mouseHeld = event->buttons() != Qt::NoButton;
    m_dragItems.clear();
    m_dragUrls.clear();
    if (d->barDrag) {
        d->barDrag = false;
        update();
        return;
    }
    const QPointF pos = d->onGrid(event->position());
    if (d->pressReported) {
        const bool stillPressed = event->buttons() != Qt::NoButton;
        d->sendMouse(GHOSTTY_MOUSE_ACTION_RELEASE, mapButton(event->button()), event->modifiers(), pos, stillPressed);
        d->pressReported = stillPressed;
        return;
    }
    if (event->button() != Qt::LeftButton)
        return;
    GhosttyGridRef ref;
    const bool onCell = d->gridRefAt(pos, &ref);
    ghostty_selection_gesture_event_set(d->gestureRelease, GHOSTTY_SELECTION_GESTURE_EVENT_OPT_REF,
                                        onCell ? &ref : nullptr);
    ghostty_selection_gesture_event(d->gesture, d->term, d->gestureRelease, nullptr);
    // A finished selection goes to the clipboard as well as the primary
    // selection, like Ghostty with copy-on-select = clipboard: paste it with
    // Ctrl+V elsewhere, or with the middle button.
    d->copySelection(QClipboard::Selection);
    if (m_copyOnSelect)
        d->copySelection(QClipboard::Clipboard);

    // A click on a file path an agent printed opens that file. It's read from
    // the screen as drawn, so it works while scrolled back too.
    if (onCell && !d->hasSelection) {
        const QString path = d->pathAt(qFloor(pos.x() / d->cellWidth), qFloor(pos.y() / d->cellHeight), nullptr);
        if (!path.isEmpty()) {
            emit pathClicked(path, event->modifiers() & Qt::ControlModifier);
            return;
        }
    }

    // A plain click goes to the server, which opens nothing itself but
    // reports a link under it. The server only knows the live screen, so a
    // click while scrolled back would land on another line.
    bool atBottom = true;
    ghostty_terminal_get(d->term, GHOSTTY_TERMINAL_DATA_VIEWPORT_ACTIVE, &atBottom);
    if (onCell && !d->hasSelection && atBottom) {
        const Qt::KeyboardModifiers m = event->modifiers();
        QStringList mods;
        if (m & Qt::ShiftModifier) mods << QStringLiteral("shift");
        if (m & Qt::ControlModifier) mods << QStringLiteral("ctrl");
        if (m & Qt::AltModifier) mods << QStringLiteral("alt");
        if (m & Qt::MetaModifier) mods << QStringLiteral("super");
        emit clicked(qFloor(pos.x() / d->cellWidth), qFloor(pos.y() / d->cellHeight), mods.join('+'));
    }
}

void TerminalItem::dragEnterEvent(QDragEnterEvent *event)
{
    if (event->mimeData()->hasFormat(kItemsMime))
        return event->acceptProposedAction();
    const QList<QUrl> urls = event->mimeData()->urls();
    if (std::any_of(urls.cbegin(), urls.cend(), [](const QUrl &u) { return u.isLocalFile(); }))
        event->acceptProposedAction();
}

void TerminalItem::dropEvent(QDropEvent *event)
{
    const QPointF pos = d->onGrid(event->position());
    const QPoint cell(qFloor(pos.x() / d->cellWidth), qFloor(pos.y() / d->cellHeight));
    // From another pane of orex: Rex items, which can come from any machine,
    // rather than the local files the drag also offers to other apps.
    if (event->mimeData()->hasFormat(kItemsMime)) {
        event->acceptProposedAction();
        forceActiveFocus(Qt::OtherFocusReason);
        return emit itemsDropped(event->mimeData()->data(kItemsMime), cell);
    }
    QStringList paths;
    for (const QUrl &url : event->mimeData()->urls())
        if (url.isLocalFile())
            paths << url.toLocalFile();
    if (paths.isEmpty())
        return;
    event->acceptProposedAction();
    forceActiveFocus(Qt::OtherFocusReason);
    emit filesDropped(paths, cell);
}

// Qt sends this after the second press of a double click, which the gesture
// has already seen as a press, so there is nothing left to do.
void TerminalItem::mouseDoubleClickEvent(QMouseEvent *event)
{
    event->accept();
}

void TerminalItem::hoverLeaveEvent(QHoverEvent *event)
{
    if (std::exchange(d->barHover, false))
        update();
    if (!d->hoverPath.isEmpty()) {
        d->hoverPath.clear();
        d->hoverCells.clear();
        unsetCursor();
        update();
        emit pathHovered(QString(), event->position());
    }
    QQuickPaintedItem::hoverLeaveEvent(event);
}

void TerminalItem::hoverMoveEvent(QHoverEvent *event)
{
    const QPointF pos = d->onGrid(event->position());
    d->updateHover(pos);
    const bool barHover = event->position().x() >= width() - Private::kBarZone;
    if (barHover != d->barHover) {
        d->barHover = barHover;
        update();
    }
    // Only any-event tracking reports motion without a button; the encoder
    // drops it for the other modes.
    if (!d->pressReported && d->mouseTracking(event->modifiers()))
        d->sendMouse(GHOSTTY_MOUSE_ACTION_MOTION, GHOSTTY_MOUSE_BUTTON_UNKNOWN, event->modifiers(), pos, false);
    event->accept();
}

void TerminalItem::wheelEvent(QWheelEvent *event)
{
    event->accept();
    // Touchpads send many small deltas, so they are added up into notches of
    // 120, the size of one wheel click.
    d->wheelAngle += event->angleDelta().y();
    const int notches = d->wheelAngle / 120;
    d->wheelAngle -= notches * 120;
    if (notches == 0)
        return;

    if (d->mouseTracking(event->modifiers())) {
        // The wheel is reported as presses of buttons 4 (up) and 5 (down).
        const GhosttyMouseButton button = notches > 0 ? GHOSTTY_MOUSE_BUTTON_FOUR : GHOSTTY_MOUSE_BUTTON_FIVE;
        for (int i = 0; i < qAbs(notches); ++i)
            d->sendMouse(GHOSTTY_MOUSE_ACTION_PRESS, button, event->modifiers(), d->onGrid(event->position()), false);
        return;
    }

    // Full-screen programs have no scrollback to show, so the wheel moves
    // their cursor instead, three lines a notch, as Ghostty does under
    // alternate scroll mode.
    GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
    ghostty_terminal_get(d->term, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen);
    if (screen == GHOSTTY_TERMINAL_SCREEN_ALTERNATE && modeEnabled(d->term, GHOSTTY_MODE_MOUSE_ALTERNATE_SCROLL)) {
        const QByteArray arrow = d->encodeKey(GHOSTTY_KEY_ACTION_PRESS,
                                              notches > 0 ? GHOSTTY_KEY_ARROW_UP : GHOSTTY_KEY_ARROW_DOWN, 0, {}, 0);
        emit input(arrow.repeated(3 * qAbs(notches)));
        return;
    }
    d->scrollViewport(-3 * intptr_t(notches));
}

void TerminalItem::hoverEnterEvent(QHoverEvent *event)
{
    emit pointerEntered();
    QQuickPaintedItem::hoverEnterEvent(event);
}

bool TerminalItem::hasSelection() const
{
    return d->hasSelection;
}

void TerminalItem::copySelection()
{
    d->copySelection(QClipboard::Clipboard);
    d->copySelection(QClipboard::Selection);
}

void TerminalItem::paste()
{
    d->paste(QClipboard::Clipboard);
}
