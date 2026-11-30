#pragma once

#include <QPointF>

namespace fv {

struct ClipTransform {
    // Displacement from the layout position in viewport widths and heights.
    QPointF translation;
    double rotation = 0; // Clockwise degrees around the cropped image center.
    double scale = 1;    // Uniform multiplier of the current viewing scale.

    static constexpr double minScale = 0.01;
    static constexpr double maxScale = 100.0;
    bool operator==(const ClipTransform &) const = default;
};

} // namespace fv
