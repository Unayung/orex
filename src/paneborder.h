#pragma once

// The frame around one pane. It is a sibling of the pane's terminal rather
// than part of it, so the terminal's grid and mouse mapping stay unaware of
// it. It is the pane's rounded card, drawn under the terminal. It also carries the pane's program status: a wider, colored line.

#include <QPainter>
#include <QQuickPaintedItem>

class PaneBorder : public QQuickPaintedItem {
    Q_OBJECT

public:
    explicit PaneBorder(QQuickItem *parent = nullptr) : QQuickPaintedItem(parent) {}

    void setStyle(const QColor &color, qreal width) {
        if (color != m_color || width != m_width) {
            m_color = color;
            m_width = width;
            update();
        }
    }

    // The card under the pane's text, the color of the terminal's own
    // background, so the gaps between panes read as the window behind them.
    void setFill(const QColor &fill) {
        if (fill != m_fill) {
            m_fill = fill;
            update();
        }
    }

    void paint(QPainter *painter) override {
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(QPen(m_color, m_width));
        painter->setBrush(m_fill);
        const qreal half = m_width / 2;
        painter->drawRoundedRect(QRectF(half, half, width() - m_width, height() - m_width), kRadius, kRadius);
    }

    static constexpr qreal kRadius = 10;

private:
    QColor m_color;
    QColor m_fill = Qt::transparent;
    qreal m_width = 1;
};
