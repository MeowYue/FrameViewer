#include "ReviewWindow.h"

#include <QJsonArray>
#include <limits>

namespace fv {

void ReviewWindow::appendAnnotation(int frame, const QSizeF &reference, PencilMark mark) {
    auto &notes = m_scene.annotations;
    notes.referenceSize = reference;
    notes.frames[frame].append(std::move(mark));
    m_canvas->setAnnotations(notes);
    updatePencilUndo();
    markDirty();
}

bool ReviewWindow::addAnnotation(const QString &tool, const QJsonObject &args, QString &error) {
    const auto reject = [&](const QString &reason) { error = reason; return false; };
    const auto frame = args["frame"].toInteger(std::numeric_limits<qint64>::min());
    if (m_sources.empty() || frame < m_first || frame > m_last)
        return reject("Choose a valid project frame in a tab with media.");
    const auto width = args["image_width"].toInt(), height = args["image_height"].toInt();
    if (width < 1 || width > 32768 || height < 1 || height > 32768)
        return reject("Supply the width and height of the captured viewport PNG, in pixels.");

    prepareCaptureLayout();
    const QSize image(width, height);
    const auto reference = m_canvas->pencilReferenceSize();
    if (reference.isEmpty() || m_canvas->size().isEmpty()) return reject("The viewport is unavailable.");
    // QImage::scaled rounds the shorter dimension. If a resize changes the
    // aspect ratio beyond that rounding, these coordinates refer to an old layout.
    const auto physical = (QSizeF(m_canvas->size()) * m_canvas->devicePixelRatioF()).toSize();
    const auto aspectError = qAbs(qint64(width) * physical.height() - qint64(height) * physical.width());
    if (aspectError > qMax(physical.width(), physical.height()))
        return reject("The viewport aspect ratio has changed. Capture it again and use the returned PNG dimensions.");
    bool invertible = false;
    const auto toReference = m_canvas->referenceToImage(image).inverted(&invertible);
    if (!invertible) return reject("Cannot map the image coordinates to this viewport.");

    const auto &settings = m_scene.annotations.settings;
    QColor color = settings.color;
    if (args.contains("color")) {
        const auto value = args["color"].toString();
        color = QColor::fromString(value);
        if (!value.startsWith('#') || (value.size() != 7 && value.size() != 9) || !color.isValid())
            return reject("Use #RRGGBB or #AARRGGBB for color.");
    }
    const auto point = [&](const QJsonValue &x, const QJsonValue &y, QPointF &result) {
        const auto px = x.toDouble(-1), py = y.toDouble(-1);
        if (!(px >= 0 && px < width && py >= 0 && py < height)) return false;
        result = toReference.map(QPointF(px, py));
        return true;
    };

    if (tool == "add_text_annotation") {
        const auto text = args["text"].toString();
        if (text.trimmed().isEmpty() || text.size() > PencilSettings::maxTextLength)
            return reject("Supply nonblank plain text of at most 4096 UTF-16 code units.");
        QPointF position;
        if (!point(args["x"], args["y"], position))
            return reject("The text origin must be within the specified image.");
        double size = settings.fontSize;
        if (args.contains("font_size")) {
            const auto pixels = args["font_size"].toDouble(-1);
            if (pixels < PencilSettings::minFontSize || pixels > PencilSettings::maxFontSize)
                return reject("font_size must be 1 to 1024 image pixels.");
            size = pixels * toReference.m22();
        }
        appendAnnotation(int(frame), reference, PencilText{color, size, position, text});
        return true;
    }
    if (tool != "add_stroke_annotation") return reject("Unknown annotation tool.");
    const auto xy = args["points"].toArray();
    if (xy.isEmpty() || xy.size() > 16384 || xy.size() % 2)
        return reject("Supply a flat array of 1 to 8192 x,y pairs.");
    PencilStroke stroke{color, settings.width, {}};
    if (args.contains("width")) {
        const auto pixels = args["width"].toDouble(-1);
        if (pixels < PencilSettings::minWidth || pixels > PencilSettings::maxWidth)
            return reject("width must be 0.25 to 256 image pixels.");
        stroke.width = pixels * toReference.m11();
    }
    stroke.points.reserve(xy.size() / 2);
    for (qsizetype i = 0; i < xy.size(); i += 2) {
        QPointF p;
        if (!point(xy[i], xy[i + 1], p)) return reject("Every stroke point must be within the specified image.");
        stroke.points.append(p);
    }
    appendAnnotation(int(frame), reference, std::move(stroke));
    return true;
}
} // namespace fv
