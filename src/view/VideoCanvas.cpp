#include "VideoCanvas.h"
#include "FrameTrace.h"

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

struct CanvasScene {
    std::vector<CanvasSource> sources;
    quint64 videoRevision = 0, displayedRevision = 0;
    int projectFrame = 0, direction = 0;
    FrameTrace trace;
    PaintStamp stamp() const { return {videoRevision, projectFrame, direction}; }
    ViewportTool tool = ViewportTool::Scrub;
    int selected = -1;
    CompareMode mode = CompareMode::Single;
    double mix = 0.5;
    double zoom = 0.0;
    QPointF pan; // Inspection pan within each layout cell.
    QPointF canvasOffset; // Space-drag moves the entire composition.
    Annotations annotations;
    std::optional<int> annotationFrame;
    std::optional<PencilGesture> drawing;
    bool drawPencil = true;
    bool textMode = false;
    bool eraserMode = false;

    QTransform pencilTransform(QSizeF reference, QSize viewport) const {
        if (reference.isEmpty() || viewport.isEmpty()) return {};
        const double scale = std::min(viewport.width() / reference.width(),
                                      viewport.height() / reference.height());
        const QPointF origin = canvasOffset + QPointF((viewport.width() - reference.width() * scale) / 2,
                                                       (viewport.height() - reference.height() * scale) / 2);
        return QTransform(scale, 0, 0, scale, origin.x(), origin.y());
    }

