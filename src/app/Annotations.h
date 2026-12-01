#pragma once

#include <QColor>
#include <QJsonArray>
#include <QMap>
#include <QPointF>
#include <QSizeF>
#include <QVector>

namespace fv {

struct PencilStroke {
    QColor color{255, 207, 74};
    double width = 3;
    QVector<QPointF> points;
};

QJsonArray pencilStrokesJson(const QVector<PencilStroke> &strokes);

struct PencilSettings {
    static constexpr double minWidth = 0.25, maxWidth = 256;
    static constexpr int maxGhostFrames = 1000;

    QColor color{255, 207, 74};
    double width = 3;
    bool ghosting = false;
    int before = 2, after = 2;
    bool fade = true;

    bool operator==(const PencilSettings &) const = default;
};

struct Annotations {
    // All points and widths use the logical viewport size at the first stroke.
    QSizeF referenceSize;
    PencilSettings settings;
    QMap<int, QVector<PencilStroke>> frames;
    void retime(double oldRate, double newRate);
};

} // namespace fv
