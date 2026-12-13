#pragma once
#include "Scene.h"
#include <QVector>
#include <QWidget>
#include <optional>

namespace fv {
struct Lane {
    int first;
    int last;
    bool operator==(const Lane &) const = default;
};
class Timeline final : public QWidget {
    Q_OBJECT
  public:
    explicit Timeline(QWidget *parent = nullptr);
    void setExtent(int first, int last, QVector<Lane> lanes, int selected);
    void setFrame(int frame);
    void setReadyRanges(QVector<QVector<Lane>> ranges);
    void setAnnotationFrames(QVector<int> frames);
    void resetView();
    void setFocusRange(int first, int last);
    Lane focusRange() const; // Inclusive project frames.
    void setSpeedRanges(const QVector<SpeedRange> &ranges);
    void clearSpeedSelection();
    void setPlaybackRange(bool highlight, int first, int last) {
        m_highlight = highlight;
        m_playFirst = first;
        m_playLast = last;
        update();
    }
  signals:
    void scrubbed(int value);
    void focusRangeChanged(Lane previous, Lane current, bool panning);
    void laneSelected(int index);
    void speedMenuRequested(int first, int last, QPoint globalPos);

  protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void contextMenuEvent(QContextMenuEvent *) override;
    bool event(QEvent *) override;
    void wheelEvent(QWheelEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *) override;

  private:
    int m_first = 0, m_last = 0, m_frame = 0, m_selected = 0;
    // Keep fractional movements between events, but draw and play the same integral range.
    double m_left = 0, m_span = 0;
    Qt::MouseButton m_navigation = Qt::NoButton;
    double m_pressX = 0, m_pressLeft = 0, m_pressSpan = 0;
    bool m_suppressMenu = false;
    double panWidth() const;
    void setView(double left, double span, bool panning = false);
    void panBy(double dx, double left, double span);
    void zoomAt(double x, double factor, double left, double span);
    void dragView(double x);
    void stopNavigation();
    QVector<Lane> m_lanes;
    QVector<QVector<Lane>> m_ready;
    QVector<int> m_annotationFrames;
    QVector<SpeedRange> m_speeds;
    std::optional<Lane> m_selection;
    int m_selectionAnchor = 0;
    bool m_selecting = false;
    bool m_highlight = false;
    int m_playFirst = 0, m_playLast = 0;
    QVector<int> displayedLanes() const;
    int frameForX(double x) const;
    double xForFrame(double f) const;
    int annotationLaneTop() const;
    std::optional<int> annotationAt(const QPointF &pos) const;
    int speedLaneTop() const;
    QRectF rangeRect(int first, int last, int y, int height) const;
    QRectF speedRect(int first, int last) const;
    const SpeedRange *speedAt(QPoint pos) const;
    void extendSelection(int frame);
};
} // namespace fv
