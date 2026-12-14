#include "VideoCanvas.h"
#include "FrameTrace.h"
#include "InlineTextEditor.h"

#include "app/ThemeColors.h"
#include "media/VideoSource.h"

#include <QGuiApplication>
#include <QJsonArray>
#include <QLineF>
#include <QLoggingCategory>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLWidget>
#include <QPainter>
#include <QPolygonF>
#include <QScopedValueRollback>
#include <QStyleHints>
#include <QSurfaceFormat>
#include <QTimer>
#include <QVector4D>
#include <QWindow>

extern "C" {
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <iterator>
#include <limits>
#include <numbers>
#include <utility>

namespace fv {
namespace {
Q_LOGGING_CATEGORY(renderLog, "frameviewer.renderer")

const QColor background(15, 17, 20);
const QRectF unitRect(0.0, 0.0, 1.0, 1.0);

struct Layer {
    size_t source;
    QRectF cell;
    QRectF clip;
    float opacity;
};

struct PencilGesture {
    int frame;
    QSizeF referenceSize;
    PencilStroke stroke;
};

struct TextGesture {
    int frame;
    int index; // -1 while creating a new annotation.
    QSizeF referenceSize;
    PencilText note;
};

struct MarkSelection {
    QVector<int> indices; // Sorted in paint order, scoped to the displayed frame.
    QVector<QRectF> bounds;
    QPointF center; // All geometry stays in annotation reference pixels.
    QTransform preview;
    double angle = 0.;
};

struct CanvasScene {
    std::vector<CanvasSource> sources;
    quint64 videoRevision = 0, displayedRevision = 0;
    int projectFrame = 0, direction = 0;
    FrameTrace trace;
    PaintStamp stamp() const { return {videoRevision, projectFrame, direction}; }
    ViewportTool tool = ViewportTool::Scrub;
    int selected = -1, isolated = -1;
    TransformMode transformMode = TransformMode::Move;
    bool editingPivot = false;
    double cameraScale = 1.;
    QSizeF cameraExtent(QSize viewport) const { return QSizeF(viewport) * cameraScale; }
    CompareMode mode = CompareMode::Single;
    double mix = 0.5;
    double zoom = 0.0;
    QPointF pan; // Inspection pan within each layout cell.
    QPointF canvasOffset; // Space-drag moves the entire composition.
    Annotations annotations;
    std::optional<int> annotationFrame;
    std::optional<PencilGesture> drawing;
    std::optional<TextGesture> textEdit;
    MarkSelection markSelection;
    PencilTool pencilTool = PencilTool::Draw;
    std::optional<QRectF> marquee;
    bool drawHandles = true;
    bool drawPencil = true;

    QTransform pencilTransform(QSizeF reference, QSize viewport) const {
        if (reference.isEmpty() || viewport.isEmpty()) return {};
        const double scale = cameraScale * std::min(viewport.width() / reference.width(),
                                      viewport.height() / reference.height());
        const QPointF origin = canvasOffset + QPointF((viewport.width() * cameraScale - reference.width() * scale) / 2,
                                                       (viewport.height() * cameraScale - reference.height() * scale) / 2);
        return QTransform(scale, 0, 0, scale, origin.x(), origin.y());
    }

    std::vector<Layer> layers(QSize size) const {
        if (sources.empty() || size.isEmpty()) return {};
        const QRectF area(canvasOffset, cameraExtent(size));
        const QRectF viewport(QPointF(), QSizeF{size});
        if (isolated >= 0 && (mode != CompareMode::Tiles || sources.size() == 1)) {
            for (size_t i = 0; i < sources.size(); ++i)
                if (sources[i].projectIndex == isolated) return {{i, area, viewport, 1.f}};
            return {};
        }
        if (mode == CompareMode::Single || sources.size() == 1)
            return {{0, area, viewport, 1.f}};
        if (mode == CompareMode::Overlay)
            return {{0, area, viewport, 1.f}, {1, area, viewport, float(mix)}};
        if (mode == CompareMode::Wipe) {
            const double split = std::clamp(area.left() + area.width() * mix, 0., viewport.width());
            return {{0, area, QRectF(0, 0, split, viewport.height()), 1.f},
                    {1, area, QRectF(split, 0, viewport.width() - split, viewport.height()), 1.f}};
        }
        const size_t columns = size_t(std::ceil(std::sqrt(double(sources.size()))));
        const size_t rows = (sources.size() + columns - 1) / columns;
        const double cellWidth = (area.width() - double(columns - 1) * cameraScale) / double(columns);
        const double cellHeight = (area.height() - double(rows - 1) * cameraScale) / double(rows);
        std::vector<Layer> result;
        result.reserve(sources.size());
        for (size_t i = 0; i < sources.size(); ++i) {
            if (isolated >= 0 && sources[i].projectIndex != isolated) continue;
            const auto row = i / columns;
            const auto rowLength = std::min(columns, sources.size() - row * columns);
            const double offset = double(columns - rowLength) * (cellWidth + cameraScale) * 0.5;
            QRectF cell(area.left() + offset + double(i % columns) * (cellWidth + cameraScale),
                        area.top() + double(row) * (cellHeight + cameraScale), cellWidth, cellHeight);
            // Unmodified tiles clip inspection zoom to their cell. A placed tile
            // can extend anywhere on the canvas and overlaps in source order.
            const QRectF clip = sources[i].transform.hasPlacement() ? viewport : cell.intersected(viewport);
            result.push_back({i, cell, clip, 1.f});
        }
        return result;
    }
};

int quarterTurns(const VideoFrame &frame) {
    return ((int(std::lround(frame.rotation / 90.0)) % 4) + 4) % 4;
}

QRectF imageBounds(const VideoFrame &frame, const QRectF &crop, const QRectF &cell,
                   const CanvasScene &scene, qreal backingScale) {
    const double sar = frame.pixelAspect > 0 ? frame.pixelAspect : 1.0;
    QSizeF image(frame.width * crop.width() * sar, frame.height * crop.height());
    if (quarterTurns(frame) % 2) image.transpose();
    if (image.isEmpty() || cell.isEmpty()) return {};
    if (scene.zoom > 0) image *= scene.zoom * scene.cameraScale / backingScale;
    else image.scale(cell.size(), Qt::KeepAspectRatio);
    QPointF origin = cell.center() + scene.pan * scene.cameraScale - QPointF(image.width() / 2, image.height() / 2);
    if (scene.zoom > 0) {
        // Keep source texels on backing-pixel centers at 1:1, including when
        // an odd-sized tile or Retina scaling puts its center between pixels.
        origin = {std::round(origin.x() * backingScale) / backingScale,
                  std::round(origin.y() * backingScale) / backingScale};
    }
    return {origin, image};
}

// Maps the displayed image's unit square (after file rotation and crop) into
// logical canvas coordinates. GPU rendering, software rendering and hit tests
// all use this mapping, including the backing-pixel alignment for 1:1 zoom.
QTransform imageTransform(const QRectF &box, const ClipTransform &placement, QSizeF viewport) {
    const QPointF center = box.center() + QPointF(placement.translation.x() * viewport.width(),
                                                  placement.translation.y() * viewport.height());
    QTransform transform;
    const auto anchor = center + placement.pivotAnchor * box.width();
    transform.translate(anchor.x(), anchor.y());
    transform.rotate(placement.rotation);
    transform.scale(placement.scale, placement.scale);
    transform.translate(-placement.pivot.x() * box.width(), -placement.pivot.y() * box.width());
    transform.scale(box.width(), box.height());
    transform.translate(-0.5, -0.5);
    return transform;
}

QPolygonF layerPolygon(const CanvasScene &scene, const Layer &layer, QSize size, qreal backingScale) {
    const auto &source = scene.sources[layer.source];
    if (!source.frame) return {};
    const auto box = imageBounds(*source.frame, source.crop, layer.cell, scene, backingScale);
    if (box.isEmpty()) return {};
    const auto transform = imageTransform(box, source.transform, scene.cameraExtent(size));
    return {transform.map(QPointF(0, 0)), transform.map(QPointF(1, 0)),
            transform.map(QPointF(1, 1)), transform.map(QPointF(0, 1))};
}

struct TextureFrame {
    std::weak_ptr<const VideoFrame> uploaded;
    std::array<GLuint, 3> textures{};
    std::array<QSize, 3> sizes{};
    std::array<int, 3> components{};
};

class GpuSurface final : public QOpenGLWidget, protected QOpenGLExtraFunctions {
public:
    GpuSurface(CanvasScene &scene, std::function<void(const QString &)> fallback, VideoCanvas *parent)
        : QOpenGLWidget(parent), scene_(scene), fallback_(std::move(fallback)), canvas_(parent) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setFocusPolicy(Qt::NoFocus);
#ifdef Q_OS_WIN
        // We clear the entire target ourselves, after the compositor's read fence.
        setUpdateBehavior(QOpenGLWidget::PartialUpdate);
#else
        setUpdateBehavior(QOpenGLWidget::NoPartialUpdate);
#endif
        connect(this, &QOpenGLWidget::aboutToCompose, this, [this] {
            composing_ = drawn_;
#ifdef Q_OS_WIN
            if (!paintPending_) return;
            // Qt hands this shared FBO to a second WGL context. glFlush only
            // submits the producer's draw, and some Windows drivers still
            // sample its previous contents. Finish once per new paint.
            makeCurrent();
            if (QOpenGLContext::currentContext() == context())
                glFinish();
            paintPending_ = false;
#endif
        });
        connect(this, &QOpenGLWidget::frameSwapped, this, [this] {
#ifdef Q_OS_WIN
            fenceCompositorRead();
#endif
            // Acknowledge the picture handed to this composition. A UI-only swap or
            // a later paint is not evidence that a newer picture reached this swap.
            scene_.displayedRevision = composing_.revision;
            scene_.trace.record("qt_swap", composing_);
        });
    }

    ~GpuSurface() override { releaseResources(); }
    GraphicsInfo graphicsInfo() const { return info_; }

protected:
    void initializeGL() override {
        initializeOpenGLFunctions();
        cleanupConnection_ = connect(context(), &QOpenGLContext::aboutToBeDestroyed, this, [this] {
            releaseResources();
            info_ = {};
            emit canvas_->graphicsInfoChanged();
        }, Qt::DirectConnection);
        static const char *vertexBody = R"(
            uniform vec2 origin;
            uniform vec4 axes;
            uniform vec4 crop;
            uniform int turns;
            out vec2 uv;
            void main() {
                vec2 p = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
                gl_Position = vec4(origin + p.x * axes.xy + p.y * axes.zw, 0.0, 1.0);
                vec2 t = p;
                if (turns == 1) t = vec2(p.y, 1.0 - p.x);
                if (turns == 2) t = 1.0 - p;
                if (turns == 3) t = vec2(1.0 - p.y, p.x);
                uv = crop.xy + t * crop.zw;
            }
        )";
        static const char *fragmentBody = R"(
            uniform sampler2D plane0;
            uniform sampler2D plane1;
            uniform sampler2D plane2;
            uniform int layoutId;
            uniform vec4 coefficients;
            uniform vec3 yuvScale;
            uniform float opacity;
            in vec2 uv;
            out vec4 fragment;
            void main() {
                vec3 rgb;
                float alpha = opacity;
                if (layoutId == 2) {
                    vec4 rgba = texture(plane0, uv);
                    rgb = rgba.rgb;
                    alpha *= rgba.a;
                } else {
                    float y = (texture(plane0, uv).r - yuvScale.x) * yuvScale.y;
                    vec2 chroma = texture(plane1, uv).rg;
                    if (layoutId == 0) chroma.y = texture(plane2, uv).r;
                    chroma = (chroma - 128.0 / 255.0) * yuvScale.z;
                    rgb = vec3(y + coefficients.x * chroma.y,
                               y + dot(coefficients.yz, chroma),
                               y + coefficients.w * chroma.x);
                }
                fragment = vec4(clamp(rgb, 0.0, 1.0), alpha);
            }
        )";
        const QByteArray glsl = context()->isOpenGLES() ?
            QByteArray("#version 300 es\nprecision highp float;\nprecision highp int;\n") :
            QByteArray("#version 150\n");
        program_ = std::make_unique<QOpenGLShaderProgram>();
        if (!program_->addShaderFromSourceCode(QOpenGLShader::Vertex, glsl + vertexBody) ||
            !program_->addShaderFromSourceCode(QOpenGLShader::Fragment, glsl + fragmentBody) ||
            !program_->link() || !program_->bind()) {
            qCWarning(renderLog) << "Video shader compilation or bind failed:" << program_->log();
            QTimer::singleShot(0, this, [this] { fallback_("OpenGL 视频着色器初始化失败"); });
            return;
        }
        glGenVertexArrays(1, &vao_);
        if (!vao_) {
            QTimer::singleShot(0, this, [this] { fallback_("OpenGL 顶点数组初始化失败"); });
            return;
        }
        program_->setUniformValue("plane0", 0);
        program_->setUniformValue("plane1", 1);
        program_->setUniformValue("plane2", 2);
        origin_ = program_->uniformLocation("origin");
        axes_ = program_->uniformLocation("axes");
        crop_ = program_->uniformLocation("crop");
        turns_ = program_->uniformLocation("turns");
        layoutId_ = program_->uniformLocation("layoutId");
        coefficients_ = program_->uniformLocation("coefficients");
        yuvScale_ = program_->uniformLocation("yuvScale");
        opacity_ = program_->uniformLocation("opacity");
        program_->release();
        const auto driverString = [this](GLenum name) {
            const auto *value = glGetString(name);
            return value ? QString::fromUtf8(reinterpret_cast<const char *>(value)) : QString{};
        };
        info_ = {GraphicsBackend::OpenGL, driverString(GL_VENDOR), driverString(GL_RENDERER),
                 driverString(GL_VERSION), {}};
        if (scene_.trace.enabled())
            scene_.trace.record("backend", scene_.stamp(), nullptr,
                                "OpenGL / " + info_.vendor + " / " + info_.renderer + " / " + info_.version);
        emit canvas_->graphicsInfoChanged();
    }

    void paintGL() override {
#ifdef Q_OS_WIN
        if (compositorRead_) {
            // GPU-side wait. Do not overwrite the FBO while the previous
            // top-level window draw is still sampling it.
            glWaitSync(compositorRead_, 0, GL_TIMEOUT_IGNORED);
            glDeleteSync(compositorRead_);
            compositorRead_ = nullptr;
        }
#endif
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glClearColor(background.redF(), background.greenF(), background.blueF(), 1.f);
        glClear(GL_COLOR_BUFFER_BIT);
        if (!vao_ || !program_->bind() || width() < 1 || height() < 1) return;

        const qreal scale = devicePixelRatioF();
        const int pixelHeight = qRound(height() * scale);
        glViewport(0, 0, qRound(width() * scale), pixelHeight);
        glBindVertexArray(vao_);
        glEnable(GL_SCISSOR_TEST);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

        const auto layers = scene_.layers(size());
        while (frames_.size() > scene_.sources.size()) {
            glDeleteTextures(3, frames_.back().textures.data());
            frames_.pop_back();
        }
        frames_.resize(scene_.sources.size());
        for (const auto &layer : layers) {
            const auto &source = scene_.sources[layer.source];
            if (!source.frame || layer.opacity <= 0 || layer.clip.isEmpty()) continue;
            const auto &frame = *source.frame;
            const QRectF box = imageBounds(frame, source.crop, layer.cell, scene_, scale);
            if (box.isEmpty()) continue;

            auto &slot = frames_[layer.source];
            if (slot.uploaded.lock() != source.frame) {
                upload(slot, frame);
                slot.uploaded = source.frame;
                scene_.trace.record("gl_upload", scene_.stamp(), &source);
            }
            const int planes = planeCount(frame.layout);
            for (int p = 0; p < 3; ++p) {
                // The shader declares three samplers even for packed RGBA or NV12.
                glActiveTexture(GL_TEXTURE0 + p);
                glBindTexture(GL_TEXTURE_2D, slot.textures[std::min(p, planes - 1)]);
            }

            const int x0 = qRound(layer.clip.left() * scale);
            const int x1 = qRound(layer.clip.right() * scale);
            const int y0 = qRound(layer.clip.top() * scale);
            const int y1 = qRound(layer.clip.bottom() * scale);
            glScissor(x0, pixelHeight - y1, x1 - x0, y1 - y0);
            if (layer.opacity < 1.f || frame.hasAlpha) glEnable(GL_BLEND); else glDisable(GL_BLEND);
            const auto transform = imageTransform(box, source.transform, scene_.cameraExtent(size()));
            const double toGlX = 2.0 / width(), toGlY = -2.0 / height();
            program_->setUniformValue(origin_, QVector2D(transform.dx() * toGlX - 1,
                                                         transform.dy() * toGlY + 1));
            program_->setUniformValue(axes_, QVector4D(transform.m11() * toGlX, transform.m12() * toGlY,
                                                        transform.m21() * toGlX, transform.m22() * toGlY));
            const auto &c = source.crop;
            program_->setUniformValue(crop_, QVector4D(c.x(), c.y(), c.width(), c.height()));
            program_->setUniformValue(turns_, quarterTurns(frame));
            program_->setUniformValue(opacity_, layer.opacity);
            program_->setUniformValue(layoutId_, frame.layout == PixelLayout::Rgba ? 2 :
                                                 frame.layout == PixelLayout::Nv12 ? 1 : 0);
            if (frame.layout != PixelLayout::Rgba) setColorConversion(frame);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        }
        glActiveTexture(GL_TEXTURE0);
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
        glBindVertexArray(0);
        program_->release();
        drawn_ = scene_.stamp();
        scene_.trace.record("gl_paint", drawn_);
#ifdef Q_OS_WIN
        paintPending_ = true;
#endif
    }

private:
#ifdef Q_OS_WIN
    void fenceCompositorRead() {
        auto *consumer = QOpenGLContext::currentContext();
        if (!consumer || !context() || consumer == context() || !QOpenGLContext::areSharing(consumer, context()))
            return;
        auto *gl = consumer->extraFunctions();
        if (!consumer->getProcAddress("glFenceSync")) {
            gl->glFinish();
            return;
        }
        if (compositorRead_) gl->glDeleteSync(compositorRead_);
        compositorRead_ = gl->glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        if (compositorRead_) gl->glFlush();
        else gl->glFinish();
    }
    GLsync compositorRead_ = nullptr;
    bool paintPending_ = false;
#endif
    static int planeCount(PixelLayout layout) {
        if (layout == PixelLayout::Rgba) return 1;
        return layout == PixelLayout::Nv12 ? 2 : 3;
    }

    void upload(TextureFrame &slot, const VideoFrame &frame) {
        if (!slot.textures[0]) glGenTextures(3, slot.textures.data());
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        for (int p = 0; p < planeCount(frame.layout); ++p) {
            const int w = p == 0 ? frame.width : (frame.width + 1) / 2;
            const int h = p == 0 ? frame.height : (frame.height + 1) / 2;
            const int channels = frame.layout == PixelLayout::Rgba ? 4 :
                                 frame.layout == PixelLayout::Nv12 && p == 1 ? 2 : 1;
            const GLenum format = channels == 4 ? GL_RGBA : channels == 2 ? GL_RG : GL_RED;
            const GLint internal = channels == 4 ? GL_RGBA8 : channels == 2 ? GL_RG8 : GL_R8;
            glActiveTexture(GL_TEXTURE0 + p);
            glBindTexture(GL_TEXTURE_2D, slot.textures[p]);
            if (slot.sizes[p] != QSize(w, h) || slot.components[p] != channels) {
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glTexImage2D(GL_TEXTURE_2D, 0, internal, w, h, 0, format, GL_UNSIGNED_BYTE, nullptr);
                slot.sizes[p] = QSize(w, h);
                slot.components[p] = channels;
            }
            if (frame.stride[p] % channels == 0) {
                glPixelStorei(GL_UNPACK_ROW_LENGTH, frame.stride[p] / channels);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, format, GL_UNSIGNED_BYTE, frame.data[p]);
            } else {
                glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                for (int y = 0; y < h; ++y)
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y, w, 1, format, GL_UNSIGNED_BYTE,
                                    frame.data[p] + ptrdiff_t(y) * frame.stride[p]);
            }
        }
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    }

    void setColorConversion(const VideoFrame &frame) {
        float kr = 0.2126f, kb = 0.0722f;
        if (frame.matrix == YuvMatrix::Bt601) { kr = 0.299f; kb = 0.114f; }
        if (frame.matrix == YuvMatrix::Bt2020) { kr = 0.2627f; kb = 0.0593f; }
        const float kg = 1.f - kr - kb;
        program_->setUniformValue(coefficients_, QVector4D(2.f * (1.f - kr),
                                  -2.f * kb * (1.f - kb) / kg, -2.f * kr * (1.f - kr) / kg,
                                  2.f * (1.f - kb)));
        program_->setUniformValue(yuvScale_, frame.fullRange ? QVector3D(0, 1, 1) :
                                  QVector3D(16.f / 255.f, 255.f / 219.f, 255.f / 224.f));
    }

    void releaseResources() {
        disconnect(cleanupConnection_);
        const bool valid = context() && context()->isValid();
        if (valid) makeCurrent();
#ifdef Q_OS_WIN
        if (compositorRead_ && valid) glDeleteSync(compositorRead_);
        compositorRead_ = nullptr;
        paintPending_ = false;
#endif
        if (!valid) return;
        for (auto &slot : frames_) glDeleteTextures(3, slot.textures.data());
        frames_.clear();
        if (vao_) glDeleteVertexArrays(1, &vao_);
        vao_ = 0;
        program_.reset();
        doneCurrent();
    }

    CanvasScene &scene_;
    std::function<void(const QString &)> fallback_;
    VideoCanvas *canvas_;
    GraphicsInfo info_;
    std::unique_ptr<QOpenGLShaderProgram> program_;
    std::vector<TextureFrame> frames_;
    PaintStamp drawn_, composing_;
    GLuint vao_ = 0;
    int origin_, axes_, crop_, turns_, layoutId_, coefficients_, yuvScale_, opacity_;
    QMetaObject::Connection cleanupConnection_;
};