    std::vector<Layer> layers(QSize size) const {
        if (sources.empty() || size.isEmpty()) return {};
        const QRectF area(canvasOffset, QSizeF(size));
        if (mode == CompareMode::Single || sources.size() == 1)
            return {{0, area, area, 1.f}};
        if (mode == CompareMode::Overlay)
            return {{0, area, area, 1.f}, {1, area, area, float(mix)}};
        if (mode == CompareMode::Wipe) {
            const double split = area.width() * mix;
            return {{0, area, QRectF(area.left(), area.top(), split, area.height()), 1.f},
                    {1, area, QRectF(area.left() + split, area.top(), area.width() - split, area.height()), 1.f}};
        }
        const size_t columns = size_t(std::ceil(std::sqrt(double(sources.size()))));
        const size_t rows = (sources.size() + columns - 1) / columns;
        const double cellWidth = (area.width() - double(columns - 1)) / double(columns);
        const double cellHeight = (area.height() - double(rows - 1)) / double(rows);
        std::vector<Layer> result;
        result.reserve(sources.size());
        for (size_t i = 0; i < sources.size(); ++i) {
            const auto row = i / columns;
            const auto rowLength = std::min(columns, sources.size() - row * columns);
            const double offset = double(columns - rowLength) * (cellWidth + 1) * 0.5;
            QRectF cell(area.left() + offset + double(i % columns) * (cellWidth + 1),
                        area.top() + double(row) * (cellHeight + 1), cellWidth, cellHeight);
            // Unmodified tiles clip inspection zoom to their cell. A placed tile
            // can extend anywhere on the canvas and overlaps in source order.
            const QRectF clip = sources[i].transform == ClipTransform{} ? cell : area;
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
    if (scene.zoom > 0) image *= scene.zoom / backingScale;
    else image.scale(cell.size(), Qt::KeepAspectRatio);
    QPointF origin = cell.center() + scene.pan - QPointF(image.width() / 2, image.height() / 2);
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
QTransform imageTransform(const QRectF &box, const ClipTransform &placement, QSize viewport) {
    const QPointF center = box.center() + QPointF(placement.translation.x() * viewport.width(),
                                                  placement.translation.y() * viewport.height());
    QTransform transform;
    transform.translate(center.x(), center.y());
    transform.rotate(placement.rotation);
    transform.scale(box.width() * placement.scale, box.height() * placement.scale);
    transform.translate(-0.5, -0.5);
    return transform;
}

QPolygonF layerPolygon(const CanvasScene &scene, const Layer &layer, QSize size, qreal backingScale) {
    const auto &source = scene.sources[layer.source];
    if (!source.frame) return {};
    const auto box = imageBounds(*source.frame, source.crop, layer.cell, scene, backingScale);
    if (box.isEmpty()) return {};
    const auto transform = imageTransform(box, source.transform, size);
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
                if (layoutId == 2) {
                    rgb = texture(plane0, uv).rgb;
                } else {
                    float y = (texture(plane0, uv).r - yuvScale.x) * yuvScale.y;
                    vec2 chroma = texture(plane1, uv).rg;
                    if (layoutId == 0) chroma.y = texture(plane2, uv).r;
                    chroma = (chroma - 128.0 / 255.0) * yuvScale.z;
                    rgb = vec3(y + coefficients.x * chroma.y,
                               y + dot(coefficients.yz, chroma),
                               y + coefficients.w * chroma.x);
                }
                fragment = vec4(clamp(rgb, 0.0, 1.0), opacity);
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
        while (frames_.size() > layers.size()) {
            glDeleteTextures(3, frames_.back().textures.data());
            frames_.pop_back();
        }
        frames_.resize(layers.size());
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
            if (layer.opacity < 1.f) glEnable(GL_BLEND); else glDisable(GL_BLEND);
            const auto transform = imageTransform(box, source.transform, size());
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
            image_ = QImage(frame->data[0], w, h, frame->stride[0], QImage::Format_RGBX8888);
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

enum class Drag { None, Scrub, Pencil, Erase, Pan, CanvasPan, Wipe, Move, Scale, Rotate, ScaleCorner, RotateHandle };

QRectF wipeGrip(const CanvasScene &scene, QSize size) {
    if (scene.mode != CompareMode::Wipe || scene.sources.size() < 2) return {};
    return QRectF(size.width() * scene.mix - 8, size.height() / 2.0 - 14, 16, 28).translated(scene.canvasOffset);
}

QPointF rotationHandle(const QPolygonF &corners) {
    const QPointF top = (corners[0] + corners[1]) / 2;
    const QPointF inward = (corners[3] - corners[0]);
    const double height = std::hypot(inward.x(), inward.y());
    // Inset the handle so it remains reachable when the image fills the viewport.
    return top + inward * std::min(0.25, 20.0 / std::max(1.0, height));
}

struct Pick {
    int projectIndex = -1;
    ClipTransform transform;
    QPointF center;
    Drag action = Drag::Move;
    int next = -1;
};

Pick pickSource(const CanvasScene &scene, QSize size, qreal ratio, QPointF point) {
    std::vector<Pick> hits;
    const auto layers = scene.layers(size);
    for (auto layer = layers.rbegin(); layer != layers.rend(); ++layer) {
        const auto &source = scene.sources[layer->source];
        if (source.projectIndex < 0 || layer->opacity <= 0 || !layer->clip.contains(point)) continue;
        const auto corners = layerPolygon(scene, *layer, size, ratio);
        if (corners.isEmpty()) continue;
        Pick hit{source.projectIndex, source.transform, (corners[0] + corners[2]) / 2};
        if (source.projectIndex == scene.selected) {
            if (QLineF(point, rotationHandle(corners)).length() <= 8) {
                hit.action = Drag::RotateHandle;
                return hit;
            }
            for (const QPointF &corner : corners) {
                if (QLineF(point, corner).length() <= 8) {
                    hit.action = Drag::ScaleCorner;
                    return hit;
                }
            }
        }
        if (corners.containsPoint(point, Qt::OddEvenFill)) hits.push_back(hit);
    }
    if (hits.empty()) return {};
    for (size_t i = 0; i < hits.size(); ++i) {
        if (hits[i].projectIndex == scene.selected) {
            // A drag edits the selected layer even beneath another image. A stationary
            // click cycles the stack so both layers remain accessible in the viewport.
            if (hits.size() > 1) hits[i].next = hits[(i + 1) % hits.size()].projectIndex;
            return hits[i];
        }
    }
    return hits.front();
}

void drawSelection(QPainter &p, const QPolygonF &corners, const QRectF &clip) {
    if (corners.isEmpty() || clip.isEmpty()) return;
    p.save();
    p.setClipRect(clip);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(theme::ink, 3));
    p.drawPolygon(corners);
    p.setPen(QPen(theme::wash, 1.25));
    p.drawPolygon(corners);
    const auto knob = rotationHandle(corners);
    p.drawLine((corners[0] + corners[1]) / 2, knob);
    p.setBrush(theme::accent);
    p.drawEllipse(knob, 4.5, 4.5);
    for (const auto &corner : corners) p.drawRect(QRectF(corner - QPointF(3, 3), QSizeF(6, 6)));
    p.restore();
}

void drawStroke(QPainter &p, const PencilStroke &stroke) {
    p.setPen(QPen(stroke.color, stroke.width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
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

void drawPencilText(QPainter &p, const PencilText &note) {
    // A fixed-size logical font scaled by the painter preserves fractional sizes and
    // places multiline text consistently at the same reference-pixel top-left.
    p.save();
    const auto font = pencilTextFont();
    p.setFont(font);
    p.setPen(note.color);
    p.translate(note.position);
    p.scale(note.fontSize / pencilLayoutSize, note.fontSize / pencilLayoutSize);
    const QFontMetricsF metrics(font, p.device());
    qreal baseline = metrics.ascent();
    for (const auto &line : QStringView(note.text).split(u'\n')) {
        p.drawText(QPointF(0, baseline), line.toString());
        baseline += metrics.lineSpacing();
    }
    p.restore();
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

bool textHit(const PencilText &note, QPointF point, double slop, const QPaintDevice *device) {
    if (note.fontSize <= 0 || !note.color.alpha())
        return false;
    const double layoutScale = note.fontSize / pencilLayoutSize;
    point = (point - note.position) / layoutScale;
    slop /= layoutScale;
    const QFontMetricsF metrics(pencilTextFont(), device);
    double baseline = metrics.ascent();
    for (const auto &line : QStringView(note.text).split(u'\n')) {
        const auto box = metrics.tightBoundingRect(line.toString()).translated(0, baseline);
        if (!box.isEmpty() && box.adjusted(-slop, -slop, slop, slop).contains(point))
            return true;
        baseline += metrics.lineSpacing();
    }
    return false;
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
    for (qsizetype i = marks->size(); i-- > 0;) {
        const auto &mark = marks->at(i);
        const auto *stroke = std::get_if<PencilStroke>(&mark);
        if (stroke ? strokeHit(*stroke, point, slop) : textHit(std::get<PencilText>(mark), point, slop, &viewport))
            return int(i);
    }
    return -1;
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

void drawAnnotations(QPainter &p, const CanvasScene &scene, QSize viewport) {
    if (!scene.annotationFrame || !scene.drawPencil || (scene.annotations.frames.isEmpty() && !scene.drawing)) return;
    p.save();
    const QSizeF reference = scene.drawing ? scene.drawing->referenceSize : scene.annotations.referenceSize;
    p.setWorldTransform(scene.pencilTransform(reference, viewport), true);
    visitPencilLayers(scene, [&](int, double opacity, const PencilMarks &marks) {
        p.setOpacity(opacity);
        for (const auto &mark : marks) {
            if (const auto *stroke = std::get_if<PencilStroke>(&mark)) drawStroke(p, *stroke);
            else drawPencilText(p, std::get<PencilText>(mark));
        }
    });
    if (scene.drawing) {
        p.setOpacity(1.);
        drawStroke(p, scene.drawing->stroke);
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
        const bool labels = scene_.sources.size() >= 2 && scene_.mode != CompareMode::Single;
        const bool controls = labels || scene_.tool == ViewportTool::Transform;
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
            if (scene_.tool == ViewportTool::Transform && source.projectIndex == scene_.selected &&
                source.projectIndex >= 0 && layer.opacity > 0)
                drawSelection(p, layerPolygon(scene_, layer, extent, devicePixelRatioF()), layer.clip);
            if (!labels) continue;
            const bool right = scene_.mode == CompareMode::Wipe && layer.source == 1;
            const bool sharedCell = scene_.mode == CompareMode::Overlay;
            QRectF placement = layer.clip;
            if (scene_.mode == CompareMode::Tiles && source.transform != ClipTransform{})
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

        if (scene_.mode == CompareMode::Wipe) {
            const double x = extent.width() * scene_.mix + scene_.canvasOffset.x();
            const double y = scene_.canvasOffset.y();
            p.setPen(QPen(QColor(12, 16, 19, 150), 3));
            p.drawLine(QPointF(x, y), QPointF(x, y + extent.height()));
            p.setPen(QPen(QColor(237, 239, 242, 220), 1));
            p.drawLine(QPointF(x, y), QPointF(x, y + extent.height()));
            const QRectF handle = wipeGrip(scene_, extent);
            p.setBrush(QColor(33, 37, 42, 235));
            p.setPen(QPen(QColor(215, 221, 226, 200), 1));
            p.drawRoundedRect(handle, 6, 6);
            p.drawLine(QPointF(x - 2, handle.center().y() - 4), QPointF(x - 2, handle.center().y() + 4));
            p.drawLine(QPointF(x + 2, handle.center().y() - 4), QPointF(x + 2, handle.center().y() + 4));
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
    std::vector<RasterFrame> raster;
    std::optional<std::pair<bool, bool>> traceVisibility;
    Drag drag = Drag::None;
    bool spaceDown = false, spaceUsed = false;
    bool eraseMoved = false;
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
    delete d->overlay;
    delete d->gpu;
}

void VideoCanvas::tracePosition(int projectFrame, int direction) {
    d->scene.trace.record("request", {d->scene.videoRevision, projectFrame, direction});
}

void VideoCanvas::setSources(std::vector<CanvasSource> sources, int projectFrame, int direction) {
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
    if (sources.empty()) d->scene.canvasOffset = {};
    d->scene.sources = std::move(sources);
    repaintSurfaces(sourcesChanged || overlayChanged);
}

bool VideoCanvas::awaitingVideoPresentation() const {
    if (d->scene.displayedRevision == d->scene.videoRevision || !isVisible()) return false;
    const auto *handle = window()->windowHandle();
    return handle && handle->isExposed();
}

void VideoCanvas::setAnnotations(const Annotations &annotations) {
    if (d->drag == Drag::Erase) cancelGesture();
    d->scene.annotations = annotations;
    d->overlay->update();
}

void VideoCanvas::setAnnotationFrame(std::optional<int> frame) {
    if (frame == d->scene.annotationFrame) return;
    if (pencilGestureActive()) cancelGesture();
    d->scene.annotationFrame = frame;
    if (!d->scene.annotations.frames.isEmpty()) d->overlay->update();
}

bool VideoCanvas::gestureActive() const {
    return d->drag != Drag::None;
}

bool VideoCanvas::pencilGestureActive() const {
    return d->scene.drawing.has_value() || d->drag == Drag::Erase;
}

QImage VideoCanvas::captureFrame(bool drawPencil) {
    QScopedValueRollback guard(d->scene.drawPencil, drawPencil);
    if (isVisible())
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

void VideoCanvas::setPencilTextMode(bool textMode) {
    if (d->scene.textMode == textMode) return;
    cancelGesture();
    d->scene.textMode = textMode;
    if (textMode) d->scene.eraserMode = false;
    updateHoverCursor(mapFromGlobal(QCursor::pos()), Qt::NoModifier);
}

void VideoCanvas::setPencilEraserMode(bool eraserMode) {
    if (d->scene.eraserMode == eraserMode) return;
    cancelGesture();
    d->scene.eraserMode = eraserMode;
    if (eraserMode) d->scene.textMode = false;
    updateHoverCursor(mapFromGlobal(QCursor::pos()), Qt::NoModifier);
}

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
    if (!std::isfinite(factor) || factor < 0 ||
        (factor == d->scene.zoom && d->scene.pan.isNull() && d->scene.canvasOffset.isNull())) return;
    d->scene.zoom = factor;
    d->scene.pan = {};
    d->scene.canvasOffset = {};
    cancelGesture();
    repaintSurfaces(true);
}

ViewportTool VideoCanvas::tool() const { return d->scene.tool; }

void VideoCanvas::setTool(ViewportTool tool) {
    if (tool == d->scene.tool) return;
    cancelGesture();
    d->scene.tool = tool;
    d->overlay->update();
    updateHoverCursor(mapFromGlobal(QCursor::pos()), Qt::NoModifier);
}

void VideoCanvas::setSelectedSource(int projectIndex) {
    if (d->scene.selected == projectIndex) return;
    d->scene.selected = projectIndex;
    d->overlay->update();
}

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
    d->raster.resize(layers.size());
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
        p.setTransform(imageTransform(box, source.transform, size()), true);
        p.translate(0.5, 0.5);
        const int turns = quarterTurns(frame);
        p.rotate(turns * 90);
        p.drawImage(QRectF(-0.5, -0.5, 1, 1), image, crop);
        p.restore();
    }
}

void VideoCanvas::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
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
    setMix((x - d->scene.canvasOffset.x()) / std::max(1, width()));
    if (mix() != previous) emit mixChanged(mix());
}

void VideoCanvas::cancelGesture() {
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
    if (d->spaceDown) { setCursor(Qt::OpenHandCursor); return; }
    if (zoom() > 0 && modifiers.testFlag(Qt::AltModifier)) { setCursor(Qt::OpenHandCursor); return; }
    if (tool() == ViewportTool::Pencil) {
        if (d->scene.eraserMode) setCursor(Qt::PointingHandCursor);
        else setCursor(d->scene.textMode ? Qt::IBeamCursor : Qt::CrossCursor);
        return;
    }
    if (wipeGrip(d->scene, size()).contains(point)) { setCursor(Qt::SplitHCursor); return; }
    if (tool() == ViewportTool::Scrub) { setCursor(Qt::SizeHorCursor); return; }
    const Pick hit = pickSource(d->scene, size(), devicePixelRatioF(), point);
    if (hit.projectIndex < 0) { unsetCursor(); return; }
    if (hit.action == Drag::RotateHandle || modifiers.testFlag(Qt::ControlModifier))
        setCursor(Qt::CrossCursor);
    else if (hit.action == Drag::ScaleCorner || modifiers.testFlag(Qt::ShiftModifier))
        setCursor(Qt::SizeFDiagCursor);
    else
        setCursor(Qt::OpenHandCursor);
}

void VideoCanvas::mousePressEvent(QMouseEvent *event) {
    if (d->drag != Drag::None) { event->ignore(); return; }
    const auto point = event->position();
    const auto mods = event->modifiers();
    const bool pan = event->button() == Qt::MiddleButton ||
                     (event->button() == Qt::LeftButton && mods.testFlag(Qt::AltModifier));
    if (event->button() == Qt::LeftButton && d->spaceDown && !d->scene.sources.empty()) {
        d->spaceUsed = true;
        d->drag = Drag::CanvasPan;
        d->initialPan = d->scene.canvasOffset;
        setCursor(Qt::ClosedHandCursor);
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
        if (d->scene.eraserMode) {
            d->drag = Drag::Erase;
            setCursor(Qt::PointingHandCursor);
        } else {
            const auto &notes = d->scene.annotations;
            const QSizeF reference = pencilReferenceSize();
            const QPointF first = d->scene.pencilTransform(reference, size()).inverted().map(point);
            if (d->scene.textMode) {
                event->accept();
                emit textPlaced(*d->scene.annotationFrame, reference, first);
                return;
            }
            d->scene.drawing = PencilGesture{*d->scene.annotationFrame, reference,
                                             {notes.settings.color, notes.settings.width, {first}}};
            d->drag = Drag::Pencil;
            d->overlay->update();
            setCursor(Qt::CrossCursor);
        }
    } else if (wipeGrip(d->scene, size()).contains(point)) {
        d->drag = Drag::Wipe;
        setCursor(Qt::SplitHCursor);
    } else if (tool() == ViewportTool::Scrub) {
        d->drag = Drag::Scrub;
        d->scrubOffset = 0;
        setCursor(Qt::SizeHorCursor);
    } else {
        d->picked = pickSource(d->scene, size(), devicePixelRatioF(), point);
        if (d->picked.projectIndex < 0) { event->accept(); return; }
        d->lastTransform = d->picked.transform;
        if (mods.testFlag(Qt::ControlModifier)) d->drag = Drag::Rotate;
        else if (mods.testFlag(Qt::ShiftModifier)) d->drag = Drag::Scale;
        else d->drag = d->picked.action;
        if (d->drag == Drag::Move) setCursor(Qt::ClosedHandCursor);
        else if (d->drag == Drag::Rotate || d->drag == Drag::RotateHandle) setCursor(Qt::CrossCursor);
        else setCursor(Qt::SizeFDiagCursor);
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
    case Drag::None: return;
    case Drag::Erase:
        d->eraseMoved |= delta.manhattanLength() >= QGuiApplication::styleHints()->startDragDistance();
        return;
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
        d->scene.pan = d->initialPan + delta;
        repaintSurfaces(true);
        return;
    case Drag::CanvasPan:
        d->scene.canvasOffset = d->initialPan + delta;
        repaintSurfaces(true);
        return;
    default: break;
    }

    const auto &pick = d->picked;
    ClipTransform transform = pick.transform;
    if (d->drag == Drag::Move) {
        transform.translation += QPointF(delta.x() / std::max(1, width()), delta.y() / std::max(1, height()));
    } else if (d->drag == Drag::Scale || d->drag == Drag::ScaleCorner) {
        double factor;
        if (d->drag == Drag::Scale) factor = std::exp2(delta.x() / 160.0);
        else {
            const double radius = QLineF(pick.center, d->pressed).length();
            if (radius < 1) return;
            factor = QLineF(pick.center, point).length() / radius;
        }
        transform.scale = std::clamp(pick.transform.scale * factor, ClipTransform::minScale, ClipTransform::maxScale);
    } else {
        double degrees = delta.x();
        if (d->drag == Drag::RotateHandle) {
            const auto start = d->pressed - pick.center;
            const auto end = point - pick.center;
            if (std::hypot(end.x(), end.y()) < 1) return;
            degrees = (std::atan2(end.y(), end.x()) - std::atan2(start.y(), start.x())) * 180 / std::numbers::pi;
        }
        transform.rotation = std::remainder(pick.transform.rotation + degrees, 360.0);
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
    const int next = d->drag == Drag::Move ? d->picked.next : -1;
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
        (zoom() != 0 || !d->scene.canvasOffset.isNull())) {
        cancelGesture();
        setZoom(0);
        emit zoomChanged(0);
        event->accept();
        return;
    }
    mousePressEvent(event);
}

} // namespace fv
