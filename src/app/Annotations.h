#pragma once

#include <QColor>
#include <QJsonObject>
#include <QMap>
#include <QPointF>
#include <QSizeF>
#include <QVector>

#include <variant>

namespace fv {

struct PencilStroke {
    QColor color{255, 207, 74};
    double width = 3;
    QVector<QPointF> points;
    bool marker = false;

    static constexpr int markerAlpha = 102; // Apply 40% once to the complete marker layer.
    void setMarker() {
        marker = true;
        color.setAlpha(markerAlpha);
    }
};

struct PencilText {
    QColor color;
    double fontSize; // Reference pixels.
    QPointF position; // Top left of the first line in reference coordinates.
    QString text;
    double rotation = 0; // Clockwise degrees about position, preserving the Unicode text.
};

using PencilMark = std::variant<PencilStroke, PencilText>;
using PencilMarks = QVector<PencilMark>;
qsizetype pencilTextCount(const PencilMarks &marks);
QJsonObject pencilMarksJson(const PencilMarks &marks);

struct PencilSettings {
    static constexpr double minWidth = 0.25, maxWidth = 256;
    static constexpr int maxGhostFrames = 1000;

    QColor color{255, 207, 74};
    double width = 3;
    bool ghosting = false;
    int before = 2, after = 2;
    bool fade = true;
    double fontSize = 24;
    double markerWidth = 24;
    static constexpr double minFontSize = 1, maxFontSize = 1024;
    static constexpr int maxTextLength = 4096;

    bool operator==(const PencilSettings &) const = default;
};

struct Annotations {
    // All points and widths use the logical viewport size at the first stroke.
    QSizeF referenceSize;
    PencilSettings settings;
    QMap<int, PencilMarks> frames;
    void retime(double oldRate, double newRate);
};

} // namespace fv