class RasterFrame {
public:
    const QImage &image(const std::shared_ptr<const VideoFrame> &frame) {
        if (last_ == frame) return image_;
        last_ = frame;
        image_ = {};
        if (!frame) return image_;
        const int w = frame->width, h = frame->height;
        if (frame->layout == PixelLayout::Rgba) {
            image_ = QImage(frame->data[0], w, h, frame->stride[0],
                            frame->hasAlpha ? QImage::Format_RGBA8888 : QImage::Format_RGBX8888);
            return image_;
        }
        const auto pixelFormat = frame->layout == PixelLayout::Nv12 ? AV_PIX_FMT_NV12 : AV_PIX_FMT_YUV420P;
        sws_.reset(sws_getCachedContext(sws_.release(), w, h, pixelFormat, w, h, AV_PIX_FMT_RGBA,
                                        SWS_BILINEAR, nullptr, nullptr, nullptr));
        if (!sws_) return image_;
        const int matrix = frame->matrix == YuvMatrix::Bt601 ? SWS_CS_ITU601 :
                           frame->matrix == YuvMatrix::Bt2020 ? SWS_CS_BT2020 : SWS_CS_ITU709;
        const int *coeff = sws_getCoefficients(matrix);
        sws_setColorspaceDetails(sws_.get(), coeff, frame->fullRange, coeff, 1, 0, 1 << 16, 1 << 16);

        const int paddedWidth = (w + 15) / 16 * 16;
        if (buffer_.size() != QSize(paddedWidth, h))
            buffer_ = QImage(paddedWidth, h, QImage::Format_RGBX8888);
        if (buffer_.isNull()) return image_;
        uint8_t *output[4] = {buffer_.bits(), nullptr, nullptr, nullptr};
        int outputStride[4] = {int(buffer_.bytesPerLine()), 0, 0, 0};
        const uint8_t *input[4] = {frame->data[0], frame->data[1], frame->data[2], nullptr};
        int inputStride[4] = {frame->stride[0], frame->stride[1], frame->stride[2], 0};
        if (sws_scale(sws_.get(), input, inputStride, 0, h, output, outputStride) == h)
            image_ = QImage(buffer_.constBits(), w, h, buffer_.bytesPerLine(), QImage::Format_RGBX8888);
        return image_;
    }

private:
    std::shared_ptr<const VideoFrame> last_;
    std::unique_ptr<SwsContext, decltype(&sws_freeContext)> sws_{nullptr, sws_freeContext};
    QImage buffer_;
    QImage image_;
};

