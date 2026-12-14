#include "ReviewWindow.h"
#include "Timeline.h"

#include <QJsonArray>
#include <QAction>
#include <QPushButton>
#include <QSet>
#include <cmath>
#include <limits>

namespace fv {

void ReviewWindow::syncAnnotationDisplay() {
    const auto &notes = m_scene.annotations;
    QVector<int> markedFrames;
    markedFrames.reserve(notes.frames.size());
    for (auto it = notes.frames.cbegin(); it != notes.frames.cend(); ++it)
        if (!it->isEmpty()) markedFrames.append(it.key());
    m_timeline->setAnnotationFrames(std::move(markedFrames));
    m_canvas->setAnnotations(notes);
    updatePencilUndo();
}

void ReviewWindow::appendAnnotation(int frame, const QSizeF &reference, PencilMark mark) {
    if (m_annotationFrame == frame) m_canvas->clearAnnotationSelection();
    auto &notes = m_scene.annotations;
    notes.referenceSize = reference;
    auto &marks = notes.frames[frame];
    m_pencilHistory[frame].append(PencilEdit{marks.size(), std::nullopt, {}});
    marks.append(std::move(mark));
    syncAnnotationDisplay();
    markDirty();
}

void ReviewWindow::eraseAnnotation(int frame, int index) {
    if (m_annotationFrame != frame)
        return;
    auto &frames = m_scene.annotations.frames;
    auto it = frames.find(frame);
    if (it == frames.end() || index < 0 || index >= it->size())
        return;
    m_canvas->clearAnnotationSelection();
    m_pencilHistory[frame].append(PencilEdit{index, it->takeAt(index), {}});
    if (it->isEmpty())
        frames.erase(it);
    syncAnnotationDisplay();
    markDirty();
}

void ReviewWindow::transformAnnotations(int frame, const QVector<int> &indices, const PencilMarks &replacements) {
    if (m_annotationFrame != frame || indices.isEmpty() || indices.size() != replacements.size()) return;
    auto &frames = m_scene.annotations.frames;
    auto marks = frames.find(frame);
    if (marks == frames.end()) return;
    QSet<int> seen;
    PencilEdit edit{};
    edit.originals.reserve(indices.size());
    for (qsizetype i = 0; i < indices.size(); ++i) {
        const int index = indices[i];
        if (index < 0 || index >= marks->size() || seen.contains(index) ||
            marks->at(index).index() != replacements[i].index()) return;
        seen.insert(index);
        edit.originals.append({index, marks->at(index)});
    }
    for (qsizetype i = 0; i < indices.size(); ++i)
        (*marks)[indices[i]] = replacements[i];
    m_pencilHistory[frame].append(std::move(edit));
    // Moving an existing mark does not change the timeline's set of marked frames.
    m_canvas->setAnnotations(m_scene.annotations);
    updatePencilUndo();
    markDirty();
}

void ReviewWindow::updatePencilUndo() {
    bool available = false;
    if (m_annotationFrame) {
        const auto &frames = m_scene.annotations.frames;
        const auto it = frames.constFind(*m_annotationFrame);
        available = m_pencilHistory.contains(*m_annotationFrame) || (it != frames.cend() && !it->isEmpty());
    }
    m_pencilUndo->setEnabled(available);
    m_viewportPencilUndo->setEnabled(available);
    m_pencilUndoAction->setEnabled(available);
}

void ReviewWindow::undoAnnotation() {
    if (!m_annotationFrame || m_canvas->gestureActive() || !m_pencilUndoAction->isEnabled())
        return;
    const int frame = *m_annotationFrame;
    m_canvas->clearAnnotationSelection();
    seek(frame);
    auto &marks = m_scene.annotations.frames[frame];
    auto history = m_pencilHistory.find(frame);
    if (history != m_pencilHistory.end()) {
        auto edit = history->takeLast();
        if (history->isEmpty())
            m_pencilHistory.erase(history);
        if (!edit.originals.isEmpty()) {
            for (auto &[index, mark] : edit.originals)
                marks[index] = std::move(mark);
        } else if (edit.erased)
            marks.insert(edit.index, std::move(*edit.erased));
        else
            marks.removeAt(edit.index);
    } else {
        // Keep the last-mark undo available for annotations loaded from disk.
        marks.removeLast();
    }
    if (marks.isEmpty())
        m_scene.annotations.frames.remove(frame);
    syncAnnotationDisplay();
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
        const double rotation = args.contains("rotation_degrees") ? args["rotation_degrees"].toDouble(361.) : 0.;
        if (std::abs(rotation) > 360.) return reject("Use a text rotation between -360 and 360 degrees.");
        appendAnnotation(int(frame), reference, PencilText{color, size, position, text, std::fmod(rotation, 360.)});
        return true;
    }
    if (tool != "add_stroke_annotation") return reject("Unknown annotation tool.");
    const auto xy = args["points"].toArray();
    if (xy.isEmpty() || xy.size() > 16384 || xy.size() % 2)
        return reject("Supply a flat array of 1 to 8192 x,y pairs.");
    const auto marker = args["marker"];
    if (!marker.isUndefined() && !marker.isBool()) return reject("marker must be a boolean.");
    PencilStroke stroke{color, marker.toBool() ? settings.markerWidth : settings.width, {}};
    if (marker.toBool()) stroke.setMarker();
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
