#pragma once

#include <QRectF>
#include <QString>
#include <QWidget>

#include <memory>
#include <vector>

namespace fv {

struct VideoFrame;

enum class CompareMode { Single, Tiles, Wipe, Overlay };

struct CanvasSource {
    QString label;
    std::shared_ptr<const VideoFrame> frame;
    // Normalized top-left coordinates in the original, unrotated image.
    QRectF crop{0.0, 0.0, 1.0, 1.0};
};

class VideoCanvas final : public QWidget {
    Q_OBJECT

public:
    static void configureGraphics(); // Call before constructing QApplication.
    explicit VideoCanvas(QWidget *parent = nullptr);
    ~VideoCanvas() override;

    void setSources(std::vector<CanvasSource> sources);
    void setMode(CompareMode mode);
    void setMix(double mix);
    // Zero fits the cell. Positive values are backing pixels per source pixel.
    void setZoom(double factor);
    double zoom() const;
    CompareMode mode() const;
    double mix() const;

signals:
    void mixChanged(double mix);
    void zoomChanged(double factor);

protected:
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
    void updateMixFromMouse(double x);
    void repaintSurfaces(bool geometryChanged);
    void switchToSoftware();
};

} // namespace fv