enum class Drag { None, Scrub, Pencil, Erase, Marquee, MarkMove, MarkRotate, Pan, CanvasPan, CameraZoom, Wipe, Select, Move, MoveX, MoveY,
                  Scale, Rotate, PivotMove, PivotMoveX, PivotMoveY, PivotRotate };

bool controlPan(Qt::KeyboardModifiers modifiers) {
#ifdef Q_OS_MACOS
    // Qt maps the physical Control key to Meta on macOS.
    return modifiers.testFlag(Qt::MetaModifier) || modifiers.testFlag(Qt::ControlModifier);
#else
    return modifiers.testFlag(Qt::ControlModifier);
#endif
}

QRectF wipeGrip(const CanvasScene &scene, QSize size) {
    if (scene.isolated >= 0 || scene.mode != CompareMode::Wipe || scene.sources.size() < 2) return {};
    const auto extent = scene.cameraExtent(size);
    return QRectF(extent.width() * scene.mix - 8, extent.height() / 2.0 - 14, 16, 28).translated(scene.canvasOffset);
}

struct Pick {
    int projectIndex = -1;
    ClipTransform transform;
    QPointF center, imageX, imageY, axisX, axisY;
    double imageWidth = 1.;
    Drag action = Drag::Move;
    int next = -1;
};

constexpr double shaft = 54., ring = 38.;

Pick gizmo(const CanvasSource &source, const QPolygonF &corners) {
    Pick hit;
    hit.projectIndex = source.projectIndex;
    hit.transform = source.transform;
    const auto vx = corners[1] - corners[0];
    hit.imageWidth = std::max(1.e-8, std::hypot(vx.x(), vx.y()));
    hit.imageX = vx / hit.imageWidth;
    hit.imageY = {-hit.imageX.y(), hit.imageX.x()};
    const auto p = hit.transform.pivot;
    hit.center = (corners[0] + corners[2]) / 2. + hit.imageWidth * (p.x() * hit.imageX + p.y() * hit.imageY);
    const double a = hit.transform.pivotAngle * std::numbers::pi / 180.;
    hit.axisX = std::cos(a) * hit.imageX + std::sin(a) * hit.imageY;
    hit.axisY = {-hit.axisX.y(), hit.axisX.x()};
    return hit;
}

std::optional<Drag> handleAt(const CanvasScene &scene, const Pick &hit, QPointF point) {
    const auto v = point - hit.center;
    const auto x = QPointF::dotProduct(v, hit.axisX), y = QPointF::dotProduct(v, hit.axisY);
    const auto r = std::hypot(x, y);
    if (scene.editingPivot || scene.transformMode == TransformMode::Move) {
        if (r <= 8.) return scene.editingPivot ? Drag::PivotMove : Drag::Move;
        if (x >= 8. && x <= shaft + 6. && std::abs(y) <= 6.) return scene.editingPivot ? Drag::PivotMoveX : Drag::MoveX;
        if (y >= 8. && y <= shaft + 6. && std::abs(x) <= 6.) return scene.editingPivot ? Drag::PivotMoveY : Drag::MoveY;
    }
    if (scene.editingPivot || scene.transformMode == TransformMode::Rotate) {
        if (std::abs(r - ring) <= 6.) return scene.editingPivot ? Drag::PivotRotate : Drag::Rotate;
    }
    if (!scene.editingPivot && scene.transformMode == TransformMode::Scale &&
        (r <= 8. || (x >= 0 && x <= shaft + 6. && std::abs(y) <= 7.))) return Drag::Scale;
    return {};
}

Pick pickSource(const CanvasScene &scene, QSize size, qreal ratio, QPointF point) {
    std::vector<Pick> hits;
    const auto layers = scene.layers(size);
    for (auto layer = layers.rbegin(); layer != layers.rend(); ++layer) {
        const auto &source = scene.sources[layer->source];
        if (source.projectIndex < 0 || layer->opacity <= 0) continue;
        const auto corners = layerPolygon(scene, *layer, size, ratio);
        if (corners.isEmpty()) continue;
        auto hit = gizmo(source, corners);
        if (source.projectIndex == scene.selected) {
            // A custom pivot can lie beyond the picture or outside a tile.
            if (auto action = handleAt(scene, hit, point)) {
                hit.action = *action;
                return hit;
            }
        }
        if (!layer->clip.contains(point) || !corners.containsPoint(point, Qt::OddEvenFill)) continue;
        if (scene.editingPivot) hit.action = source.projectIndex == scene.selected ? Drag::PivotMove : Drag::Select;
        else if (scene.transformMode == TransformMode::Rotate) hit.action = Drag::Rotate;
        else if (scene.transformMode == TransformMode::Scale) hit.action = Drag::Scale;
        hits.push_back(hit);
    }
    if (hits.empty()) return {};
    for (size_t i = 0; i < hits.size(); ++i) {
        if (hits[i].projectIndex == scene.selected) {
            if (hits.size() > 1) hits[i].next = hits[(i + 1) % hits.size()].projectIndex;
            return hits[i];
        }
    }
    return hits.front();
}

void drawSelection(QPainter &p, const CanvasScene &scene, const CanvasSource &source,
                   const QPolygonF &corners, const QRectF &clip) {
    if (corners.isEmpty()) return;
    const auto hit = gizmo(source, corners);
    p.save();
    p.setBrush(Qt::NoBrush);
    p.save();
    p.setClipRect(clip);
    p.setPen(QPen(QColor(20, 20, 20, 190), 2.5));
    p.drawPolygon(corners);
    p.setPen(QPen(theme::wash, 1.0));
    p.drawPolygon(corners);
    p.restore();
    p.translate(hit.center);
    p.rotate(source.transform.rotation + source.transform.pivotAngle);
    const QColor xColor(255, 135, 106), yColor(128, 223, 157), active(255, 217, 116);
    const bool move = scene.editingPivot || scene.transformMode == TransformMode::Move;
    const bool rotate = scene.editingPivot || scene.transformMode == TransformMode::Rotate;
    // Outline for visibility on bright and dark footage.
    for (bool shadow : {true, false}) {
        const QColor edge(26, 24, 23);
        auto ink = [&](QColor c) { return shadow ? edge : c; };
        auto pen = [&](QColor c) { p.setPen(QPen(ink(c), shadow ? 4.5 : 2., Qt::SolidLine, Qt::RoundCap)); };
        if (rotate) {
            pen(active); p.setBrush(Qt::NoBrush); p.drawEllipse(QPointF(), ring, ring);
        }
        if (move) {
            for (int axis = 0; axis < 2; ++axis) {
                p.save();
                p.rotate(90 * axis);
                auto c = axis ? yColor : xColor;
                pen(c); p.setBrush(ink(c));
                p.drawLine(QPointF(0, 0), QPointF(shaft - 7, 0));
                p.drawPolygon(QPolygonF{{shaft, 0}, {shaft - 9, -4}, {shaft - 9, 4}});
                p.restore();
            }
        } else if (!rotate) {
            pen(active); p.setBrush(ink(active));
            p.drawLine(QPointF(), QPointF(shaft, 0));
            p.drawRect(QRectF(shaft - 4, -4, 8, 8));
        }
        pen(active); p.setBrush(ink(scene.editingPivot ? active : QColor(250, 245, 235)));
        p.drawRect(QRectF(-3, -3, 6, 6));
    }
    if (scene.editingPivot) {
        p.rotate(-source.transform.rotation - source.transform.pivotAngle);
        const QRectF badge(-28, -ring - 22, 56, 15);
        p.setPen(Qt::NoPen); p.setBrush(QColor(36, 30, 24, 220));
        p.drawRoundedRect(badge, 3, 3);
        p.setPen(active); p.drawText(badge, Qt::AlignCenter, QStringLiteral("轴心 · D"));
    }
    p.restore();
}



