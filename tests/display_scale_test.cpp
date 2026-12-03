#include "app/ProjectTabs.h"
#include "app/ReviewWindow.h"

#include <QApplication>
#include <QBackingStore>
#include <QJsonArray>
#include <QJsonObject>
#include <QScreen>
#include <QStackedWidget>
#include <QTest>
#include <QWindow>
#include <qpa/qplatformnativeinterface.h>

#include <cstdio>
#include <stdexcept>

namespace {
void check(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}

// Change the logical DPI of the very same screen, leaving native client pixels fixed.
// The offscreen QPA plugin exposes this hook specifically for virtual display setup.
void setDisplayDpi(int dpi) {
    auto *platform = QGuiApplication::platformNativeInterface();
    using Configure = void (*)(const QJsonObject &, QPlatformNativeInterface *);
    const auto configure = reinterpret_cast<Configure>(platform->nativeResourceForIntegration("setConfiguration"));
    check(configure, "offscreen display configuration unavailable");
    const QJsonObject screen{{"name", ""}, {"width", 2800}, {"height", 1800}, {"logicalDpi", dpi}};
    configure({{"screens", QJsonArray{screen}}}, platform);
}

// Read the composited physical image. QWidget::grab() would repaint on demand
// and could conceal an already stale or clipped backing store.
bool displayedMark(QBackingStore *store, QSize nativeSize, QPoint position, QColor color) {
    store->beginPaint(QRegion{});
    auto *pixels = dynamic_cast<QImage *>(store->paintDevice());
    const bool visible = pixels && pixels->size() == nativeSize && pixels->rect().contains(position) &&
                         pixels->pixelColor(position) == color;
    store->endPaint();
    return visible;
}

void run() {
    setDisplayDpi(96);
    QApplication::processEvents();
    fv::ProjectTabs window;
    const QSize nativePixels(1800, 1100);
    window.resize(nativePixels);
    window.show();
    check(QTest::qWaitForWindowExposed(&window), "window not exposed");
    QWindow *handle = window.windowHandle();
    auto *screen = handle->screen();

    auto *canvas = window.findChild<fv::VideoCanvas *>();
    check(canvas, "canvas missing");
    auto *transport = window.findChild<QWidget *>("transport");
    check(transport, "transport missing");
    auto *stack = qobject_cast<QStackedWidget *>(canvas->parentWidget());
    check(stack, "canvas stack missing");
    stack->setCurrentWidget(canvas);
    fv::Annotations notes;
    notes.referenceSize = canvas->size();
    const QColor color(247, 21, 91);
    const QPointF dot(notes.referenceSize.width() * .89, notes.referenceSize.height() * .88);
    notes.frames[0].append(fv::PencilStroke{color, 20, {dot}});
    canvas->setAnnotations(notes);
    canvas->setAnnotationFrame(0);

    for (int dpi : {96, 192, 144, 120, 96}) {
        setDisplayDpi(dpi);
        const qreal scale = dpi / 96.;
        const QSize logicalSize = nativePixels / scale;
        const bool correct = QTest::qWaitFor([&] {
            return handle->devicePixelRatio() == scale && handle->screen() == screen &&
                   handle->size() == logicalSize && window.size() == logicalSize &&
                   window.backingStore()->size() == logicalSize && canvas->size() == stack->contentsRect().size();
        }, 2000);
        if (!correct) {
            qWarning() << "DPI" << dpi << "ratio" << handle->devicePixelRatio() << "expected" << logicalSize
                       << "native window" << handle->size() << "widget" << window.size()
                       << "backing store" << window.backingStore()->size();
        }
        check(correct, "screen scale left logical widget geometry or backing store stale");
        check(QTest::qWaitFor([&] {
            QRegion occupied;
            for (auto *child : transport->findChildren<QWidget *>(Qt::FindDirectChildrenOnly)) {
                if (!transport->rect().contains(child->geometry()) || occupied.intersects(child->geometry()))
                    return false;
                occupied += child->geometry();
            }
            return true;
        }, 2000), "display scale clipped or overlapped playback controls");
        const QSizeF reference = notes.referenceSize;
        const double fit = std::min(canvas->width() / reference.width(), canvas->height() / reference.height());
        const QPointF offset = (QPointF(canvas->width(), canvas->height()) -
                                QPointF(reference.width(), reference.height()) * fit) / 2.;
        const QPointF sample = canvas->mapTo(&window, QPoint(0, 0)) + offset + dot * fit;
        check(QTest::qWaitFor([&] {
            return displayedMark(window.backingStore(), nativePixels, (sample * scale).toPoint(), color);
        }, 2000), "bottom-right paused canvas mark missing from displayed backing pixels");
    }
}
} // namespace

int main(int argc, char **argv) {
    fv::VideoCanvas::configureGraphics();
    QApplication app(argc, argv);
    app.setOrganizationName("FrameViewerTests");
    app.setApplicationName("DisplayScale");
    try {
        run();
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "Display scale test: %s\n", error.what());
        return 1;
    }
}
