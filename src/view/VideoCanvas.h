#pragma once

#include "app/Annotations.h"
#include "app/ClipTransform.h"

#include <QImage>
#include <QJsonObject>
#include <QRectF>
#include <QString>
#include <QWidget>

#include <memory>
#include <optional>
#include <vector>

namespace fv {

struct VideoFrame;

enum class CompareMode { Single, Tiles, Wipe, Overlay };
enum class ViewportTool { Scrub, Transform, Pencil };
enum class PencilTool { Draw, Marker, Text, Eraser, Marquee };
enum class TransformMode { Move, Rotate, Scale };
enum class GraphicsBackend { Pending, OpenGL, Software };

struct GraphicsInfo {
    GraphicsBackend backend = GraphicsBackend::Pending;
    QString vendor, renderer, version; // Driver strings from the initialized viewport.
    QString reason;                   // Reason for choosing the software path.
};

struct CanvasSource {
    QString label;
    std::shared_ptr<const VideoFrame> frame;
    // Normalized top-left coordinates in the original, unrotated image.
    QRectF crop{0.0, 0.0, 1.0, 1.0};
    ClipTransform transform;
    int projectIndex = -1;
    int sourceFrame = -1;
};

class VideoCanvas final : public QWidget {
    Q_OBJECT

public:
    static void configureGraphics(); // Call before constructing QApplication.
    explicit VideoCanvas(QWidget *parent = nullptr);
    ~VideoCanvas() override;

    void tracePosition(int projectFrame, int direction);
    void setSources(std::vector<CanvasSource> sources, int projectFrame = 0, int direction = 0);
    bool awaitingVideoPresentation() const;
    void setAnnotations(const Annotations &annotations);
    void setAnnotationFrame(std::optional<int> frame);
    void setPencilTool(PencilTool tool);
    PencilTool pencilTool() const;
    bool marqueeActive() const;
    QSizeF pencilReferenceSize() const;
    QTransform referenceToImage(QSize imageSize) const;
    bool gestureActive() const;
    bool pencilGestureActive() const;
    bool editingText() const;
    void finishTextEdit(bool commit = true);
    bool hasAnnotationSelection() const;
    void clearAnnotationSelection();
    QImage captureFrame(bool drawPencil);
    QJsonObject pencilMetadata(QSize imageSize, bool includeStrokes) const;
    void setTool(ViewportTool tool);
    ViewportTool tool() const;
    void setSelectedSource(int projectIndex);
    void setIsolatedSource(int projectIndex); // -1 restores the comparison, preserving cell layout.
    int isolatedSource() const;
    bool fitSelectedSource();
    void setZoomKeyDown(bool held);
    bool zoomKeyDown() const;
    void setTransformMode(TransformMode mode);
    TransformMode transformMode() const;
    void togglePivotEdit();
    bool pivotEditing() const;
    void setSourceTransform(int projectIndex, const ClipTransform &transform);
    void setMode(CompareMode mode);
    void setMix(double mix);
    // Zero fits the cell. Positive values are backing pixels per source pixel.
    void setZoom(double factor);
    double zoom() const;
    GraphicsInfo graphicsInfo() const;
    void pressPanKey();
    bool panKeyDown() const;
    bool releasePanKey(); // True for a tap without a canvas gesture.
    CompareMode mode() const;
    double mix() const;

signals:
    void graphicsInfoChanged();
    void scrubStarted();
    void scrubOffsetChanged(int framesFromPress);
    void pencilPressed();
    void textPlaced(int frame, const QSizeF &referenceSize, const PencilText &note);
    void strokeFinished(int frame, const QSizeF &referenceSize, const PencilStroke &stroke);
    void annotationEraseRequested(int frame, int index);
    void annotationSelectionChanged(int count);
    void annotationsTransformed(int frame, const QVector<int> &indices, const PencilMarks &replacements);
    void sourcePicked(int projectIndex);
    void sourceTransformChanged(int projectIndex, const ClipTransform &transform);
    void mixChanged(double mix);
    void zoomChanged(double factor);

protected:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;

private:
    struct Impl;
    std::unique_ptr<Impl> d;
    void drawRaster(QPainter &p);
    void cancelGesture();
    void beginTextEdit(QPointF point, bool allowCreate);
    void setAnnotationSelection(QVector<int> indices);
    void commitMarquee();
    bool beginAnnotationTransform(QPointF point, bool toggle);
    void commitAnnotationTransform();
    void updateGesture(QPointF point);
    void updateHoverCursor(QPointF point, Qt::KeyboardModifiers modifiers);
    void updateMixFromMouse(double x);
    void repaintSurfaces(bool geometryChanged);
    void switchToSoftware(const QString &reason);
};

} // namespace fv