void drawStroke(QPainter &p, const PencilStroke &stroke, QColor color) {
    p.setPen(QPen(color, stroke.width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    if (stroke.points.size() == 1)
        p.drawPoint(stroke.points.front());
    else
        p.drawPolyline(stroke.points.constData(), int(stroke.points.size()));
}

constexpr int pencilLayoutSize = 64;

QFont pencilTextFont() {
    QFont font = QGuiApplication::font();
    font.setPixelSize(pencilLayoutSize);
    return font;
}

QTransform textPlacement(const PencilText &note) {
    QTransform placement;
    placement.translate(note.position.x(), note.position.y());
    placement.rotate(note.rotation);
    placement.scale(note.fontSize / pencilLayoutSize, note.fontSize / pencilLayoutSize);
    return placement;
}

void drawPencilText(QPainter &p, const PencilText &note) {
    // A fixed-size logical font scaled by the painter preserves fractional sizes and
    // places multiline text consistently at the same reference-pixel top-left.
    p.save();
    const auto font = pencilTextFont();
    p.setFont(font);
    p.setPen(note.color);
    p.setWorldTransform(textPlacement(note), true);
    const QFontMetricsF metrics(font, p.device());
    qreal baseline = metrics.ascent();
    for (const auto &line : QStringView(note.text).split(u'\n')) {
        p.drawText(QPointF(0, baseline), line.toString());
        baseline += metrics.lineSpacing();
    }
    p.restore();
}

void drawMark(QPainter &p, const PencilMark &mark) {
    if (const auto *stroke = std::get_if<PencilStroke>(&mark)) drawStroke(p, *stroke, stroke->color);
    else drawPencilText(p, std::get<PencilText>(mark));
}

bool strokeHit(const PencilStroke &stroke, QPointF point, double slop) {
    if (stroke.points.isEmpty() || !stroke.color.alpha())
        return false;
    const double radius = stroke.width / 2 + slop;
    auto start = stroke.points.front();
    for (const auto &end : stroke.points) {
        const auto segment = end - start;
        const auto offset = point - start;
        const double lengthSquared = QPointF::dotProduct(segment, segment);
        const double along = lengthSquared > 0
            ? std::clamp(QPointF::dotProduct(offset, segment) / lengthSquared, 0., 1.) : 0.;
        const auto fromLine = offset - along * segment;
        if (QPointF::dotProduct(fromLine, fromLine) <= radius * radius)
            return true;
        start = end;
    }
    return false;
}

template <typename Visit>
bool visitTextBoxes(const PencilText &note, const QPaintDevice *device, Visit visit) {
    const QFontMetricsF metrics(pencilTextFont(), device);
    double baseline = metrics.ascent();
    for (const auto &line : QStringView(note.text).split(u'\n')) {
        const auto box = metrics.tightBoundingRect(line.toString()).translated(0, baseline);
        if (!box.isEmpty() && visit(box)) return true;
        baseline += metrics.lineSpacing();
    }
    return false;
}

bool textHit(const PencilText &note, QPointF point, double slop, const QPaintDevice *device) {
    if (note.fontSize <= 0 || !note.color.alpha()) return false;
    point = textPlacement(note).inverted().map(point);
    slop *= pencilLayoutSize / note.fontSize;
    return visitTextBoxes(note, device, [&](const QRectF &box) {
        return box.adjusted(-slop, -slop, slop, slop).contains(point);
    });
}

QRectF strokeBounds(const PencilStroke &stroke) {
    const auto r = stroke.width / 2.;
    return QPolygonF(stroke.points).boundingRect().adjusted(-r, -r, r, r);
}

QRectF markBounds(const PencilMark &mark, const QPaintDevice *device) {
    if (const auto *stroke = std::get_if<PencilStroke>(&mark)) return strokeBounds(*stroke);
    const auto &note = std::get<PencilText>(mark);
    const auto placement = textPlacement(note);
    QRectF result;
    visitTextBoxes(note, device, [&](const QRectF &box) {
        result |= placement.mapRect(box);
        return false;
    });
    return result;
}

int editableTextAt(const CanvasScene &scene, const QWidget &canvas, QPointF point) {
    if (!scene.annotationFrame || scene.annotations.referenceSize.isEmpty()) return -1;
    const auto marks = scene.annotations.frames.constFind(*scene.annotationFrame);
    if (marks == scene.annotations.frames.cend()) return -1;
    const auto toCanvas = scene.pencilTransform(scene.annotations.referenceSize, canvas.size());
    const QFontMetricsF metrics(pencilTextFont(), &canvas);
    // Test the whole multiline block (including gaps and the ends of short
    // lines), not individual glyphs. Overlapping text follows paint order.
    for (qsizetype i = marks->size(); i-- > 0;) {
        const auto *note = std::get_if<PencilText>(&marks->at(i));
        if (!note || !note->color.alpha()) continue;
        double width = 0, height = 0;
        for (auto line : QStringView(note->text).split(u'\n')) {
            width = qMax(width, metrics.horizontalAdvance(line.toString()));
            height += metrics.lineSpacing();
        }
        const auto layout = textPlacement(*note).mapRect(QRectF(0, 0, width, height));
        const auto box = toCanvas.mapRect(layout | markBounds(marks->at(i), &canvas));
        if (box.adjusted(-6, -6, 6, 6).contains(point)) return int(i);
    }
    return -1;
}

QVector<int> marksInMarquee(const CanvasScene &scene, const QWidget &viewport, const QRectF &box) {
    QVector<int> hits;
    if (!scene.annotationFrame || scene.annotations.referenceSize.isEmpty()) return hits;
    const auto marks = scene.annotations.frames.constFind(*scene.annotationFrame);
    if (marks == scene.annotations.frames.cend()) return hits;

    // Use inclusive device pixels, even for a one-pixel-wide sweep. Hit testing
    // only runs on release and never reads the underlying video.
    const auto dpr = viewport.devicePixelRatioF();
    const auto pixel = [dpr](QPointF p) { return QPoint(qFloor(p.x() * dpr), qFloor(p.y() * dpr)); };
    const auto area = QRect(pixel(box.topLeft()), pixel(box.bottomRight()))
                          .intersected(QRect(QPoint(), (QSizeF(viewport.size()) * dpr).toSize()));
    if (area.isEmpty()) return hits;
    const auto toPixels = scene.pencilTransform(scene.annotations.referenceSize, viewport.size()) *
                          QTransform::fromScale(dpr, dpr);
    for (qsizetype i = 0; i < marks->size(); ++i) {
        const auto &mark = marks->at(i);
        const auto bounds = toPixels.mapRect(markBounds(mark, &viewport)).adjusted(-1, -1, 1, 1);
        const auto overlap = bounds.intersected(QRectF(area)).toAlignedRect();
        if (overlap.isEmpty()) continue;
        // A large selection commonly encloses whole strokes. Avoid allocating
        // and clearing a viewport-sized mask per stroke in that case.
        if (const auto *stroke = std::get_if<PencilStroke>(&mark);
            stroke && !stroke->points.isEmpty() && stroke->color.alpha() == 255 &&
            stroke->width * toPixels.m11() >= 1. && QRectF(area).contains(bounds)) {
            hits.append(int(i));
            continue;
        }
        // A stroke can cross the box between samples, and a rotated text box
        // includes empty corners and whitespace. Test the actual rendered ink.
        QImage mask(overlap.size(), QImage::Format_Alpha8);
        if (mask.isNull()) continue;
        mask.fill(0);
        {
            QPainter painter(&mask);
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setWorldTransform(toPixels * QTransform::fromTranslate(-overlap.x(), -overlap.y()));
            drawMark(painter, mark);
        }
        for (int y = 0; y < mask.height(); ++y) {
            const auto *row = mask.constScanLine(y);
            if (std::any_of(row, row + mask.width(), [](uchar alpha) { return alpha != 0; })) {
                hits.append(int(i));
                break;
            }
        }
    }
    return hits;
}

QPointF updateMarkBounds(MarkSelection &selection, const PencilMarks &marks, const QPaintDevice *device) {
    selection.bounds.clear();
    QRectF combined;
    for (const int index : std::as_const(selection.indices)) {
        selection.bounds.append(markBounds(marks.at(index), device));
        combined |= selection.bounds.back();
    }
    return combined.center();
}

bool overMarkHandle(const CanvasScene &scene, QSize viewport, QPointF point) {
    const auto &selection = scene.markSelection;
    if (selection.indices.isEmpty()) return false;
    const auto toCanvas = scene.pencilTransform(scene.annotations.referenceSize, viewport);
    const double radius = QLineF(point, toCanvas.map(selection.center)).length();
    return radius <= 9. || (scene.transformMode == TransformMode::Rotate && std::abs(radius - ring) <= 6.);
}

void drawMarkHandles(QPainter &p, const CanvasScene &scene, QSize viewport) {
    const auto &selection = scene.markSelection;
    const auto toCanvas = selection.preview * scene.pencilTransform(scene.annotations.referenceSize, viewport);
    const double margin = 4. / std::hypot(toCanvas.m11(), toCanvas.m12());
    const QColor highlight(255, 217, 116);
    const QColor edge(25, 22, 24, 220);
    p.save();
    p.setBrush(Qt::NoBrush);
    for (const auto &box : selection.bounds) {
        const auto polygon = toCanvas.map(QPolygonF(box.adjusted(-margin, -margin, margin, margin)));
        p.setPen(QPen(edge, 2.5));
        p.drawPolygon(polygon);
        p.setPen(QPen(highlight, 1.25, Qt::DashLine));
        p.drawPolygon(polygon);
    }
    if (scene.tool == ViewportTool::Transform) {
        p.translate(toCanvas.map(selection.center));
        for (bool shadow : {true, false}) {
            p.setPen(QPen(shadow ? edge : highlight, shadow ? 4. : 1.7));
            if (scene.transformMode == TransformMode::Rotate) p.drawEllipse(QPointF(), ring, ring);
            p.drawLine(QPointF(-8, 0), QPointF(8, 0));
            p.drawLine(QPointF(0, -8), QPointF(0, 8));
        }
    }
    p.restore();
}

int annotationAt(const CanvasScene &scene, const QWidget &viewport, QPointF point) {
    if (!scene.annotationFrame || scene.annotations.referenceSize.isEmpty())
        return -1;
    // Only hit the displayed frame. Ghost layers are visible references.
    const auto marks = scene.annotations.frames.constFind(*scene.annotationFrame);
    if (marks == scene.annotations.frames.cend())
        return -1;
    const auto transform = scene.pencilTransform(scene.annotations.referenceSize, viewport.size());
    point = transform.inverted().map(point);
    const double slop = 5. / transform.m11();
    int markerHit = -1;
    for (qsizetype i = marks->size(); i-- > 0;) {
        const auto &mark = marks->at(i);
        const auto *stroke = std::get_if<PencilStroke>(&mark);
        // The marker layer sits below normal strokes and text, even when drawn last.
        if (stroke && stroke->marker) {
            if (markerHit < 0 && strokeHit(*stroke, point, slop)) markerHit = int(i);
            continue;
        }
        if (stroke ? strokeHit(*stroke, point, slop) : textHit(std::get<PencilText>(mark), point, slop, &viewport))
            return int(i);
    }
    return markerHit;
}

QVector<int> toggledMark(QVector<int> indices, int hit) {
    const auto pos = std::lower_bound(indices.begin(), indices.end(), hit);
    if (pos != indices.end() && *pos == hit) indices.erase(pos);
    else indices.insert(pos, hit);
    return indices;
}

template <typename Visit>
void visitPencilLayers(const CanvasScene &scene, Visit visit) {
    if (!scene.annotationFrame) return;
    const auto &notes = scene.annotations;
    const auto &settings = notes.settings;
    const qint64 frame = *scene.annotationFrame;
    const int before = settings.ghosting ? settings.before : 0;
    const int after = settings.ghosting ? settings.after : 0;
    auto first = notes.frames.lowerBound(int(std::max<qint64>(std::numeric_limits<int>::min(), frame - before)));
    auto end = notes.frames.upperBound(int(std::min<qint64>(std::numeric_limits<int>::max(), frame + after)));
    // Walk from both ends so we only visit annotated frames, painting the nearest last.
    while (first != end) {
        const auto last = std::prev(end);
        auto it = first;
        if (frame - first.key() >= last.key() - frame)
            ++first;
        else
            it = --end;
        const qint64 distance = std::abs(qint64(it.key()) - frame);
        const int range = it.key() < frame ? before : after;
        if (!it.value().isEmpty())
            visit(it.key(), settings.fade ? 1. - distance / (1. + range) : 1., it.value());
    }
}

// Composite all marker ink once, including ghosts and the unfinished stroke.
// This bounds opacity independently of how often the same pixel is painted.
void drawMarkers(QPainter &p, const CanvasScene &scene, QSize viewport, const QTransform &toCanvas) {
    struct Ink {
        const PencilStroke *stroke;
        double opacity;
        bool transforming;
    };
    const auto dpr = p.device()->devicePixelRatioF();
    const auto toPixels = toCanvas * QTransform::fromScale(dpr, dpr);
    const auto &selection = scene.markSelection;
    const auto preview = selection.preview * toPixels;
    const QRectF visible(QPointF(), QSizeF(viewport) * dpr);
    QVector<Ink> ink;
    QRect bounds;
    auto add = [&](const PencilStroke &stroke, double opacity, bool transforming) {
        const auto box = (transforming ? preview : toPixels).mapRect(strokeBounds(stroke));
        const auto area = box.adjusted(-1, -1, 1, 1).intersected(visible);
        if (area.isEmpty()) return;
        bounds |= area.toAlignedRect();
        ink.append({&stroke, opacity, transforming});
    };
    visitPencilLayers(scene, [&](int frame, double opacity, const PencilMarks &marks) {
        const bool moving = frame == *scene.annotationFrame && !selection.preview.isIdentity();
        for (qsizetype i = 0; i < marks.size(); ++i) {
            const auto *stroke = std::get_if<PencilStroke>(&marks.at(i));
            if (stroke && stroke->marker)
                add(*stroke, opacity, moving && std::binary_search(selection.indices.cbegin(), selection.indices.cend(), i));
        }
    });
    if (scene.drawing && scene.drawing->stroke.marker) add(scene.drawing->stroke, 1., false);
    if (ink.isEmpty()) return;

    // Only allocate the part of the viewport covered by visible marker strokes.
    QImage layer(bounds.size(), QImage::Format_ARGB32_Premultiplied);
    if (layer.isNull()) return;
    layer.fill(Qt::transparent);
    const auto origin = QTransform::fromTranslate(-bounds.x(), -bounds.y());
    {
        QPainter brush(&layer);
        brush.setRenderHint(QPainter::Antialiasing);
        for (const auto &item : std::as_const(ink)) {
            brush.setWorldTransform((item.transforming ? preview : toPixels) * origin);
            brush.setOpacity(item.opacity);
            auto color = item.stroke->color;
            color.setAlpha(255);
            drawStroke(brush, *item.stroke, color);
        }
    }
    layer.setDevicePixelRatio(dpr);
    p.save();
    p.setOpacity(PencilStroke::markerAlpha / 255.);
    p.drawImage(QPointF(bounds.topLeft()) / dpr, layer);
    p.restore();
}

void drawAnnotations(QPainter &p, const CanvasScene &scene, QSize viewport) {
    if (!scene.annotationFrame || !scene.drawPencil || (scene.annotations.frames.isEmpty() && !scene.drawing)) return;
    const QSizeF reference = scene.drawing ? scene.drawing->referenceSize : scene.annotations.referenceSize;
    const auto toCanvas = scene.pencilTransform(reference, viewport);
    drawMarkers(p, scene, viewport, toCanvas);
    p.save();
    p.setWorldTransform(toCanvas, true);
    const auto &selection = scene.markSelection;
    visitPencilLayers(scene, [&](int frame, double opacity, const PencilMarks &marks) {
        p.setOpacity(opacity);
        // Preview with a painter matrix. Only the release copies or rewrites points.
        auto selected = selection.indices.cbegin();
        const bool preview = frame == *scene.annotationFrame && !selection.preview.isIdentity();
        for (qsizetype i = 0; i < marks.size(); ++i) {
            const auto &mark = marks.at(i);
            const bool transforming = preview && selected != selection.indices.cend() && *selected == i;
            if (transforming) ++selected;
            if (scene.drawHandles && scene.textEdit && scene.textEdit->frame == frame && scene.textEdit->index == i)
                continue;
            if (const auto *stroke = std::get_if<PencilStroke>(&mark); stroke && stroke->marker) continue;
            if (transforming) {
                p.save();
                p.setWorldTransform(selection.preview, true);
            }
            drawMark(p, mark);
            if (transforming) p.restore();
        }
    });
    if (scene.drawing && !scene.drawing->stroke.marker) {
        p.setOpacity(1.);
        drawStroke(p, scene.drawing->stroke, scene.drawing->stroke.color);
    }
    p.restore();
}

class CanvasOverlay final : public QWidget {
public:
    CanvasOverlay(CanvasScene &scene, QWidget *parent) : QWidget(parent), scene_(scene) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        setFocusPolicy(Qt::NoFocus);
    }

    void draw(QPainter &p, QSize extent) const {
        if (scene_.trace.enabled() && !scene_.sources.empty()) {
            const auto &first = scene_.sources.front();
            const auto text = QString("P %1    S[%2] %3").arg(scene_.projectFrame)
                .arg(first.projectIndex).arg(first.sourceFrame);
            p.save();
            QFont f = font();
            f.setPixelSize(20);
            f.setBold(true);
            p.setFont(f);
            const QRect box(8, extent.height() - 38, p.fontMetrics().horizontalAdvance(text) + 18, 30);
            p.fillRect(box, QColor(0, 0, 0, 220));
            p.setPen(Qt::white);
            p.drawText(box, Qt::AlignCenter, text);
            p.restore();
        }
        const bool labels = scene_.isolated < 0 && scene_.sources.size() >= 2 && scene_.mode != CompareMode::Single;
        const bool controls = labels || scene_.tool == ViewportTool::Transform ||
                              (scene_.drawHandles && (scene_.marquee || !scene_.markSelection.indices.isEmpty()));
        if (!controls && scene_.annotations.frames.isEmpty() && !scene_.drawing) return;
        p.setRenderHint(QPainter::Antialiasing);
        drawAnnotations(p, scene_, extent);
        if (!controls) return;
        QFont labelFont = font();
        labelFont.setPixelSize(11);
        labelFont.setWeight(QFont::Medium);
        p.setFont(labelFont);

        for (const auto &layer : scene_.layers(extent)) {
            const auto &source = scene_.sources[layer.source];
            if (scene_.drawHandles && scene_.markSelection.indices.isEmpty() &&
                scene_.tool == ViewportTool::Transform && source.projectIndex == scene_.selected &&
                source.projectIndex >= 0 && layer.opacity > 0)
                drawSelection(p, scene_, source, layerPolygon(scene_, layer, extent, devicePixelRatioF()), layer.clip);
            if (!labels) continue;
            const bool right = scene_.mode == CompareMode::Wipe && layer.source == 1;
            const bool sharedCell = scene_.mode == CompareMode::Overlay;
            QRectF placement = layer.clip;
            if (scene_.mode == CompareMode::Tiles && source.transform.hasPlacement())
                placement = layerPolygon(scene_, layer, extent, devicePixelRatioF()).boundingRect().intersected(layer.clip);
            if (sharedCell) {
                placement.setWidth(placement.width() / 2);
                if (layer.source == 1) placement.moveRight(layer.clip.right());
            }
            const QString &name = scene_.sources[layer.source].label;
            if (name.isEmpty() || placement.width() < 60) continue;
            const int maxWidth = int(placement.width() - 36);
            const QString label = p.fontMetrics().elidedText(name, Qt::ElideMiddle, maxWidth);
            const int badgeWidth = p.fontMetrics().horizontalAdvance(label) + 16;
            const qreal x = right || (sharedCell && layer.source == 1) ?
                            placement.right() - badgeWidth - 9 : placement.left() + 9;
            const QRectF badge(x, placement.top() + 9, badgeWidth, 22);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(18, 20, 23, 195));
            p.drawRoundedRect(badge, 4, 4);
            p.setPen(QColor(225, 228, 230));
            p.drawText(badge, Qt::AlignCenter, label);
        }

        if (scene_.isolated < 0 && scene_.mode == CompareMode::Wipe) {
            const double x = scene_.cameraExtent(extent).width() * scene_.mix + scene_.canvasOffset.x();
            p.setPen(QPen(QColor(12, 16, 19, 150), 3));
            p.drawLine(QPointF(x, 0), QPointF(x, extent.height()));
            p.setPen(QPen(QColor(237, 239, 242, 220), 1));
            p.drawLine(QPointF(x, 0), QPointF(x, extent.height()));
            const QRectF handle = wipeGrip(scene_, extent);
            p.setBrush(QColor(33, 37, 42, 235));
            p.setPen(QPen(QColor(215, 221, 226, 200), 1));
            p.drawRoundedRect(handle, 6, 6);
            p.drawLine(QPointF(x - 2, handle.center().y() - 4), QPointF(x - 2, handle.center().y() + 4));
            p.drawLine(QPointF(x + 2, handle.center().y() - 4), QPointF(x + 2, handle.center().y() + 4));
        }
        if (scene_.drawHandles && !scene_.markSelection.indices.isEmpty())
            drawMarkHandles(p, scene_, extent);
        if (scene_.drawHandles && scene_.marquee && !scene_.marquee->isNull()) {
            p.fillRect(*scene_.marquee, QColor(255, 217, 116, 32));
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor(25, 22, 24, 215), 2.5));
            p.drawRect(*scene_.marquee);
            p.setPen(QPen(QColor(255, 217, 116), 1.25, Qt::DashLine));
            p.drawRect(*scene_.marquee);
        }
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        draw(p, size());
    }

