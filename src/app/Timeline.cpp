#include "Timeline.h"
#include "Scene.h"
#include <QMouseEvent>
#include <QFontDatabase>
#include <QPainter>
#include <QWheelEvent>
#include <cmath>

namespace fv {
namespace {
constexpr int margin = 35, right = 16, ruler = 25, row = 14;
}
Timeline::Timeline(QWidget *parent) : QWidget(parent) {
    setObjectName("timeline");
    setMinimumHeight(62);
    setCursor(Qt::CrossCursor);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setToolTip(QStringLiteral("拖动定位 · 滚轮逐帧 · ⌘ / Ctrl + 滚轮缩放 · 双击恢复全长"));
}
QVector<int> Timeline::displayedLanes() const {
    QVector<int> indices;
    for (int i = 0; i < qMin(4, int(m_lanes.size())); i++)
        indices.append(i);
    if (m_selected >= 4 && !indices.isEmpty())
        indices.last() = m_selected;
    return indices;
}
void Timeline::setExtent(int first, int last, QVector<Lane> lanes, int selected) {
    if (first != m_first || last != m_last) {
        m_left = first;
        m_span = qMax(1, last - first);
    }
    m_first = first;
    m_last = last;
    m_lanes = std::move(lanes);
    m_selected = selected;
    setFixedHeight(ruler + qMax(2, int(displayedLanes().size())) * row + 11);
    update();
}
int Timeline::frameForX(double x) const {
    return qBound(m_first,
                  int(std::lround(m_left + (x - margin) * m_span / qMax(1, width() - margin - right))),
                  m_last);
}
double Timeline::xForFrame(double f) const {
    return margin + (f - m_left) / m_span * qMax(1, width() - margin - right);
}
void Timeline::setFrame(int frame) {
    if (m_frame == frame)
        return;
    m_frame = frame;
    if (frame < m_left)
        m_left = frame;
    if (frame > m_left + m_span)
        m_left = frame - m_span;
    update();
}
void Timeline::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.fillRect(rect(), QColor("#171b20"));
    QFont f = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    f.setStyleHint(QFont::Monospace);
    f.setPixelSize(10);
    p.setFont(f);
    double approx = m_span * 68. / qMax(1, width() - margin - right);
    double order = std::pow(10., std::floor(std::log10(qMax(1., approx))));
    int step = qMax(1, int(order * (approx / order <= 1   ? 1
                                    : approx / order <= 2 ? 2
                                    : approx / order <= 5 ? 5
                                                          : 10)));
    auto begin = qint64(std::ceil(m_left / step)) * step;
    p.save();
    p.setClipRect(QRect(margin - 4, 0, width() - margin - right + 9, height()));
    for (qint64 frame = begin; frame <= m_left + m_span + 0.1; frame += step) {
        int x = qRound(xForFrame(frame));
        p.setPen(QColor("#30373e"));
        p.drawLine(x, 20, x, height() - 5);
        p.setPen(QColor("#9aa6ac"));
        p.drawText(x + 4, 13, QString::number(frame));
        if (step >= 5) {
            p.setPen(QColor("#3b4249"));
            for (int i = 1; i < 5; ++i) {
                int mx = qRound(xForFrame(frame + step * i / 5.));
                p.drawLine(mx, 20, mx, 23);
            }
        }
    }
    p.restore();
    const auto ids = displayedLanes();
    for (int i = 0; i < ids.size(); i++) {
        auto id = ids[i];
        int y = ruler + row * i;
        auto range = m_lanes[id];
        static const QColor colors[] = {"#6bc7ac", "#7e9fc9", "#c1a06f", "#a994bd"};
        auto c = colors[id % 4];
        p.setPen(c);
        p.drawText(QRect(6, y - 2, 22, row), Qt::AlignCenter, sourceTag(id));
        p.fillRect(margin, y, width() - margin - right, 9, QColor("#242a30"));
        int x = qBound(margin, qRound(xForFrame(range.first)), width() - right);
        int end = qBound(margin, qRound(xForFrame(range.last)), width() - right);
        if (range.last >= range.first && range.last >= m_left && range.first <= m_left + m_span) {
            p.fillRect(x, y, qMax(2, end - x + 1), 9, c.darker(id == m_selected ? 180 : 245));
            p.fillRect(x, y, qMax(2, end - x + 1), 2, c);
        }
    }
    if (m_highlight && !m_lanes.isEmpty()) {
        const int a = qBound(margin, qRound(xForFrame(m_playFirst)), width() - right);
        const int b = qBound(margin, qRound(xForFrame(m_playLast)), width() - right);
        const QColor shade(12, 15, 18, 145);
        if (m_playFirst > m_playLast)
            p.fillRect(margin, ruler, width() - right - margin, height() - ruler, shade);
        else {
            p.fillRect(margin, ruler, a - margin, height() - ruler, shade);
            p.fillRect(b + 1, ruler, width() - right - b, height() - ruler, shade);
            p.fillRect(a, ruler - 3, qMax(1, b - a + 1), 2, QColor("#97ddb0"));
        }
    }
    if (!m_lanes.isEmpty()) {
        int x = qRound(xForFrame(m_frame));
        p.setPen(QColor("#b6ffdb"));
        p.drawLine(x, 17, x, height() - 4);
        p.setBrush(QColor("#9cebc1"));
        p.setPen(Qt::NoPen);
        p.drawPolygon(QPolygonF{
            {qreal(x - 4), 14}, {qreal(x + 4), 14}, {qreal(x + 4), 18}, {qreal(x), 22}, {qreal(x - 4), 18}});
    }
}
void Timeline::mousePressEvent(QMouseEvent *e) {
    if (e->button() != Qt::LeftButton || m_lanes.isEmpty())
        return;
    if (e->position().x() < margin && e->position().y() >= ruler) {
        int idx = int(e->position().y() - ruler) / row;
        auto ids = displayedLanes();
        if (idx < ids.size())
            emit laneSelected(ids[idx]);
    } else
        emit scrubbed(frameForX(e->position().x()));
}
void Timeline::mouseMoveEvent(QMouseEvent *e) {
    if (e->buttons() & Qt::LeftButton)
        emit scrubbed(frameForX(e->position().x()));
}
void Timeline::mouseDoubleClickEvent(QMouseEvent *) {
    m_left = m_first;
    m_span = qMax(1, m_last - m_first);
    update();
}
void Timeline::wheelEvent(QWheelEvent *e) {
    int delta = e->angleDelta().y();
    if (!delta)
        delta = e->pixelDelta().y();
    if (!delta)
        return;
    if (e->modifiers() & (Qt::ControlModifier | Qt::MetaModifier)) {
        auto anchor = frameForX(e->position().x());
        double ratio = qBound(0., (e->position().x() - margin) / qMax(1, width() - margin - right), 1.);
        m_span = qBound(1., m_span * (delta > 0 ? .8 : 1.25), double(qMax(1, m_last - m_first)));
        m_left = qBound(double(m_first), anchor - m_span * ratio, qMax(double(m_first), m_last - m_span));
        update();
    } else
        emit scrubbed(qBound(m_first, m_frame + (delta > 0 ? 1 : -1), m_last));
    e->accept();
}
} // namespace fv
