#include "Timeline.h"
#include "Scene.h"
#include "ThemeColors.h"
#include <QContextMenuEvent>
#include <QFontDatabase>
#include <QHelpEvent>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QToolTip>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace fv {
namespace {
constexpr int margin = 35, right = 16, ruler = 25, row = 14;
constexpr int annotationHeight = 13, speedHeight = 16;
constexpr int markerRadius = 2;
constexpr QColor cachedColor{53, 125, 102};
constexpr QColor annotationColor = theme::tracks[3].ink;
bool isWheelStep(const QWheelEvent &event) {
    // Trackpad scrolls can start vertically or end with angle-only momentum.
    if (event.phase() != Qt::NoScrollPhase || event.source() != Qt::MouseEventNotSynthesized ||
        event.deviceType() == QInputDevice::DeviceType::TouchPad)
        return false;
    const int angle = event.angleDelta().y();
    if (!angle || angle % QWheelEvent::DefaultDeltasPerStep != 0)
        return false;
#ifdef Q_OS_WIN
    // Qt can deliver precision touchpad scrolling as legacy mouse wheel messages.
    INPUT_MESSAGE_SOURCE source{};
    if (GetCurrentInputMessageSource(&source) && source.deviceType == IMDT_TOUCHPAD)
        return false;
#endif
    // Cocoa also supplies an estimated pixel delta for ordinary wheel detents.
    return true;
}
auto firstReadyAtOrAfter(const QVector<Lane> &ranges, int frame) {
    return std::lower_bound(ranges.cbegin(), ranges.cend(), frame,
                            [](const Lane &range, int at) { return range.last < at; });
}
QColor speedColor(double rate) {
    if (rate == 1.)
        return theme::line;
    const QColor base = rate < 1. ? theme::tracks[1].wash : theme::tracks[2].wash;
    const QColor end = rate < 1. ? theme::tracks[1].ink : theme::accent;
    const double strength = .16 + .84 * std::min(1., std::abs(std::log2(rate)) / 3.);
    return QColor::fromRgbF(base.redF() + (end.redF() - base.redF()) * strength,
                            base.greenF() + (end.greenF() - base.greenF()) * strength,
                            base.blueF() + (end.blueF() - base.blueF()) * strength);
}
}
Timeline::Timeline(QWidget *parent) : QWidget(parent) {
    setObjectName("timeline");
    setMinimumHeight(62);
    setCursor(Qt::CrossCursor);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAccessibleName("工程时间轴");
    setToolTip(QStringLiteral("拖动定位 · 鼠标滚轮逐帧 · ⌘ / Ctrl + 滚轮缩放 · 双击恢复全长\n"
                              "双指滑动只平移时间线，捏合缩放。按住 Alt（Mac 上为 Option），中键平移，右键左右拖动缩放\n"
                              "素材轨底部的绿色短线表示帧已缓存，可立即查看\n"
                              "点击批注轨上的紫色标记，定位到有批注的工程帧\n"
                              "在底部倍速栏拖选帧，或按住 Shift 拖选，右键设置 Focus 范围或局部倍速"));
    setAccessibleDescription(toolTip());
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
        const double extent = double(last) - first;
        const bool fitted = focusRange() == Lane{m_first, m_last};
        m_span = fitted ? extent : qMin(m_span, extent);
        m_left = fitted ? first : std::clamp(m_left, double(first), qMax(double(first), last - m_span));
        if (m_selection) {
            m_selection->first = qMax(first, m_selection->first);
            m_selection->last = qMin(last, m_selection->last);
            if (m_selection->first > m_selection->last)
                clearSpeedSelection();
            else
                m_selectionAnchor = std::clamp(m_selectionAnchor, first, last);
        }
    }
    if (lanes.isEmpty()) {
        clearSpeedSelection();
        m_ready.clear();
    }
    m_first = first;
    m_last = last;
    m_lanes = std::move(lanes);
    m_selected = selected;
    setFixedHeight(m_lanes.isEmpty() ? annotationLaneTop() + 9 : speedLaneTop() + speedHeight + 4);
    update();
}
void Timeline::resetView() {
    stopNavigation();
    m_left = m_first;
    m_span = double(m_last) - m_first;
    m_ready.clear();
    m_annotationFrames.clear();
    clearSpeedSelection();
}
Lane Timeline::focusRange() const {
    // Round the span once so the duration cannot change during a pan.
    const int span = qRound(m_span);
    const int first = std::clamp(qRound(m_left), m_first, m_last - span);
    return {first, first + span};
}
void Timeline::setFocusRange(int first, int last) {
    first = std::clamp(first, m_first, m_last);
    last = std::clamp(last, first, m_last);
    setView(first, double(last) - first);
}
double Timeline::panWidth() const {
    return qMax(1, width() - margin - right);
}
void Timeline::setView(double left, double span, bool panning) {
    const auto previous = focusRange();
    m_span = std::clamp(span, 0., double(m_last) - m_first);
    m_left = std::clamp(left, double(m_first), qMax(double(m_first), m_last - m_span));
    const auto next = focusRange();
    if (next == previous) return;
    update();
    emit focusRangeChanged(previous, next, panning);
}
void Timeline::panBy(double dx, double left, double span) {
    setView(left - dx * qMax(1., span) / panWidth(), span, true);
}
void Timeline::zoomAt(double x, double factor, double left, double span) {
    const double ratio = std::clamp((x - margin) / panWidth(), 0., 1.);
    // The end frames are inclusive. A one-frame view must still be able to zoom out.
    const double next = std::clamp((span + 1.) * factor - 1., 0., double(m_last) - m_first);
    setView(left + (span - next) * ratio, next);
}
void Timeline::dragView(double x) {
    const auto dx = x - m_pressX;
    if (m_navigation == Qt::RightButton)
        zoomAt(m_pressX, std::exp2(-dx / 180.), m_pressLeft, m_pressSpan);
    else
        panBy(dx, m_pressLeft, m_pressSpan);
}
void Timeline::stopNavigation() {
    m_navigation = Qt::NoButton;
    m_selecting = false;
    setCursor(Qt::CrossCursor);
}
void Timeline::setReadyRanges(QVector<QVector<Lane>> ranges) {
    if (ranges == m_ready)
        return;
    m_ready = std::move(ranges);
    update(QRect(margin, ruler, width() - margin - right, annotationLaneTop() - ruler));
}
void Timeline::setAnnotationFrames(QVector<int> frames) {
    if (!std::is_sorted(frames.cbegin(), frames.cend()))
        std::sort(frames.begin(), frames.end());
    if (std::adjacent_find(frames.cbegin(), frames.cend()) != frames.cend())
        frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
    if (frames == m_annotationFrames)
        return;
    m_annotationFrames = std::move(frames);
    update(QRect(margin - markerRadius, annotationLaneTop(), width() - margin - right + 2 * markerRadius + 1,
                 annotationHeight));
}
int Timeline::frameForX(double x) const {
    const auto [first, last] = focusRange();
    const double ratio = std::clamp((x - margin) / panWidth(), 0., 1.);
    return first + qRound(ratio * (last - first));
}
double Timeline::xForFrame(double f) const {
    const auto [first, last] = focusRange();
    const double span = qMax(1, last - first);
    return margin + (f - first + (last == first ? .5 : 0.)) / span * panWidth();
}
void Timeline::setFrame(int frame) {
    if (m_frame == frame)
        return;
    const auto view = focusRange();
    for (int position : {m_frame, frame})
        if (position >= view.first && position <= view.last)
            update(QRect(qRound(xForFrame(position)) - 5, 13, 11, height() - 13));
    m_frame = frame;
}
int Timeline::annotationLaneTop() const {
    return ruler + qBound(2, int(m_lanes.size()), 4) * row + 2;
}
int Timeline::speedLaneTop() const {
    return annotationLaneTop() + annotationHeight + 2;
}
std::optional<int> Timeline::annotationAt(const QPointF &pos) const {
    const int top = annotationLaneTop();
    if (m_lanes.isEmpty() || pos.y() < top || pos.y() >= top + annotationHeight ||
        pos.x() < margin || pos.x() > width() - right)
        return {};
    // Search around the pointer's fractional frame so ties between neighboring
    // markers are resolved consistently even when several frames span one pixel.
    const auto next = std::lower_bound(m_annotationFrames.cbegin(), m_annotationFrames.cend(), pos.x(),
                                       [this](int frame, double x) { return xForFrame(frame) < x; });
    std::optional<int> hit;
    double distance = markerRadius + 1.;
    const auto view = focusRange();
    const auto consider = [&](int frame) {
        if (frame < view.first || frame > view.last)
            return;
        const double offset = std::abs(pos.x() - qRound(xForFrame(frame)));
        if (offset <= distance) {
            distance = offset;
            hit = frame;
        }
    };
    if (next != m_annotationFrames.cend()) consider(*next);
    if (next != m_annotationFrames.cbegin()) consider(*std::prev(next));
    return hit;
}
QRectF Timeline::rangeRect(int first, int last, int y, int height) const {
    const double edge = width() - right;
    const double start = qMax(double(margin), xForFrame(first - .5));
    const double end = qMin(edge, xForFrame(last + .5));
    if (end < start || edge <= margin)
        return {};
    const double x = qMin(start, edge - 1.);
    return {x, double(y), qMin(edge - x, qMax(1., end - x)), double(height)};
}
QRectF Timeline::speedRect(int first, int last) const {
    return rangeRect(first, last, speedLaneTop(), speedHeight);
}
const SpeedRange *Timeline::speedAt(QPoint pos) const {
    const int frame = frameForX(pos.x());
    const auto it = std::lower_bound(m_speeds.cbegin(), m_speeds.cend(), frame,
                                     [](const SpeedRange &range, int f) { return range.last < f; });
    if (it != m_speeds.cend() && it->first <= frame)
        return &*it;
    // A one-frame mark can be narrower than one logical pixel at full zoom.
    if (pos.y() >= speedLaneTop()) {
        if (it != m_speeds.cend() && speedRect(it->first, it->last).adjusted(-1, 0, 1, 0).contains(pos))
            return &*it;
        if (it != m_speeds.cbegin()) {
            const auto &prev = *std::prev(it);
            if (speedRect(prev.first, prev.last).adjusted(-1, 0, 1, 0).contains(pos))
                return &prev;
        }
    }
    return nullptr;
}
void Timeline::setSpeedRanges(const QVector<SpeedRange> &ranges) {
    if (ranges == m_speeds)
        return;
    m_speeds = ranges;
    update();
}
void Timeline::clearSpeedSelection() {
    m_selection.reset();
    m_selecting = false;
    update();
}
void Timeline::extendSelection(int frame) {
    m_selection = Lane{qMin(frame, m_selectionAnchor), qMax(frame, m_selectionAnchor)};
    update();
}
void Timeline::paintEvent(QPaintEvent *event) {
    QPainter p(this);
    p.fillRect(rect(), theme::paper);
    QFont f = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    f.setStyleHint(QFont::Monospace);
    f.setPixelSize(10);
    p.setFont(f);
    const auto view = focusRange();
    const auto clampedX = [&](int frame, bool end) {
        if (view.first == view.last)
            return end ? width() - right : margin;
        return qRound(xForFrame(std::clamp(frame, view.first, view.last)));
    };
    double approx = (view.last - view.first) * 68. / panWidth();
    double order = std::pow(10., std::floor(std::log10(qMax(1., approx))));
    const auto unit = approx / order;
    const auto step = qint64(order * (unit <= 1 ? 1 : unit <= 2 ? 2 : unit <= 5 ? 5 : 10));
    auto begin = qint64(std::ceil(double(view.first) / step)) * step;
    p.save();
    p.setClipRect(QRect(margin - 4, 0, width() - margin - right + 9, height()));
    for (qint64 frame = begin; frame <= view.last; frame += step) {
        int x = qRound(xForFrame(frame));
        p.setPen(theme::line);
        p.drawLine(x, 20, x, height() - 5);
        p.setPen(theme::muted);
        p.drawText(x + 4, 13, QString::number(frame));
        if (step >= 5) {
            p.setPen(theme::line);
            for (int i = 1; i < 5; ++i) {
                int mx = qRound(xForFrame(frame + step * i / 5.));
                p.drawLine(mx, 20, mx, 23);
            }
        }
    }
    p.restore();
    const int dirtyFirst = frameForX(event->rect().left() - 2);
    const int dirtyLast = frameForX(event->rect().right() + 2);
    const auto ids = displayedLanes();
    for (int i = 0; i < ids.size(); i++) {
        auto id = ids[i];
        int y = ruler + row * i;
        auto range = m_lanes[id];
        const auto &track = theme::tracks[id % theme::tracks.size()];
        p.setPen(track.ink);
        p.drawText(QRect(6, y - 2, 22, row), Qt::AlignCenter, sourceTag(id));
        p.fillRect(margin, y, width() - margin - right, 9, theme::card);
        int x = clampedX(range.first, false);
        int end = clampedX(range.last, true);
        if (range.last >= range.first && range.last >= view.first && range.first <= view.last) {
            p.fillRect(x, y, qMax(2, end - x + 1), 9, track.wash);
            p.fillRect(x, y, qMax(2, end - x + 1), id == m_selected ? 3 : 1, track.ink);
        }
        if (id < m_ready.size()) {
            const auto &ready = m_ready[id];
            for (auto it = firstReadyAtOrAfter(ready, dirtyFirst); it != ready.cend() && it->first <= dirtyLast; ++it)
                p.fillRect(rangeRect(it->first, it->last, y + 7, 3), cachedColor);
        }
    }
    if (m_highlight && !m_lanes.isEmpty()) {
        const int a = clampedX(m_playFirst, false);
        const int b = clampedX(m_playLast, true);
        auto shade = theme::paper;
        shade.setAlpha(185);
        if (m_playFirst > m_playLast || m_playFirst > view.last || m_playLast < view.first)
            p.fillRect(margin, ruler, width() - right - margin, height() - ruler, shade);
        else {
            p.fillRect(margin, ruler, a - margin, height() - ruler, shade);
            p.fillRect(b + 1, ruler, width() - right - b, height() - ruler, shade);
            p.fillRect(a, ruler - 3, qMax(1, b - a + 1), 2, theme::accent);
        }
    }
    const int annotationTop = annotationLaneTop();
    if (!m_lanes.isEmpty() && event->rect().intersects(QRect(0, annotationTop, width(), annotationHeight))) {
        p.setPen(annotationColor);
        p.drawText(QRect(0, annotationTop, margin, annotationHeight), Qt::AlignCenter, "批注");
        p.fillRect(margin, annotationTop, width() - right - margin, annotationHeight, theme::card);
        const auto first = frameForX(event->rect().left() - markerRadius - 1);
        const auto last = frameForX(event->rect().right() + markerRadius + 1);
        auto marker = std::lower_bound(m_annotationFrames.cbegin(), m_annotationFrames.cend(), first);
        int previousX = -1;
        for (; marker != m_annotationFrames.cend() && *marker <= last; ++marker) {
            const int x = qRound(xForFrame(*marker));
            if (x == previousX)
                continue;
            p.fillRect(x - markerRadius, annotationTop + 3, 2 * markerRadius + 1, annotationHeight - 6,
                       annotationColor);
            previousX = x;
        }
    }

    if (!m_lanes.isEmpty()) {
        const int top = speedLaneTop();
        p.setPen(theme::muted);
        p.drawText(QRect(0, top, margin, speedHeight), Qt::AlignCenter, "倍速");
        p.fillRect(margin, top, width() - right - margin, speedHeight, theme::card);
        auto it = std::lower_bound(m_speeds.cbegin(), m_speeds.cend(), dirtyFirst,
                                   [](const SpeedRange &range, int f) { return range.last < f; });
        for (; it != m_speeds.cend() && it->first <= dirtyLast; ++it) {
            const auto bar = speedRect(it->first, it->last);
            const auto color = speedColor(it->rate);
            p.fillRect(bar, color);
            const auto label = QString::number(it->rate, 'g', 8) + "×";
            if (bar.width() >= p.fontMetrics().horizontalAdvance(label) + 4) {
                p.setPen(qGray(color.rgb()) < 133 ? theme::white : theme::ink);
                p.drawText(bar, Qt::AlignCenter, label);
            }
        }
        if (m_selection) {
            auto bar = speedRect(m_selection->first, m_selection->last);
            if (!bar.isEmpty()) {
                const QRectF selection(bar.left(), ruler - 2, bar.width(), bar.bottom() - ruler + 2);
                auto tint = theme::accent;
                tint.setAlpha(27);
                p.fillRect(selection, tint);
                p.setPen(theme::accent);
                p.setBrush(Qt::NoBrush);
                p.drawRect(selection.adjusted(0, 0, -0.5, -0.5));
            }
        }
        if (m_frame < view.first || m_frame > view.last)
            return;
        int x = qRound(xForFrame(m_frame));
        p.setPen(theme::accent);
        p.drawLine(x, 17, x, height() - 4);
        p.setBrush(theme::accent);
        p.setPen(Qt::NoPen);
        p.drawPolygon(QPolygonF{
            {qreal(x - 4), 14}, {qreal(x + 4), 14}, {qreal(x + 4), 18}, {qreal(x), 22}, {qreal(x - 4), 18}});
    }
}
void Timeline::mousePressEvent(QMouseEvent *e) {
    if (m_navigation != Qt::NoButton) return;
    m_suppressMenu = false;
    if (!m_lanes.isEmpty() && e->modifiers().testFlag(Qt::AltModifier) &&
        (e->button() == Qt::MiddleButton || e->button() == Qt::RightButton)) {
        m_navigation = e->button();
        m_suppressMenu = m_navigation == Qt::RightButton;
        m_pressX = e->position().x();
        m_pressLeft = m_left;
        m_pressSpan = m_span;
        setCursor(m_navigation == Qt::MiddleButton ? Qt::ClosedHandCursor : Qt::SizeHorCursor);
        e->accept();
        return;
    }
    if (e->button() != Qt::LeftButton || m_lanes.isEmpty())
        return;
    if (e->position().x() >= margin &&
        ((e->modifiers() & Qt::ShiftModifier) || e->position().y() >= speedLaneTop())) {
        m_selecting = true;
        m_selectionAnchor = frameForX(e->position().x());
        extendSelection(m_selectionAnchor);
        return;
    }
    clearSpeedSelection();
    if (const auto marked = annotationAt(e->position())) {
        emit scrubbed(*marked);
        return;
    }
    if (e->position().x() < margin && e->position().y() >= ruler) {
        int idx = int(e->position().y() - ruler) / row;
        auto ids = displayedLanes();
        if (idx < ids.size())
            emit laneSelected(ids[idx]);
    } else
        emit scrubbed(frameForX(e->position().x()));
}
void Timeline::mouseMoveEvent(QMouseEvent *e) {
    if (m_navigation != Qt::NoButton) {
        if (e->buttons().testFlag(m_navigation))
            dragView(e->position().x());
        else
            stopNavigation();
        return;
    }
    if ((e->buttons() & Qt::LeftButton) && !m_lanes.isEmpty()) {
        const int frame = frameForX(e->position().x());
        if (m_selecting)
            extendSelection(frame);
        else
            emit scrubbed(frame);
    }
}
void Timeline::mouseReleaseEvent(QMouseEvent *e) {
    if (e->button() == m_navigation && m_navigation != Qt::NoButton) {
        dragView(e->position().x());
        stopNavigation();
        e->accept();
        return;
    }
    if (e->button() == Qt::LeftButton && m_selecting) {
        extendSelection(frameForX(e->position().x()));
        m_selecting = false;
    }
}
void Timeline::contextMenuEvent(QContextMenuEvent *e) {
    // Windows posts the menu on release, even if Alt was released mid-drag.
    if (e->reason() == QContextMenuEvent::Mouse &&
        (m_suppressMenu || m_navigation != Qt::NoButton || e->modifiers().testFlag(Qt::AltModifier))) {
        m_suppressMenu = false;
        e->accept();
        return;
    }
    if (m_lanes.isEmpty() || e->pos().x() < margin)
        return;
    const int frame = frameForX(e->pos().x());
    const bool inSelection = m_selection && frame >= m_selection->first && frame <= m_selection->last;
    if (!inSelection || m_selection->first == m_selection->last) {
        if (const auto *range = speedAt(e->pos()))
            m_selection = Lane{range->first, range->last};
        else
            m_selection = Lane{frame, frame};
        update();
    }
    e->accept();
    emit speedMenuRequested(m_selection->first, m_selection->last, e->globalPos());
}
bool Timeline::event(QEvent *e) {
    if (e->type() == QEvent::UngrabMouse || e->type() == QEvent::WindowDeactivate || e->type() == QEvent::Hide)
        stopNavigation();
    if (e->type() == QEvent::NativeGesture && !m_lanes.isEmpty()) {
        const auto *gesture = static_cast<QNativeGestureEvent *>(e);
        switch (gesture->gestureType()) {
        case Qt::ZoomNativeGesture:
            if (gesture->value() > -1.)
                zoomAt(gesture->position().x(), 1. / (1. + gesture->value()), m_left, m_span);
            break;
        case Qt::PanNativeGesture:
            panBy(gesture->delta().x(), m_left, m_span);
            break;
        case Qt::BeginNativeGesture:
        case Qt::EndNativeGesture:
            break;
        default:
            return QWidget::event(e);
        }
        e->accept();
        return true;
    }
    if (e->type() == QEvent::ToolTip) {
        auto *help = static_cast<QHelpEvent *>(e);
        const auto pos = help->pos();
        if (const auto marked = annotationAt(pos)) {
            QToolTip::showText(help->globalPos(), QString("工程帧 %1 · 有批注").arg(*marked), this);
            return true;
        }
        if (pos.y() >= ruler && pos.y() < annotationLaneTop() && pos.x() >= margin && pos.x() <= width() - right) {
            const auto ids = displayedLanes();
            const int rowIndex = (pos.y() - ruler) / row;
            if (rowIndex < ids.size()) {
                const int id = ids.at(rowIndex);
                const int frame = frameForX(pos.x());
                if (id < m_ready.size()) {
                    const auto &ranges = m_ready[id];
                    const auto it = firstReadyAtOrAfter(ranges, frame);
                    if (it != ranges.cend() && it->first <= frame) {
                        QToolTip::showText(help->globalPos(), QString("素材 %1 · 工程帧 %2 – %3 已缓存")
                                           .arg(sourceTag(id)).arg(it->first).arg(it->last), this);
                        return true;
                    }
                }
                if (frame >= m_lanes[id].first && frame <= m_lanes[id].last) {
                    QToolTip::showText(help->globalPos(), QString("素材 %1 · 工程帧 %2 尚未缓存")
                                       .arg(sourceTag(id)).arg(frame), this);
                    return true;
                }
            }
        }
        if (help->pos().y() >= speedLaneTop() && help->pos().x() >= margin) {
            if (const auto *range = speedAt(help->pos())) {
                QToolTip::showText(help->globalPos(), QString("工程帧 %1 – %2 · %3×\n右键修改或移除倍速")
                                   .arg(range->first).arg(range->last).arg(QString::number(range->rate, 'g', 12)), this);
                return true;
            }
        }
    }
    return QWidget::event(e);
}
void Timeline::mouseDoubleClickEvent(QMouseEvent *e) {
    if (e->button() == Qt::LeftButton) setFocusRange(m_first, m_last);
    else mousePressEvent(e);
}
void Timeline::wheelEvent(QWheelEvent *e) {
    if (m_lanes.isEmpty()) return;
    const bool pixels = e->hasPixelDelta();
    const auto delta = pixels ? e->pixelDelta() : e->angleDelta();
    const bool zoom = e->modifiers() & (Qt::ControlModifier | Qt::MetaModifier);
    if (zoom && delta.y()) {
        const double factor = pixels ? std::exp2(-delta.y() / 180.) : (delta.y() > 0 ? .8 : 1.25);
        zoomAt(e->position().x(), factor, m_left, m_span);
    } else if (delta.x()) {
        panBy(pixels ? delta.x() : delta.x() / 120. * 40., m_left, m_span);
    } else if (isWheelStep(*e)) {
        const auto view = focusRange();
        emit scrubbed(std::clamp(m_frame + (e->angleDelta().y() > 0 ? 1 : -1), view.first, view.last));
    }
    e->accept();
}
} // namespace fv