private:
    CanvasScene &scene_;
};

QString softwareReason() {
    const QString platform = QGuiApplication::platformName();
    if (qEnvironmentVariableIntValue("FRAMEVIEWER_SOFTWARE_RENDER") != 0)
        return "已通过 FRAMEVIEWER_SOFTWARE_RENDER 指定软件渲染";
    if (platform == QStringLiteral("offscreen") || platform == QStringLiteral("minimal"))
        return QString("当前 Qt 平台使用软件渲染（%1）").arg(platform);
    QOpenGLContext probe;
    probe.setFormat(QSurfaceFormat::defaultFormat());
    if (!probe.create()) {
        qCWarning(renderLog) << "OpenGL context unavailable, using software rendering";
        return "无法创建 OpenGL 上下文";
    }
    const auto format = probe.format();
    const bool supported = format.majorVersion() > 3 || (format.majorVersion() == 3 &&
                           (probe.isOpenGLES() || format.minorVersion() >= 2));
    if (!supported) {
        qCWarning(renderLog) << "Unsupported OpenGL version, using software rendering:"
                             << format.majorVersion() << format.minorVersion();
        return QString("%1 %2.%3 未达到视口要求")
                .arg(probe.isOpenGLES() ? "OpenGL ES" : "OpenGL")
                .arg(format.majorVersion()).arg(format.minorVersion());
    }
    return {};
}

} // namespace

struct VideoCanvas::Impl {
    CanvasScene scene;
    QString softwareReason;
    GpuSurface *gpu = nullptr;
    CanvasOverlay *overlay = nullptr;
    InlineTextEditor *editor = nullptr;
    std::vector<RasterFrame> raster;
    std::optional<std::pair<bool, bool>> traceVisibility;
    Drag drag = Drag::None;
    bool spaceDown = false, spaceUsed = false, zoomHeld = false;
    double initialCameraScale = 1.;
    bool eraseMoved = false;
    bool marqueeAdd = false;
    Qt::MouseButton button = Qt::NoButton;
    QPointF pressed, initialPan;
    int scrubOffset = 0;
    Pick picked;
    ClipTransform lastTransform;
};

void VideoCanvas::configureGraphics() {
    QSurfaceFormat format = QSurfaceFormat::defaultFormat();
    format.setRenderableType(QSurfaceFormat::OpenGL);
    format.setVersion(3, 2);
    format.setProfile(QSurfaceFormat::CoreProfile);
    format.setDepthBufferSize(0);
    format.setStencilBufferSize(0);
    format.setSamples(0);
    QSurfaceFormat::setDefaultFormat(format);
}

