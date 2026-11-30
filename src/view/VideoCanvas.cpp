#include "VideoCanvas.h"

#include "media/VideoSource.h"

#include <QGuiApplication>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLWidget>
#include <QPainter>
#include <QSurfaceFormat>
#include <QTimer>
#include <QVector4D>

extern "C" {
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <utility>

namespace fv {
namespace {

const QColor background(15, 17, 20);
const QRectF unitRect(0.0, 0.0, 1.0, 1.0);

struct Layer {
    size_t source;
    QRectF cell;
    QRectF clip;
    float opacity;
};

struct CanvasScene {
    std::vector<CanvasSource> sources;
    CompareMode mode = CompareMode::Single;
    double mix = 0.5;
    double zoom = 0.0;
    QPointF pan;

    std::vector<Layer> layers(QSize size) const {
        if (sources.empty() || size.isEmpty()) return {};
        const QRectF area(QPointF(0, 0), QSizeF(size));
        if (mode == CompareMode::Single || sources.size() == 1)
            return {{0, area, area, 1.f}};
        if (mode == CompareMode::Overlay)
            return {{0, area, area, 1.f}, {1, area, area, float(mix)}};
        if (mode == CompareMode::Wipe) {
            const double split = area.width() * mix;
            return {{0, area, QRectF(0, 0, split, area.height()), 1.f},
                    {1, area, QRectF(split, 0, area.width() - split, area.height()), 1.f}};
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
            QRectF cell(offset + double(i % columns) * (cellWidth + 1),
                        double(row) * (cellHeight + 1), cellWidth, cellHeight);
            result.push_back({i, cell, cell, 1.f});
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

struct TextureFrame {
    std::weak_ptr<const VideoFrame> uploaded;
    std::array<GLuint, 3> textures{};
    std::array<QSize, 3> sizes{};
    std::array<int, 3> components{};
};

class GpuSurface final : public QOpenGLWidget, protected QOpenGLExtraFunctions {
public:
    GpuSurface(CanvasScene &scene, std::function<void()> fallback, QWidget *parent)
        : QOpenGLWidget(parent), scene_(scene), fallback_(std::move(fallback)) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setFocusPolicy(Qt::NoFocus);
        setUpdateBehavior(QOpenGLWidget::NoPartialUpdate);
    }

    ~GpuSurface() override { releaseResources(); }

protected:
    void initializeGL() override {
        initializeOpenGLFunctions();
        cleanupConnection_ = connect(context(), &QOpenGLContext::aboutToBeDestroyed,
                                     this, [this] { releaseResources(); }, Qt::DirectConnection);
        static const char *vertexBody = R"(
            uniform vec4 destination;
            uniform vec4 crop;
            uniform int turns;
            out vec2 uv;
            void main() {
                vec2 p = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
                gl_Position = vec4(destination.xy + p * destination.zw, 0.0, 1.0);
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
            qWarning() << "FrameViewer video shader:" << program_->log();
            QTimer::singleShot(0, this, fallback_);
            return;
        }
        glGenVertexArrays(1, &vao_);
        program_->setUniformValue("plane0", 0);
        program_->setUniformValue("plane1", 1);
        program_->setUniformValue("plane2", 2);
        destination_ = program_->uniformLocation("destination");
        crop_ = program_->uniformLocation("crop");
        turns_ = program_->uniformLocation("turns");
        layoutId_ = program_->uniformLocation("layoutId");
        coefficients_ = program_->uniformLocation("coefficients");
        yuvScale_ = program_->uniformLocation("yuvScale");
        opacity_ = program_->uniformLocation("opacity");
        program_->release();
    }

    void paintGL() override {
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
            program_->setUniformValue(destination_, QVector4D(2 * box.left() / width() - 1,
                                      1 - 2 * box.top() / height(), 2 * box.width() / width(),
                                      -2 * box.height() / height()));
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
    }

private:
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
        if (!context() || !context()->isValid()) return;
        makeCurrent();
        for (auto &slot : frames_) glDeleteTextures(3, slot.textures.data());
        frames_.clear();
        if (vao_) glDeleteVertexArrays(1, &vao_);
        vao_ = 0;
        program_.reset();
        doneCurrent();
    }

    CanvasScene &scene_;
    std::function<void()> fallback_;
    std::unique_ptr<QOpenGLShaderProgram> program_;
    std::vector<TextureFrame> frames_;
    GLuint vao_ = 0;
    int destination_, crop_, turns_, layoutId_, coefficients_, yuvScale_, opacity_;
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

class CanvasOverlay final : public QWidget {
public:
    CanvasOverlay(CanvasScene &scene, QWidget *parent) : QWidget(parent), scene_(scene) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        setFocusPolicy(Qt::NoFocus);
    }

protected:
    void paintEvent(QPaintEvent *) override {
        if (scene_.sources.size() < 2 || scene_.mode == CompareMode::Single) return;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        QFont labelFont = font();
        labelFont.setPixelSize(11);
        labelFont.setWeight(QFont::Medium);
        p.setFont(labelFont);

        for (const auto &layer : scene_.layers(size())) {
            const bool right = scene_.mode == CompareMode::Wipe && layer.source == 1;
            const bool sharedCell = scene_.mode == CompareMode::Overlay;
            QRectF placement = layer.clip;
            if (sharedCell) {
                placement.setWidth(placement.width() / 2);
                if (layer.source == 1) placement.moveRight(width());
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
            const double x = width() * scene_.mix;
            p.setPen(QPen(QColor(12, 16, 19, 150), 3));
            p.drawLine(QPointF(x, 0), QPointF(x, height()));
            p.setPen(QPen(QColor(237, 239, 242, 220), 1));
            p.drawLine(QPointF(x, 0), QPointF(x, height()));
            const QRectF handle(x - 8, height() / 2.0 - 14, 16, 28);
            p.setBrush(QColor(33, 37, 42, 235));
            p.setPen(QPen(QColor(215, 221, 226, 200), 1));
            p.drawRoundedRect(handle, 6, 6);
            p.drawLine(QPointF(x - 2, handle.center().y() - 4), QPointF(x - 2, handle.center().y() + 4));
            p.drawLine(QPointF(x + 2, handle.center().y() - 4), QPointF(x + 2, handle.center().y() + 4));
        }
    }

private:
    CanvasScene &scene_;
};

bool hasGraphicsContext() {
    const QString platform = QGuiApplication::platformName();
    if (platform == QStringLiteral("offscreen") || platform == QStringLiteral("minimal") ||
        qEnvironmentVariableIntValue("FRAMEVIEWER_SOFTWARE_RENDER") != 0) return false;
    QOpenGLContext probe;
    probe.setFormat(QSurfaceFormat::defaultFormat());
    if (!probe.create()) return false;
    const auto format = probe.format();
    return format.majorVersion() > 3 || (format.majorVersion() == 3 &&
           (probe.isOpenGLES() || format.minorVersion() >= 2));
}

} // namespace

struct VideoCanvas::Impl {
    CanvasScene scene;
    GpuSurface *gpu = nullptr;
    CanvasOverlay *overlay = nullptr;
    std::vector<RasterFrame> raster;
    bool draggingWipe = false;
    Qt::MouseButton panButton = Qt::NoButton;
    QPointF lastPanPoint;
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
    setFocusPolicy(Qt::NoFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setAttribute(Qt::WA_OpaquePaintEvent);
    if (hasGraphicsContext())
        d->gpu = new GpuSurface(d->scene, [this] { switchToSoftware(); }, this);
    d->overlay = new CanvasOverlay(d->scene, this);
}

VideoCanvas::~VideoCanvas() {
    delete d->overlay;
    delete d->gpu;
}

void VideoCanvas::setSources(std::vector<CanvasSource> sources) {
    bool labelsChanged = sources.size() != d->scene.sources.size();
    bool framesChanged = labelsChanged;
    for (size_t i = 0; i < sources.size(); ++i) {
        auto &source = sources[i];
        source.crop = source.crop.intersected(unitRect);
        if (source.crop.isEmpty()) source.crop = unitRect;
        if (i >= d->scene.sources.size()) continue;
        const auto &before = d->scene.sources[i];
        labelsChanged |= source.label != before.label;
        framesChanged |= source.frame != before.frame || source.crop != before.crop;
    }
    if (!labelsChanged && !framesChanged) return;
    d->scene.sources = std::move(sources);
    repaintSurfaces(labelsChanged);
}

void VideoCanvas::setMode(CompareMode mode) {
    if (mode == d->scene.mode) return;
    d->scene.mode = mode;
    d->draggingWipe = false;
    d->panButton = Qt::NoButton;
    unsetCursor();
    repaintSurfaces(true);
}

void VideoCanvas::setMix(double mix) {
    if (!std::isfinite(mix)) return;
    mix = std::clamp(mix, 0.0, 1.0);
    if (mix == d->scene.mix) return;
    d->scene.mix = mix;
    repaintSurfaces(d->scene.mode == CompareMode::Wipe);
}

void VideoCanvas::setZoom(double factor) {
    if (!std::isfinite(factor) || factor < 0 || (factor == d->scene.zoom && d->scene.pan.isNull())) return;
    d->scene.zoom = factor;
    d->scene.pan = {};
    d->panButton = Qt::NoButton;
    unsetCursor();
    repaintSurfaces(false);
}

double VideoCanvas::zoom() const { return d->scene.zoom; }

CompareMode VideoCanvas::mode() const { return d->scene.mode; }
double VideoCanvas::mix() const { return d->scene.mix; }

void VideoCanvas::repaintSurfaces(bool geometryChanged) {
    if (d->gpu) d->gpu->update();
    else update();
    if (geometryChanged) d->overlay->update();
}

void VideoCanvas::switchToSoftware() {
    auto *gpu = std::exchange(d->gpu, nullptr);
    if (!gpu) return;
    gpu->hide();
    gpu->deleteLater();
    update();
}

void VideoCanvas::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.fillRect(rect(), background);
    if (d->gpu) return;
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
        p.translate(box.center());
        const int turns = quarterTurns(frame);
        p.rotate(turns * 90);
        QSizeF unrotated = box.size();
        if (turns % 2) unrotated.transpose();
        p.drawImage(QRectF(-unrotated.width() / 2, -unrotated.height() / 2,
                           unrotated.width(), unrotated.height()), image, crop);
        p.restore();
    }
}

void VideoCanvas::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    if (d->gpu) d->gpu->setGeometry(rect());
    d->overlay->setGeometry(rect());
}

void VideoCanvas::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    if (d->gpu) QTimer::singleShot(0, this, [this] {
        if (d->gpu && d->gpu->isVisible() && !d->gpu->isValid())
            switchToSoftware();
    });
}

void VideoCanvas::updateMixFromMouse(double x) {
    const double previous = mix();
    setMix(x / std::max(1, width()));
    if (mix() != previous) emit mixChanged(mix());
}

void VideoCanvas::mousePressEvent(QMouseEvent *event) {
    const bool pan = event->button() == Qt::MiddleButton ||
                     (event->button() == Qt::LeftButton && event->modifiers().testFlag(Qt::AltModifier));
    if (pan && zoom() > 0) {
        d->panButton = event->button();
        d->lastPanPoint = event->position();
        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    if (!pan && event->button() == Qt::LeftButton && mode() == CompareMode::Wipe &&
        d->scene.sources.size() >= 2 && std::abs(event->position().x() - width() * mix()) < 10) {
        d->draggingWipe = true;
        setCursor(Qt::SplitHCursor);
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void VideoCanvas::mouseMoveEvent(QMouseEvent *event) {
    if (d->panButton != Qt::NoButton) {
        d->scene.pan += event->position() - d->lastPanPoint;
        d->lastPanPoint = event->position();
        repaintSurfaces(false);
        event->accept();
        return;
    }
    if (d->draggingWipe) {
        updateMixFromMouse(event->position().x());
        event->accept();
        return;
    }
    if (zoom() > 0 && event->modifiers().testFlag(Qt::AltModifier))
        setCursor(Qt::OpenHandCursor);
    else if (mode() == CompareMode::Wipe && d->scene.sources.size() >= 2 &&
             std::abs(event->position().x() - width() * mix()) < 9)
        setCursor(Qt::SplitHCursor);
    else
        unsetCursor();
    QWidget::mouseMoveEvent(event);
}

void VideoCanvas::mouseReleaseEvent(QMouseEvent *event) {
    if (d->panButton != Qt::NoButton && event->button() == d->panButton) {
        d->scene.pan += event->position() - d->lastPanPoint;
        d->panButton = Qt::NoButton;
        unsetCursor();
        repaintSurfaces(false);
        event->accept();
        return;
    }
    if (d->draggingWipe && event->button() == Qt::LeftButton) {
        d->draggingWipe = false;
        updateMixFromMouse(event->position().x());
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void VideoCanvas::mouseDoubleClickEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton) {
        const bool changed = zoom() != 0.0;
        d->draggingWipe = false;
        setZoom(0);
        if (changed) emit zoomChanged(0);
        event->accept();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

} // namespace fv
