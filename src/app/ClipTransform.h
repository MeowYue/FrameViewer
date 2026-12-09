#pragma once

#include <QPointF>
#include <QTransform>
#include <cmath>

namespace fv {

struct ClipTransform {
    // Displacement from the layout position in viewport widths and heights.
    QPointF translation;
    double rotation = 0; // Clockwise degrees around the pivot.
    double scale = 1;    // Uniform multiplier of the current viewing scale.

    // Coordinates relative to image center in cropped, unscaled display widths
    // on BOTH axes. This square unit keeps the rotation independent of SAR.
    QPointF pivot;
    QPointF pivotAnchor; // Same point after placement, before viewport translation.
    double pivotAngle = 0; // Manipulator axes relative to image rotation, in degrees.

    static constexpr double maxTranslation = 10000.;
    static constexpr double maxPivot = 10000.;
    static constexpr double maxAnchor = 1.e7; // Includes compensation at 100x scale.
    static bool validPoint(QPointF p, double bound) {
        return std::isfinite(p.x()) && std::isfinite(p.y()) &&
               std::abs(p.x()) <= bound && std::abs(p.y()) <= bound;
    }

    bool repositionPivot(QPointF next) {
        if (!validPoint(next, maxPivot)) return false;
        QTransform linear;
        linear.rotate(rotation);
        linear.scale(scale, scale);
        const auto anchor = pivotAnchor + linear.map(next - pivot);
        if (!validPoint(anchor, maxAnchor)) return false;
        pivotAnchor = anchor;
        pivot = next;
        return true;
    }

    bool hasPlacement() const {
        return !translation.isNull() || rotation != 0 || scale != 1 || pivot != pivotAnchor;
    }

    static constexpr double minScale = 0.01;
    static constexpr double maxScale = 100.0;
    bool operator==(const ClipTransform &) const = default;
};

} // namespace fv