VideoCanvas::VideoCanvas(QWidget *parent) : QWidget(parent), d(std::make_unique<Impl>()) {
    setMouseTracking(true);
    setFocusPolicy(Qt::ClickFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setAttribute(Qt::WA_OpaquePaintEvent);
    d->softwareReason = softwareReason();
    if (d->softwareReason.isEmpty())
        d->gpu = new GpuSurface(d->scene, [this](const QString &reason) { switchToSoftware(reason); }, this);
    else if (d->scene.trace.enabled())
        d->scene.trace.record("backend", {}, nullptr, "raster / " + d->softwareReason);
    d->overlay = new CanvasOverlay(d->scene, this);
}

VideoCanvas::~VideoCanvas() {
    if (d->editor) disconnect(d->editor, nullptr, this, nullptr);
    delete d->overlay;
    delete d->gpu;
}

void VideoCanvas::tracePosition(int projectFrame, int direction) {
    d->scene.trace.record("request", {d->scene.videoRevision, projectFrame, direction});
}

void VideoCanvas::setSources(std::vector<CanvasSource> sources, int projectFrame, int direction) {
    if (editingText() && (sources.empty() || projectFrame != d->scene.textEdit->frame || direction))
        finishTextEdit();
    bool sourcesChanged = sources.size() != d->scene.sources.size();
    bool overlayChanged = sourcesChanged || (d->scene.trace.enabled() && projectFrame != d->scene.projectFrame);
    bool framesChanged = sourcesChanged;
    for (size_t i = 0; i < sources.size(); ++i) {
        auto &source = sources[i];
        source.crop = source.crop.intersected(unitRect);
        if (source.crop.isEmpty()) source.crop = unitRect;
        if (i >= d->scene.sources.size()) continue;
        const auto &before = d->scene.sources[i];
        sourcesChanged |= source.projectIndex != before.projectIndex;
        overlayChanged |= source.label != before.label || source.crop != before.crop ||
                          source.transform != before.transform;
        if (source.frame != before.frame) {
            framesChanged = true;
            overlayChanged |= !source.frame || !before.frame || source.frame->width != before.frame->width ||
                              source.frame->height != before.frame->height ||
                              source.frame->pixelAspect != before.frame->pixelAspect ||
                              source.frame->rotation != before.frame->rotation;
        }
    }
    if (sourcesChanged || framesChanged) ++d->scene.videoRevision;
    d->scene.projectFrame = projectFrame;
    d->scene.direction = direction;
    if (d->scene.trace.enabled()) {
        const auto *handle = window()->windowHandle();
        const auto visibility = std::pair{isVisible(), handle && handle->isExposed()};
        if (d->traceVisibility != visibility) {
            d->traceVisibility = visibility;
            d->scene.trace.record("visibility", d->scene.stamp(), nullptr,
                                  QString("canvas_visible=%1 window_exposed=%2")
                                  .arg(visibility.first).arg(visibility.second));
        }
        for (const auto &source : sources)
            d->scene.trace.record("ready", d->scene.stamp(), &source);
    }
    if (!sourcesChanged && !overlayChanged && !framesChanged) return;
    if (sourcesChanged) cancelGesture();
    if (sources.empty()) { d->scene.canvasOffset = {}; d->scene.cameraScale = 1.; }
    d->scene.sources = std::move(sources);
    repaintSurfaces(sourcesChanged || overlayChanged);
}

bool VideoCanvas::awaitingVideoPresentation() const {
    if (d->scene.displayedRevision == d->scene.videoRevision || !isVisible()) return false;
    const auto *handle = window()->windowHandle();
    return handle && handle->isExposed();
}

void VideoCanvas::setAnnotations(const Annotations &annotations) {
    if (marqueeActive() || d->drag == Drag::Erase || d->drag == Drag::MarkMove || d->drag == Drag::MarkRotate)
        cancelGesture();
    if (hasAnnotationSelection()) {
        const int frame = *d->scene.annotationFrame;
        const auto current = annotations.frames.constFind(frame);
        if (current == annotations.frames.cend() ||
            current->size() != d->scene.annotations.frames.constFind(frame)->size())
            clearAnnotationSelection();
        else
            updateMarkBounds(d->scene.markSelection, *current, this);
    }
    d->scene.annotations = annotations;
    d->overlay->update();
}

void VideoCanvas::setAnnotationFrame(std::optional<int> frame) {
    if (frame == d->scene.annotationFrame) return;
    finishTextEdit();
    if (pencilGestureActive()) cancelGesture();
    clearAnnotationSelection();
    d->scene.annotationFrame = frame;
    if (!d->scene.annotations.frames.isEmpty()) d->overlay->update();
}

bool VideoCanvas::gestureActive() const {
    return d->drag != Drag::None || editingText();
}

bool VideoCanvas::pencilGestureActive() const {
    return editingText() || d->scene.drawing.has_value() || d->drag == Drag::Erase || marqueeActive() ||
           d->drag == Drag::MarkMove || d->drag == Drag::MarkRotate;
}

bool VideoCanvas::marqueeActive() const { return d->drag == Drag::Marquee; }

bool VideoCanvas::hasAnnotationSelection() const {
    return !d->scene.markSelection.indices.isEmpty();
}

void VideoCanvas::clearAnnotationSelection() {
    if (marqueeActive() || d->drag == Drag::MarkMove || d->drag == Drag::MarkRotate) cancelGesture();
    if (!hasAnnotationSelection()) return;
    d->scene.markSelection = {};
    d->overlay->update();
    emit annotationSelectionChanged(0);
}

void VideoCanvas::setAnnotationSelection(QVector<int> indices) {
    auto &scene = d->scene;
    if (indices == scene.markSelection.indices) return;
    if (indices.isEmpty() || !scene.annotationFrame) {
        clearAnnotationSelection();
        return;
    }
    const auto marks = scene.annotations.frames.constFind(*scene.annotationFrame);
    if (marks == scene.annotations.frames.cend()) return;
    if (scene.transformMode == TransformMode::Scale) scene.transformMode = TransformMode::Move;
    auto &selection = scene.markSelection;
    selection.indices = std::move(indices);
    selection.center = updateMarkBounds(selection, *marks, this);
    d->overlay->update();
    emit annotationSelectionChanged(int(selection.indices.size()));
}

QImage VideoCanvas::captureFrame(bool drawPencil) {
    QScopedValueRollback guard(d->scene.drawPencil, drawPencil);
    QScopedValueRollback handles(d->scene.drawHandles, false);
    if (isVisible() && !editingText())
        return grab().toImage();

    // A background tab may never have had a GL context or framebuffer.
    // Composite its current decoded frames and annotation layers offscreen.
    const auto dpr = devicePixelRatioF();
    QImage image((QSizeF(size()) * dpr).toSize(), QImage::Format_RGB32);
    if (image.isNull()) return {};
    image.setDevicePixelRatio(dpr);
    image.fill(background);
    QPainter painter(&image);
    drawRaster(painter);
    d->overlay->draw(painter, size());
    return image;
}

void VideoCanvas::setPencilTool(PencilTool tool) {
    if (d->scene.pencilTool == tool) return;
    finishTextEdit();
    cancelGesture();
    if (d->scene.tool == ViewportTool::Pencil) clearAnnotationSelection();
    d->scene.pencilTool = tool;
    updateHoverCursor(mapFromGlobal(QCursor::pos()), Qt::NoModifier);
}

PencilTool VideoCanvas::pencilTool() const { return d->scene.pencilTool; }

QSizeF VideoCanvas::pencilReferenceSize() const {
    const auto &reference = d->scene.annotations.referenceSize;
    return reference.isEmpty() ? QSizeF(size()) : reference;
}

QTransform VideoCanvas::referenceToImage(QSize imageSize) const {
    const auto transform = d->scene.pencilTransform(pencilReferenceSize(), size());
    const auto dpr = devicePixelRatioF();
    const auto physical = (QSizeF(size()) * dpr).toSize();
    if (physical.isEmpty() || imageSize.isEmpty()) return {};
    const double sx = dpr * imageSize.width() / physical.width();
    const double sy = dpr * imageSize.height() / physical.height();
    return QTransform(transform.m11() * sx, 0, 0, transform.m22() * sy,
                      transform.dx() * sx, transform.dy() * sy);
}

QJsonObject VideoCanvas::pencilMetadata(QSize imageSize, bool includeStrokes) const {
    const auto &scene = d->scene;
    bool hasStrokes = false, hasText = false, hasGhosts = false;
    QJsonArray layers;
    visitPencilLayers(scene, [&](int frame, double opacity, const PencilMarks &marks) {
        if (scene.annotationFrame == frame) {
            const auto texts = pencilTextCount(marks);
            hasText = texts > 0;
            hasStrokes = marks.size() > texts;
        } else {
            hasGhosts = true;
        }
        if (includeStrokes) {
            auto layer = pencilMarksJson(marks);
            layer.insert("frame", frame);
            layer.insert("opacity", opacity);
            layers.append(layer);
        }
    });
    QJsonObject result{{"has_strokes", hasStrokes}, {"has_text", hasText},
                       {"has_annotations", hasStrokes || hasText}, {"has_ghosts", hasGhosts}};
    if (!includeStrokes) return result;
    result.insert("layers", layers);
    const auto reference = scene.annotations.referenceSize;
    result.insert("reference_size", reference.isEmpty() ? QJsonValue::Null :
                  QJsonValue(QJsonArray{reference.width(), reference.height()}));
    QJsonValue mapping = QJsonValue::Null;
    if (!reference.isEmpty() && !size().isEmpty() && !imageSize.isEmpty()) {
        const auto t = referenceToImage(imageSize);
        mapping = QJsonObject{{"scale_x", t.m11()}, {"scale_y", t.m22()},
                              {"offset_x", t.dx()}, {"offset_y", t.dy()}};
    }
    result.insert("reference_to_image", mapping);
    return result;
}

void VideoCanvas::setMode(CompareMode mode) {
    if (mode == d->scene.mode) return;
    d->scene.mode = mode;
    cancelGesture();
    repaintSurfaces(true);
}

void VideoCanvas::setMix(double mix) {
    if (!std::isfinite(mix)) return;
    mix = std::clamp(mix, 0.0, 1.0);
    if (mix == d->scene.mix) return;
    d->scene.mix = mix;
    repaintSurfaces(true);
}

void VideoCanvas::setZoom(double factor) {
    if (!std::isfinite(factor) || factor < 0) return;
    if (factor == d->scene.zoom && d->scene.cameraScale == 1. && d->scene.pan.isNull() && d->scene.canvasOffset.isNull()) {
        emit zoomChanged(factor);
        return;
    }
    d->scene.zoom = factor;
    d->scene.cameraScale = 1.;
    d->scene.pan = {};
    d->scene.canvasOffset = {};
    cancelGesture();
    repaintSurfaces(true);
    emit zoomChanged(factor);
}

ViewportTool VideoCanvas::tool() const { return d->scene.tool; }

void VideoCanvas::setTool(ViewportTool tool) {
    if (tool == d->scene.tool) return;
    finishTextEdit();
    cancelGesture();
    if (tool != ViewportTool::Transform) clearAnnotationSelection();
    else if (hasAnnotationSelection()) d->scene.transformMode = TransformMode::Move;
    d->scene.editingPivot = false;
    d->scene.tool = tool;
    d->overlay->update();
    updateHoverCursor(mapFromGlobal(QCursor::pos()), Qt::NoModifier);
}

void VideoCanvas::setSelectedSource(int projectIndex) {
    if (d->scene.selected == projectIndex) return;
    clearAnnotationSelection();
    if (d->drag != Drag::None && d->picked.projectIndex >= 0 && d->picked.projectIndex != projectIndex)
        cancelGesture();
    d->scene.editingPivot = false;
    d->scene.selected = projectIndex;
    d->overlay->update();
}

void VideoCanvas::setIsolatedSource(int projectIndex) {
    if (d->scene.isolated == projectIndex) return;
    d->scene.isolated = projectIndex;
    cancelGesture();
    repaintSurfaces(true);
}

int VideoCanvas::isolatedSource() const { return d->scene.isolated; }

bool VideoCanvas::fitSelectedSource() {
    if (size().isEmpty()) return false;
    // Fit the entire rotated/cropped source at its actual layout position.
    // Compute in composition space, independent of previous navigation or DPR.
    auto &scene = d->scene;
    QRectF box;
    {
        QScopedValueRollback scale(scene.cameraScale, 1.);
        QScopedValueRollback camera(scene.canvasOffset, QPointF());
        QScopedValueRollback zoom(scene.zoom, 0.);
        QScopedValueRollback pan(scene.pan, QPointF());
        for (const auto &layer : scene.layers(size())) {
            if (scene.sources[layer.source].projectIndex != scene.selected) continue;
            box = layerPolygon(scene, layer, size(), devicePixelRatioF()).boundingRect();
            break;
        }
    }
    if (box.isEmpty()) return false;
    cancelGesture();
    scene.zoom = 0.; scene.pan = {};
    scene.cameraScale = std::min(width() / box.width(), height() / box.height());
    scene.canvasOffset = QPointF(width() / 2., height() / 2.) - box.center() * scene.cameraScale;
    repaintSurfaces(true);
    emit zoomChanged(-1.);
    return true;
}

void VideoCanvas::setZoomKeyDown(bool held) {
    if (d->zoomHeld == held) return;
    d->zoomHeld = held;
    if (!held && d->drag == Drag::CameraZoom) cancelGesture();
    if (d->drag == Drag::None) updateHoverCursor(mapFromGlobal(QCursor::pos()), Qt::NoModifier);
}

bool VideoCanvas::zoomKeyDown() const { return d->zoomHeld; }

void VideoCanvas::setTransformMode(TransformMode mode) {
    if (hasAnnotationSelection() && mode == TransformMode::Scale) return;
    if (tool() != ViewportTool::Transform || (mode == d->scene.transformMode && !d->scene.editingPivot)) return;
    cancelGesture();
    d->scene.transformMode = mode;
    d->scene.editingPivot = false;
    d->overlay->update();
    updateHoverCursor(mapFromGlobal(QCursor::pos()), Qt::NoModifier);
}

TransformMode VideoCanvas::transformMode() const { return d->scene.transformMode; }

void VideoCanvas::togglePivotEdit() {
    if (tool() != ViewportTool::Transform || d->scene.selected < 0 || hasAnnotationSelection()) return;
    cancelGesture();
    d->scene.editingPivot = !d->scene.editingPivot;
    d->overlay->update();
    updateHoverCursor(mapFromGlobal(QCursor::pos()), Qt::NoModifier);
}

bool VideoCanvas::pivotEditing() const { return d->scene.editingPivot; }

void VideoCanvas::setSourceTransform(int projectIndex, const ClipTransform &transform) {
    for (auto &source : d->scene.sources) {
        if (source.projectIndex == projectIndex && source.transform != transform) {
            source.transform = transform;
            repaintSurfaces(true);
            return;
        }
    }
}

double VideoCanvas::zoom() const { return d->scene.zoom; }

GraphicsInfo VideoCanvas::graphicsInfo() const {
    if (d->gpu) return d->gpu->graphicsInfo();
    return {GraphicsBackend::Software, {}, {}, {}, d->softwareReason};
}

bool VideoCanvas::panKeyDown() const { return d->spaceDown; }

void VideoCanvas::pressPanKey() {
    if (d->spaceDown) return;
    d->spaceDown = true;
    d->spaceUsed = d->drag != Drag::None;
    if (d->drag == Drag::None)
        updateHoverCursor(mapFromGlobal(QCursor::pos()), Qt::NoModifier);
}

bool VideoCanvas::releasePanKey() {
    if (!d->spaceDown) return false;
    d->spaceDown = false;
    if (d->drag == Drag::CanvasPan) cancelGesture();
    if (d->drag == Drag::None)
        updateHoverCursor(mapFromGlobal(QCursor::pos()), Qt::NoModifier);
    return !d->spaceUsed;
}

CompareMode VideoCanvas::mode() const { return d->scene.mode; }
double VideoCanvas::mix() const { return d->scene.mix; }

void VideoCanvas::repaintSurfaces(bool geometryChanged) {
    if (d->gpu) d->gpu->update();
    else update();
    if (geometryChanged) d->overlay->update();
}

void VideoCanvas::switchToSoftware(const QString &reason) {
    auto *gpu = std::exchange(d->gpu, nullptr);
    if (!gpu) return;
    d->softwareReason = reason;
    if (d->scene.trace.enabled())
        d->scene.trace.record("backend", d->scene.stamp(), nullptr, "raster / " + reason);
    qCWarning(renderLog) << "Switched to software rendering:" << reason;
    gpu->hide();
    gpu->deleteLater();
    update();
    emit graphicsInfoChanged();
}

void VideoCanvas::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.fillRect(rect(), background);
    if (d->gpu) return;
    drawRaster(p);
    d->scene.displayedRevision = d->scene.videoRevision;
    d->scene.trace.record("raster_paint", d->scene.stamp());
}

