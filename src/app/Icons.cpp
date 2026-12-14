#include "Icons.h"
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>

namespace fv {
QIcon icon(Glyph kind, QColor color, int size) {
    QPixmap pixmap(size * 3, size * 3);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.scale(pixmap.width() / 24., pixmap.height() / 24.);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(color, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    auto line = [&](int x, int y, int u, int v) { p.drawLine(x, y, u, v); };
    auto box = [&](int x, int y, int w, int h) { p.drawRoundedRect(QRectF(x, y, w, h), 1.5, 1.5); };
    auto poly = [&](std::initializer_list<QPointF> points, bool fill) {
        QPolygonF pointsList;
        for (auto point : points)
            pointsList << point;
        if (fill) {
            p.setBrush(color);
            p.drawPolygon(pointsList);
            p.setBrush(Qt::NoBrush);
        } else
            p.drawPolyline(pointsList);
    };
    switch (kind) {
    case Glyph::Inbox:
        poly({{3, 14}, {6, 5}, {18, 5}, {21, 14}, {21, 20}, {3, 20}, {3, 14}}, false);
        poly({{3, 14}, {9, 14}, {10, 16}, {14, 16}, {15, 14}, {21, 14}}, false);
        break;
    case Glyph::Sidebar:
        box(3, 5, 18, 14);
        line(15, 5, 15, 19);
        break;
    case Glyph::Scrub:
        line(3, 12, 21, 12);
        poly({{7, 8}, {3, 12}, {7, 16}}, false);
        poly({{17, 8}, {21, 12}, {17, 16}}, false);
        line(12, 4, 12, 8);
        line(12, 16, 12, 20);
        break;
    case Glyph::Select:
        poly({{5, 3}, {19, 13}, {13, 14}, {16, 20}, {13, 21}, {10, 15}, {6, 19}, {5, 3}}, false);
        break;
    case Glyph::Pencil:
        poly({{4, 20}, {5, 15}, {16, 4}, {20, 8}, {9, 19}, {4, 20}}, false);
        line(13, 7, 17, 11);
        break;
    case Glyph::Marker:
        poly({{7, 11}, {16, 2}, {22, 8}, {13, 17}, {10, 17}, {7, 14}, {7, 11}}, false);
        line(7, 11, 13, 17);
        poly({{7, 14}, {3, 18}, {8, 18}, {10, 16}}, true);
        line(3, 21, 19, 21);
        break;
    case Glyph::Text:
        poly({{4, 8}, {4, 5}, {20, 5}, {20, 8}}, false);
        line(12, 5, 12, 19);
        line(8, 19, 16, 19);
        break;
    case Glyph::Eraser:
        poly({{3, 14}, {14, 3}, {21, 10}, {11, 20}, {9, 20}, {3, 14}}, false);
        line(8, 9, 15, 16);
        line(11, 20, 21, 20);
        break;
    case Glyph::Marquee:
        poly({{7, 4}, {4, 4}, {4, 7}}, false);
        poly({{17, 4}, {20, 4}, {20, 7}}, false);
        poly({{4, 17}, {4, 20}, {7, 20}}, false);
        poly({{20, 17}, {20, 20}, {17, 20}}, false);
        line(4, 11, 4, 13);
        line(20, 11, 20, 13);
        line(11, 4, 13, 4);
        line(11, 20, 13, 20);
        break;
    case Glyph::Undo: {
        poly({{9, 4}, {4, 9}, {9, 14}}, false);
        QPainterPath path(QPointF(4, 9));
        path.lineTo(14, 9);
        path.cubicTo(21, 9, 21, 19, 14, 19);
        p.drawPath(path);
        break;
    }
    case Glyph::Brand:
        p.setPen(QPen(color, 2.4, Qt::SolidLine, Qt::SquareCap));
        poly({{3, 17}, {3, 5}, {17, 5}}, false);
        poly({{8, 19}, {21, 19}, {21, 7}}, false);
        p.setPen(Qt::NoPen);
        poly({{9, 8}, {16, 12}, {9, 16}}, true);
        break;
    case Glyph::Open:
        poly({{3, 18}, {3, 6}, {9, 6}, {11, 8}, {21, 8}, {21, 18}, {3, 18}}, false);
        break;
    case Glyph::Plus:
        line(12, 5, 12, 19);
        line(5, 12, 19, 12);
        break;
    case Glyph::Save:
        poly({{4, 4}, {17, 4}, {20, 7}, {20, 20}, {4, 20}, {4, 4}}, false);
        box(8, 13, 8, 7);
        line(8, 5, 8, 9);
        line(8, 9, 15, 9);
        break;
    case Glyph::More:
        p.setBrush(color);
        for (int x : {5, 12, 19})
            p.drawEllipse(QPointF(x, 12), 1., 1.);
        break;
    case Glyph::Play:
        poly({{8, 5}, {18, 12}, {8, 19}}, true);
        break;
    case Glyph::Pause:
        p.fillRect(7, 5, 3, 14, color);
        p.fillRect(14, 5, 3, 14, color);
        break;
    case Glyph::Reverse:
        poly({{16, 5}, {6, 12}, {16, 19}}, true);
        break;
    case Glyph::Back:
        poly({{16, 6}, {8, 12}, {16, 18}}, false);
        line(6, 6, 6, 18);
        break;
    case Glyph::Forward:
        poly({{8, 6}, {16, 12}, {8, 18}}, false);
        line(18, 6, 18, 18);
        break;
    case Glyph::First:
        line(5, 6, 5, 18);
        poly({{17, 6}, {8, 12}, {17, 18}}, false);
        break;
    case Glyph::Last:
        line(19, 6, 19, 18);
        poly({{7, 6}, {16, 12}, {7, 18}}, false);
        break;
    case Glyph::Loop:
        poly({{4, 11}, {4, 8}, {17, 8}, {17, 4}, {21, 8}, {17, 12}}, false);
        poly({{20, 13}, {20, 16}, {7, 16}, {7, 20}, {3, 16}, {7, 12}}, false);
        break;
    case Glyph::Sound:
    case Glyph::Mute:
        poly({{3, 10}, {7, 10}, {12, 6}, {12, 18}, {7, 14}, {3, 14}, {3, 10}}, false);
        if (kind == Glyph::Sound) {
            p.drawArc(QRectF(10, 7, 8, 10), -60 * 16, 120 * 16);
            p.drawArc(QRectF(7, 4, 15, 16), -48 * 16, 96 * 16);
        } else {
            line(16, 9, 21, 15);
            line(21, 9, 16, 15);
        }
        break;
    case Glyph::Tiles:
        box(3, 5, 8, 14);
        box(14, 5, 7, 14);
        break;
    case Glyph::Single:
        box(3, 5, 18, 14);
        break;
    case Glyph::Wipe:
        box(3, 5, 18, 14);
        line(13, 3, 13, 21);
        p.fillRect(5, 7, 6, 10, QColor(color.red(), color.green(), color.blue(), 100));
        break;
    case Glyph::Overlay:
        box(3, 4, 13, 12);
        box(8, 9, 13, 12);
        break;
    case Glyph::Film:
        box(3, 5, 18, 14);
        line(7, 6, 7, 18);
        line(17, 6, 17, 18);
        for (int y : {9, 14}) {
            line(3, y, 7, y);
            line(17, y, 21, y);
        }
        break;
    case Glyph::Remove:
        line(5, 7, 19, 7);
        line(9, 4, 15, 4);
        poly({{7, 8}, {8, 20}, {16, 20}, {17, 8}}, false);
        break;
    case Glyph::Fit:
    case Glyph::Expand:
        poly({{3, 9}, {3, 4}, {8, 4}}, false);
        poly({{16, 4}, {21, 4}, {21, 9}}, false);
        poly({{21, 15}, {21, 20}, {16, 20}}, false);
        poly({{8, 20}, {3, 20}, {3, 15}}, false);
        break;
    case Glyph::Link:
        poly({{8, 14}, {6, 16}, {3, 14}, {3, 11}, {8, 6}, {11, 6}, {13, 8}}, false);
        poly({{16, 10}, {18, 8}, {21, 10}, {21, 13}, {16, 18}, {13, 18}, {11, 16}}, false);
        line(8, 15, 16, 8);
        break;
    }
    p.end();
    pixmap.setDevicePixelRatio(3);
    return QIcon(pixmap);
}
QIcon brandIcon() {
    QPixmap pix(512, 512);
    pix.fill(Qt::transparent);
    QPainter p(&pix);
    p.setRenderHint(QPainter::Antialiasing);
    QLinearGradient g(0, 0, 512, 512);
    g.setColorAt(0, theme::card);
    g.setColorAt(1, theme::wash);
    p.setBrush(g);
    p.setPen(QPen(theme::line, 5));
    p.drawRoundedRect(QRectF(29, 29, 454, 454), 103, 103);
    const QPixmap mark = icon(Glyph::Brand, theme::accent, 340).pixmap(340, 340);
    p.drawPixmap(QRect(86, 86, 340, 340), mark);
    p.end();
    return QIcon(pix);
}
} // namespace fv
