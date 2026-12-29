// collectBlocks must stop on an empty layout: floating the only pane of a tab
// leaves the tiled layer's layout null, and orex used to recurse until the
// stack overflowed.
// Also the tree the overview's cards are arranged in.

#include <QJsonDocument>
#include <QJsonObject>
#include <QRectF>
#include <cassert>
#include <cstdio>
#include <functional>

void collectBlocks(const QJsonObject &node, QList<QPair<QString, QRectF>> &out);

QJsonObject gridOf(const QStringList &ids, const QSizeF &area);
QJsonObject mapLeaves(const QJsonObject &node, const std::function<QJsonObject(const QString &)> &f);
QJsonObject withMoved(const QJsonObject &layout, const QString &id, const QString &target, const QString &zone);
QJsonObject withRatio(const QJsonObject &node, const QString &before, const QString &after, qreal ratio);
QJsonObject withRects(QJsonObject node, const QRectF &r);

// "a 0,0 50x100; b 50,0 50x100": each card's place, in percent.
static QString places(const QJsonObject &layout) {
    QList<QPair<QString, QRectF>> cards;
    collectBlocks(withRects(layout, QRectF(0, 0, 100, 100)), cards);
    QStringList out;
    for (const auto &[id, r] : cards)
        out << QStringLiteral("%1 %2,%3 %4x%5").arg(id).arg(qRound(r.x())).arg(qRound(r.y())).arg(qRound(r.width())).arg(qRound(r.height()));
    return out.join("; ");
}

static void check(const QJsonObject &layout, const char *expected) {
    if (places(layout) == expected)
        return;
    std::printf("got  %s\nwant %s\n", qPrintable(places(layout)), expected);
    std::abort();
}

static QJsonObject json(const char *text) { return QJsonDocument::fromJson(text).object(); }

int main() {
    QList<QPair<QString, QRectF>> out;
    collectBlocks(QJsonObject(), out); // a null layout arrives as an empty object
    assert(out.isEmpty());

    collectBlocks(json(R"({"rect":[0,0,1,1],"block_id":"block:a"})"), out);
    assert(out.size() == 1 && out[0].first == "block:a");

    out.clear();
    collectBlocks(json(R"({"rect":[0,0,1,1],"split":{"direction":"horizontal","ratio":0.5,
        "before":{"rect":[0,0,0.5,1],"block_id":"block:a"},
        "after":{"rect":[0.5,0,0.5,1],"split":{"direction":"vertical","ratio":0.5,
            "before":{"rect":[0.5,0,0.5,0.5],"block_id":"block:b"},
            "after":{"rect":[0.5,0.5,0.5,0.5],"block_id":"block:c"}}}}})"), out);
    assert(out.size() == 3 && out[2].first == "block:c" && out[2].second == QRectF(0.5, 0.5, 0.5, 0.5));

    const QSizeF wide(1600, 900);
    check(gridOf({}, wide), "");
    check(gridOf({"a"}, wide), "a 0,0 100x100");
    check(gridOf({"a", "b"}, wide), "a 0,0 50x100; b 50,0 50x100");
    check(gridOf({"a", "b"}, QSizeF(900, 1600)), "a 0,0 100x50; b 0,50 100x50");
    check(gridOf({"a", "b", "c"}, wide), "a 0,0 50x50; b 50,0 50x50; c 0,50 100x50");
    const QJsonObject grid = gridOf({"a", "b", "c", "d", "e", "f"}, wide);
    check(grid, "a 0,0 33x50; b 33,0 33x50; c 67,0 33x50; d 0,50 33x50; e 33,50 33x50; f 67,50 33x50");

    const QJsonObject two = gridOf({"a", "b"}, wide);
    check(withMoved(two, "a", "b", "center"), "b 0,0 50x100; a 50,0 50x100");
    check(withMoved(two, "a", "b", "up"), "a 0,0 100x50; b 0,50 100x50");
    check(withMoved(two, "a", "b", "right"), "b 0,0 50x100; a 50,0 50x100");
    // The row it leaves closes up.
    const QJsonObject three = gridOf({"a", "b", "c"}, wide);
    check(withMoved(three, "a", "c", "left"), "b 0,0 100x50; a 0,50 50x50; c 50,50 50x50");
    check(withMoved(three, "c", "a", "down"), "a 0,0 50x50; c 0,50 50x50; b 50,0 50x100");
    // Only the split between those two, not the one around it.
    check(withRatio(three, "a", "b", 0.2), "a 0,0 20x50; b 20,0 80x50; c 0,50 100x50");
    check(withRatio(three, "a", "c", 0.2), "a 0,0 50x20; b 50,0 50x20; c 0,20 100x80");
    // What a damaged settings file could hold.
    check(mapLeaves(json(R"({"split":{"before":{},"after":{"block_id":"a"}}})"), [](const QString &id) { return QJsonObject{{"block_id", id}}; }),
          "a 0,0 100x100");

    std::puts("layout_test: ok");
}