void VideoCanvas::drawRaster(QPainter &p) {
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    const auto layers = d->scene.layers(size());
    d->raster.resize(d->scene.sources.size());
    for (const auto &layer : layers) {
        const auto &source = d->scene.sources[layer.source];
        const auto &image = d->raster[layer.source].image(source.frame);
        if (image.isNull() || layer.clip.isEmpty() || layer.opacity <= 0) continue;
        const auto &frame = *source.frame;
        const QRectF box = imageBounds(frame, source.crop, layer.cell, d->scene, devicePixelRatioF());
        const QRectF crop(source.crop.x() * image.width(), source.crop.y() * image.height(),
                          source.crop.width() * image.width(), source.crop.height() * image.height());
        p.save();
        p.setClipRect(layer.clip);
        p.setOpacity(layer.opacity);
        p.setTransform(imageTransform(box, source.transform, d->scene.cameraExtent(size())), true);
        p.translate(0.5, 0.5);
        const int turns = quarterTurns(frame);
        p.rotate(turns * 90);
        p.drawImage(QRectF(-0.5, -0.5, 1, 1), image, crop);
        p.restore();
    }
}

void VideoCanvas::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    if (editingText()) {
        const auto &edit = *d->scene.textEdit;
        d->editor->setPlacement(textPlacement(edit.note) * d->scene.pencilTransform(edit.referenceSize, size()));
    }
    if (pencilGestureActive()) cancelGesture();
    if (d->gpu) d->gpu->setGeometry(rect());
    d->overlay->setGeometry(rect());
}

void VideoCanvas::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    if (d->gpu) QTimer::singleShot(0, this, [this] {
        if (d->gpu && d->gpu->isVisible() && !d->gpu->isValid())
            switchToSoftware("视口 OpenGL 上下文初始化失败");
    });
}

void VideoCanvas::updateMixFromMouse(double x) {
    const double previous = mix();
    setMix((x - d->scene.canvasOffset.x()) / std::max(1., d->scene.cameraExtent(size()).width()));
    if (mix() != previous) emit mixChanged(mix());
}

void VideoCanvas::cancelGesture() {
    if (d->scene.marquee) {
        d->scene.marquee.reset();
        d->overlay->update();
    }
    if (d->drag == Drag::MarkMove || d->drag == Drag::MarkRotate) {
        d->scene.markSelection.preview = {};
        d->scene.markSelection.angle = 0.;
        d->overlay->update();
    }
    if (d->scene.drawing) {
        d->scene.drawing.reset();
        d->overlay->update();
    }
    d->drag = Drag::None;
    d->button = Qt::NoButton;
    d->picked = {};
    d->eraseMoved = false;
    unsetCursor();
}

bool VideoCanvas::event(QEvent *event) {
    if (d && (event->type() == QEvent::UngrabMouse || event->type() == QEvent::WindowDeactivate ||
              event->type() == QEvent::Hide || (event->type() == QEvent::FocusOut && pencilGestureActive())))
        cancelGesture();
    return QWidget::event(event);
}

void VideoCanvas::updateHoverCursor(QPointF point, Qt::KeyboardModifiers modifiers) {
    if (d->scene.sources.empty()) { unsetCursor(); return; }
    if (d->zoomHeld) { setCursor(Qt::SizeHorCursor); return; }
    if (d->spaceDown || controlPan(modifiers)) { setCursor(Qt::OpenHandCursor); return; }
    if (zoom() > 0 && modifiers.testFlag(Qt::AltModifier)) { setCursor(Qt::OpenHandCursor); return; }
    if (tool() == ViewportTool::Pencil) {
        if (pencilTool() == PencilTool::Eraser) setCursor(Qt::PointingHandCursor);
        else setCursor(pencilTool() == PencilTool::Text ? Qt::IBeamCursor : Qt::CrossCursor);
        return;
    }
    if (tool() != ViewportTool::Transform && wipeGrip(d->scene, size()).contains(point)) { setCursor(Qt::SplitHCursor); return; }
    if (tool() == ViewportTool::Scrub) { setCursor(Qt::SizeHorCursor); return; }
    if (!d->scene.editingPivot && (overMarkHandle(d->scene, size(), point) || annotationAt(d->scene, *this, point) >= 0)) {
        setCursor(transformMode() == TransformMode::Rotate ? Qt::CrossCursor : Qt::OpenHandCursor);
        return;
    }
    const Pick hit = pickSource(d->scene, size(), devicePixelRatioF(), point);
    if (hit.projectIndex < 0) { unsetCursor(); return; }
    if (hit.action == Drag::Rotate || hit.action == Drag::PivotRotate) setCursor(Qt::CrossCursor);
    else if (hit.action == Drag::Scale) setCursor(Qt::SizeFDiagCursor);
    else setCursor(Qt::OpenHandCursor);
}

bool VideoCanvas::editingText() const { return d->editor != nullptr; }

void VideoCanvas::beginTextEdit(QPointF point, bool allowCreate) {
    auto &scene = d->scene;
    if (!scene.annotationFrame || editingText()) return;
    const int index = editableTextAt(scene, *this, point);
    if (index < 0 && !allowCreate) return;
    const auto reference = pencilReferenceSize();
    const auto toCanvas = scene.pencilTransform(reference, size());
    const auto &settings = scene.annotations.settings;
    PencilText note{settings.color, settings.fontSize, toCanvas.inverted().map(point), {}};
    if (index >= 0) {
        auto marks = scene.annotations.frames.constFind(*scene.annotationFrame);
        note = std::get<PencilText>(marks->at(index));
    }
    scene.textEdit = TextGesture{*scene.annotationFrame, index, reference, note};
    auto *editor = d->editor = new InlineTextEditor(this, pencilTextFont(), note.color, note.text);
    connect(editor, &InlineTextEditor::finished, this, &VideoCanvas::finishTextEdit);
    connect(editor, &InlineTextEditor::clickedOutside, this, [this](QPointF point) {
        finishTextEdit();
        beginTextEdit(point, false);
    });
    d->overlay->update();
    editor->setPlacement(textPlacement(note) * toCanvas);
    editor->begin(point);
}

void VideoCanvas::finishTextEdit(bool commit) {
    if (!editingText()) return;
    auto *editor = std::exchange(d->editor, nullptr);
    const bool focused = editor->hasFocus();
    const auto text = editor->end(commit);
    auto edit = std::move(*d->scene.textEdit);
    d->scene.textEdit.reset();
    d->overlay->update();
    if (focused && isVisible()) setFocus(Qt::OtherFocusReason);
    if (!commit || edit.frame != d->scene.annotationFrame) return;
    if (text == edit.note.text || text.trimmed().isEmpty() || text.size() > PencilSettings::maxTextLength) return;
    edit.note.text = text;
    if (edit.index < 0) emit textPlaced(edit.frame, edit.referenceSize, edit.note);
    else emit annotationsTransformed(edit.frame, {edit.index}, {edit.note});
}

void VideoCanvas::commitMarquee() {
    const auto box = *d->scene.marquee;
    const bool add = d->marqueeAdd;
    cancelGesture();
    const auto &current = d->scene.markSelection.indices;
    if (box.isNull()) {
        const int hit = annotationAt(d->scene, *this, d->pressed);
        if (hit >= 0) setAnnotationSelection(add ? toggledMark(current, hit) : QVector<int>{hit});
        else if (!add) clearAnnotationSelection();
        return;
    }
    auto hits = marksInMarquee(d->scene, *this, box);
    if (add && !current.isEmpty()) {
        QVector<int> combined;
        std::set_union(current.cbegin(), current.cend(), hits.cbegin(), hits.cend(), std::back_inserter(combined));
        hits = std::move(combined);
    }
    setAnnotationSelection(std::move(hits));
}

bool VideoCanvas::beginAnnotationTransform(QPointF point, bool toggle) {
    auto &scene = d->scene;
    if (scene.editingPivot) return false;
    const int hit = annotationAt(scene, *this, point);
    const bool handle = !toggle && overMarkHandle(scene, size(), point);
    if (hit < 0 && !handle) {
        if (!toggle) clearAnnotationSelection();
        return toggle; // Shift in empty space must not drag the underlying clip.
    }
    const auto frame = scene.annotationFrame;
    emit pencilPressed(); // Freeze the displayed image before any selection changes.
    if (!frame || scene.annotationFrame != frame) return true;
    const auto marks = scene.annotations.frames.constFind(*frame);
    if (marks == scene.annotations.frames.cend() || hit >= marks->size()) return true;
    const auto &indices = scene.markSelection.indices;
    if (toggle) {
        setAnnotationSelection(toggledMark(indices, hit));
        if (!indices.contains(hit)) return true;
    } else if (!handle && !indices.contains(hit)) {
        setAnnotationSelection({hit});
    }
    if (indices.isEmpty()) return true;
    const bool rotate = scene.transformMode == TransformMode::Rotate;
    d->drag = rotate ? Drag::MarkRotate : Drag::MarkMove;
    setCursor(rotate ? Qt::CrossCursor : Qt::ClosedHandCursor);
    return true;
}

void VideoCanvas::commitAnnotationTransform() {
    const auto frame = d->scene.annotationFrame;
    const auto &selection = d->scene.markSelection;
    if (!frame || selection.preview.isIdentity()) {
        cancelGesture();
        return;
    }
    const auto marks = d->scene.annotations.frames.constFind(*frame);
    const auto indices = selection.indices;
    PencilMarks replacements;
    replacements.reserve(indices.size());
    for (const auto index : indices) {
        auto mark = marks->at(index);
        if (auto *stroke = std::get_if<PencilStroke>(&mark)) {
            for (auto &point : stroke->points) point = selection.preview.map(point);
        } else {
            auto &text = std::get<PencilText>(mark);
            text.position = selection.preview.map(text.position);
            text.rotation = std::remainder(text.rotation + selection.angle, 360.);
        }
        replacements.append(std::move(mark));
    }
    // Keep the pivot stable across successive drags, even for asymmetric groups
    // whose axis-aligned bounding box changes center under rotation.
    d->scene.markSelection.center = selection.preview.map(selection.center);
    cancelGesture();
    emit annotationsTransformed(*frame, indices, replacements);
}

void VideoCanvas::mousePressEvent(QMouseEvent *event) {
    if (d->drag != Drag::None) { event->ignore(); return; }
    const bool editing = editingText();
    finishTextEdit();
    const auto point = event->position();
    const auto mods = event->modifiers();
    const bool pan = event->button() == Qt::MiddleButton ||
                     (event->button() == Qt::LeftButton && mods.testFlag(Qt::AltModifier));
    bool panButton = event->button() == Qt::LeftButton && (d->spaceDown || controlPan(mods));
#ifdef Q_OS_MACOS
    // Cocoa may report a physical Control-left click as a secondary click.
    panButton |= event->button() == Qt::RightButton && mods.testFlag(Qt::MetaModifier);
#endif
    if (panButton && !d->scene.sources.empty()) {
        d->spaceUsed |= d->spaceDown;
        d->drag = Drag::CanvasPan;
        d->initialPan = d->scene.canvasOffset;
        setCursor(Qt::ClosedHandCursor);
    } else if (event->button() == Qt::LeftButton && d->zoomHeld && !d->scene.sources.empty()) {
        d->drag = Drag::CameraZoom;
        d->initialPan = d->scene.canvasOffset;
        d->initialCameraScale = d->scene.cameraScale;
        setCursor(Qt::SizeHorCursor);
    } else if (pan && zoom() > 0) {
        d->drag = Drag::Pan;
        d->initialPan = d->scene.pan;
        setCursor(Qt::ClosedHandCursor);
    } else if (event->button() != Qt::LeftButton || d->scene.sources.empty() || pan) {
        QWidget::mousePressEvent(event);
        return;
    } else if (tool() == ViewportTool::Pencil) {
        emit pencilPressed();
        if (!d->scene.annotationFrame) { event->accept(); return; }
        if (pencilTool() == PencilTool::Marquee) {
            d->drag = Drag::Marquee;
            d->marqueeAdd = mods.testFlag(Qt::ShiftModifier);
            d->scene.marquee = QRectF(point, point);
            setCursor(Qt::CrossCursor);
        } else if (pencilTool() == PencilTool::Eraser) {
            d->drag = Drag::Erase;
            setCursor(Qt::PointingHandCursor);
        } else if (pencilTool() == PencilTool::Text) {
            event->accept();
            beginTextEdit(point, !editing);
            return;
        } else {
            const auto &notes = d->scene.annotations;
            const QSizeF reference = pencilReferenceSize();
            const QPointF first = d->scene.pencilTransform(reference, size()).inverted().map(point);
            PencilStroke stroke{notes.settings.color, notes.settings.width, {first}};
            if (pencilTool() == PencilTool::Marker) {
                stroke.width = notes.settings.markerWidth;
                stroke.setMarker();
            }
            d->scene.drawing = PencilGesture{*d->scene.annotationFrame, reference, std::move(stroke)};
            d->drag = Drag::Pencil;
            d->overlay->update();
            setCursor(Qt::CrossCursor);
        }
    } else if (wipeGrip(d->scene, size()).contains(point) && tool() != ViewportTool::Transform) {
        d->drag = Drag::Wipe;
        setCursor(Qt::SplitHCursor);
    } else if (tool() == ViewportTool::Scrub) {
        d->drag = Drag::Scrub;
        d->scrubOffset = 0;
        setCursor(Qt::SizeHorCursor);
    } else if (!beginAnnotationTransform(point, mods.testFlag(Qt::ShiftModifier))) {
        d->picked = pickSource(d->scene, size(), devicePixelRatioF(), point);
        if (d->picked.projectIndex < 0) { event->accept(); return; }
        d->lastTransform = d->picked.transform;
        d->drag = d->picked.action;
        if (d->drag == Drag::Scale) setCursor(Qt::SizeFDiagCursor);
        else if (d->drag == Drag::Rotate || d->drag == Drag::PivotRotate) setCursor(Qt::CrossCursor);
        else setCursor(Qt::ClosedHandCursor);
    }
    d->pressed = point;
    d->button = event->button();
    event->accept();
    if (d->drag == Drag::Scrub) emit scrubStarted();
    else if (d->picked.projectIndex >= 0) {
        const int index = d->picked.projectIndex;
        setSelectedSource(index);
        emit sourcePicked(index);
    }
}

void VideoCanvas::updateGesture(QPointF point) {
    const QPointF delta = point - d->pressed;
    if (!delta.isNull()) d->picked.next = -1;
    switch (d->drag) {
    case Drag::Select:
    case Drag::None: return;
    case Drag::Erase:
        d->eraseMoved |= delta.manhattanLength() >= QGuiApplication::styleHints()->startDragDistance();
        return;
    case Drag::Marquee: {
        const QRectF box = QRectF(d->pressed, point).normalized();
        if (box != *d->scene.marquee) {
            const auto dirty = d->scene.marquee->toAlignedRect().adjusted(-2, -2, 2, 2) |
                               box.toAlignedRect().adjusted(-2, -2, 2, 2);
            d->scene.marquee = box;
            d->overlay->update(dirty);
        }
        return;
    }
    case Drag::MarkMove:
    case Drag::MarkRotate: {
        const auto toCanvas = d->scene.pencilTransform(d->scene.annotations.referenceSize, size());
        auto &selection = d->scene.markSelection;
        QTransform preview;
        if (d->drag == Drag::MarkMove) {
            preview.translate(delta.x() / toCanvas.m11(), delta.y() / toCanvas.m22());
        } else {
            const auto center = toCanvas.map(selection.center);
            const auto start = d->pressed - center, end = point - center;
            double degrees = delta.x();
            if (std::hypot(start.x(), start.y()) >= 8.) {
                if (std::hypot(end.x(), end.y()) < 1.) return;
                degrees = (std::atan2(end.y(), end.x()) - std::atan2(start.y(), start.x())) * 180. / std::numbers::pi;
            }
            selection.angle = std::remainder(degrees, 360.);
            preview.translate(selection.center.x(), selection.center.y());
            preview.rotate(selection.angle);
            preview.translate(-selection.center.x(), -selection.center.y());
        }
        if (preview != selection.preview) {
            selection.preview = preview;
            d->overlay->update();
        }
        return;
    }
    case Drag::Pencil: {
        auto &drawing = *d->scene.drawing;
        const auto transform = d->scene.pencilTransform(drawing.referenceSize, size());
        const QPointF previous = drawing.stroke.points.back();
        const QPointF next = transform.inverted().map(point);
        if (previous == next) return;
        drawing.stroke.points.append(next);
        const double margin = drawing.stroke.width * transform.m11() / 2 + 2;
        const QRectF segment = QRectF(transform.map(previous), point).normalized();
        d->overlay->update(segment.adjusted(-margin, -margin, margin, margin).toAlignedRect());
        return;
    }
    case Drag::Scrub: {
        // Coordinates are device-independent and measured from the original press
        // so slow movement, skipped mouse events and direction changes agree.
        constexpr double pixelsPerFrame = 8.0;
        const int offset = int(delta.x() / pixelsPerFrame);
        if (offset != d->scrubOffset) {
            d->scrubOffset = offset;
            emit scrubOffsetChanged(offset);
        }
        return;
    }
    case Drag::Wipe:
        updateMixFromMouse(point.x());
        return;
    case Drag::Pan:
        d->scene.pan = d->initialPan + delta / d->scene.cameraScale;
        repaintSurfaces(true);
        return;
    case Drag::CameraZoom: {
        // Pin the composition point beneath the press while zooming about it.
        const double next = std::clamp(d->initialCameraScale * std::exp2(delta.x() / 180.), .015625, 1024.);
        if (next == d->scene.cameraScale) return;
        d->scene.cameraScale = next;
        d->scene.canvasOffset = d->pressed + (d->initialPan - d->pressed) * (next / d->initialCameraScale);
        repaintSurfaces(true);
        emit zoomChanged(-1.);
        return;
    }
    case Drag::CanvasPan:
        d->scene.canvasOffset = d->initialPan + delta;
        repaintSurfaces(true);
        return;
    default: break;
    }

    const auto &pick = d->picked;
    ClipTransform transform = pick.transform;
    if (d->drag == Drag::Move || d->drag == Drag::MoveX || d->drag == Drag::MoveY ||
        d->drag == Drag::PivotMove || d->drag == Drag::PivotMoveX || d->drag == Drag::PivotMoveY) {
        QPointF move = delta;
        if (d->drag == Drag::MoveX || d->drag == Drag::PivotMoveX)
            move = pick.axisX * QPointF::dotProduct(move, pick.axisX);
        if (d->drag == Drag::MoveY || d->drag == Drag::PivotMoveY)
            move = pick.axisY * QPointF::dotProduct(move, pick.axisY);
        if (d->drag == Drag::PivotMove || d->drag == Drag::PivotMoveX || d->drag == Drag::PivotMoveY) {
            const auto local = QPointF(QPointF::dotProduct(move, pick.imageX),
                                       QPointF::dotProduct(move, pick.imageY)) / pick.imageWidth;
            if (!transform.repositionPivot(transform.pivot + local)) return;
        } else {
            const auto extent = d->scene.cameraExtent(size());
            const auto next = transform.translation + QPointF(move.x() / std::max(1., extent.width()),
                                                              move.y() / std::max(1., extent.height()));
            if (!ClipTransform::validPoint(next, ClipTransform::maxTranslation)) return;
            transform.translation = next;
        }
    } else if (d->drag == Drag::Scale) {
        const double radius = QLineF(pick.center, d->pressed).length();
        const double factor = radius < 8. ? std::exp2(delta.x() / 160.) : QLineF(pick.center, point).length() / radius;
        transform.scale = std::clamp(pick.transform.scale * factor, ClipTransform::minScale, ClipTransform::maxScale);
    } else {
        const auto start = d->pressed - pick.center, end = point - pick.center;
        double degrees = delta.x();
        if (std::hypot(start.x(), start.y()) >= 8.) {
            if (std::hypot(end.x(), end.y()) < 1.) return;
            degrees = (std::atan2(end.y(), end.x()) - std::atan2(start.y(), start.x())) * 180 / std::numbers::pi;
        }
        if (d->drag == Drag::PivotRotate)
            transform.pivotAngle = std::remainder(pick.transform.pivotAngle + degrees, 360.);
        else
            transform.rotation = std::remainder(pick.transform.rotation + degrees, 360.);
    }
    if (transform == d->lastTransform) return;
    d->lastTransform = transform;
    const int index = pick.projectIndex;
    setSourceTransform(index, transform);
    emit sourceTransformChanged(index, transform);
}

void VideoCanvas::mouseMoveEvent(QMouseEvent *event) {
    if (d->drag != Drag::None && event->buttons().testFlag(d->button)) {
        updateGesture(event->position());
        event->accept();
        return;
    }
    if (d->drag != Drag::None) cancelGesture();
    updateHoverCursor(event->position(), event->modifiers());
    QWidget::mouseMoveEvent(event);
}

void VideoCanvas::mouseReleaseEvent(QMouseEvent *event) {
    if (d->drag == Drag::None || event->button() != d->button) {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    updateGesture(event->position());
    if (marqueeActive() || d->drag == Drag::MarkMove || d->drag == Drag::MarkRotate) {
        if (marqueeActive()) commitMarquee();
        else commitAnnotationTransform();
        updateHoverCursor(event->position(), event->modifiers());
        event->accept();
        return;
    }
    const int next = d->picked.next;
    const int erased = d->drag == Drag::Erase && !d->eraseMoved && !d->spaceDown &&
                       QRectF(rect()).contains(event->position())
        ? annotationAt(d->scene, *this, d->pressed) : -1;
    const auto frame = d->scene.annotationFrame;
    const auto drawing = std::exchange(d->scene.drawing, std::nullopt);
    cancelGesture();
    if (drawing) {
        emit strokeFinished(drawing->frame, drawing->referenceSize, drawing->stroke);
        d->overlay->update();
    } else if (erased >= 0 && frame) {
        emit annotationEraseRequested(*frame, erased);
    } else if (next >= 0) {
        setSelectedSource(next);
        emit sourcePicked(next);
    }
    updateHoverCursor(event->position(), event->modifiers());
    event->accept();
}

void VideoCanvas::mouseDoubleClickEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton && tool() != ViewportTool::Pencil && !d->spaceDown &&
        (zoom() != 0 || d->scene.cameraScale != 1. || !d->scene.canvasOffset.isNull())) {
        cancelGesture();
        setZoom(0);
        event->accept();
        return;
    }
    mousePressEvent(event);
}

} // namespace fv
