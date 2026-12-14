#include "app/ReviewWindow.h"
#include "app/Theme.h"

#include <QApplication>
#include <QDoubleSpinBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <stdexcept>

using namespace fv;

namespace {
void check(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}

bool nearColor(QColor a, QColor b) {
    return std::max({std::abs(a.red() - b.red()), std::abs(a.green() - b.green()),
                     std::abs(a.blue() - b.blue())}) <= 3;
}

void exercise(const QString &file, const QString &movie) {
    Scene scene;
    scene.sound = false;
    scene.clips.append(ClipSettings{movie});
    auto &notes = scene.annotations;
    notes.referenceSize = {800, 480};
    notes.frames[0] = {PencilStroke{Qt::green, 12., {{125, 160}, {125, 260}}},
                       PencilText{Qt::cyan, 30., {630, 192}, "M"}};
    notes.settings.ghosting = true;
    notes.settings.fade = false;
    PencilStroke ghost{Qt::red, 18., {{360, 210}, {450, 210}}};
    ghost.setMarker();
    notes.frames[1] = {ghost};
    QString error;
    check(saveScene(file, scene, error), "Could not save marker fixture");

    ReviewWindow window;
    window.resize(1160, 780);
    window.show();
    auto open = [&] {
        check(window.openProject(file, error), "Could not open marker fixture");
        check(QTest::qWaitFor([&] { return window.presentedFrame() == 0; }, 10000), "Video unavailable");
    };
    open();
    auto &canvas = *window.findChild<VideoCanvas *>();
    auto click = [&](const char *id) {
        auto *button = window.findChild<QPushButton *>(id);
        check(button && button->isEnabled(), id);
        button->click();
    };
    click("pencilTool");
    auto *pen = window.findChild<QDoubleSpinBox *>("pencilWidth");
    auto *marker = window.findChild<QDoubleSpinBox *>("pencilMarkerWidth");
    check(pen && marker && marker->value() == 24., "Missing default marker width");
    pen->setValue(7.);
    click("pencilMarker");
    check(marker->isVisible() && !pen->isVisible(), "Wrong width control for marker");
    marker->setValue(44.);
    click("pencilDraw");
    check(pen->value() == 7. && marker->value() == 44., "Pen and marker width must be independent");
    click("pencilMarker");
    QApplication::processEvents();

    const auto clean = canvas.captureFrame(false);
    const auto pixels = canvas.referenceToImage(clean.size());
    const auto pixel = [&](int x, int y) { return pixels.map(QPointF(x, y)).toPoint(); };
    const auto pointer = [&](QEvent::Type type, int x, int y) {
        const QPointF pos = pixels.map(QPointF(x, y)) / canvas.devicePixelRatioF();
        const auto button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
        const auto held = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton;
        QMouseEvent event(type, pos, canvas.mapToGlobal(pos), button, held, {});
        QApplication::sendEvent(&canvas, &event);
    };
    const auto ink = notes.settings.color;
    const auto verify = [&](const QImage &image) {
        // Sample the dark video and the bright frame numbers, including the red ghost underneath.
        bool dark = false, light = false;
        for (int x = 240; x < 560; x += 2) {
            const auto pt = pixel(x, 210);
            const auto base = clean.pixelColor(pt);
            dark |= base.red() < 50;
            light |= base.red() > 200;
            const auto mix = [](int a, int b) { return qRound(.6 * a + .4 * b); };
            const QColor expected(mix(base.red(), ink.red()), mix(base.green(), ink.green()),
                                  mix(base.blue(), ink.blue()));
            check(nearColor(image.pixelColor(pt), expected), "Marker lost its fixed 40% coverage");
        }
        check(dark && light, "Expected two contrasting video colors under the marker");
        check(nearColor(image.pixelColor(pixel(125, 210)), Qt::green), "Marker covered ordinary ink");
    };
    pointer(QEvent::MouseButtonPress, 65, 210);
    pointer(QEvent::MouseMove, 735, 210);
    pointer(QEvent::MouseMove, 65, 210);
    verify(canvas.captureFrame(true));
    pointer(QEvent::MouseButtonRelease, 65, 210);
    const auto first = canvas.captureFrame(true);
    verify(first);
    bool textVisible = false;
    for (int y = 195; y <= 227; ++y)
        for (int x = 630; x <= 665; ++x)
            textVisible |= nearColor(first.pixelColor(pixel(x, y)), Qt::cyan);
    check(textVisible, "Marker covered the text");
    check(!nearColor(first.pixelColor(pixel(180, 228)), clean.pixelColor(pixel(180, 228))) &&
           nearColor(first.pixelColor(pixel(180, 237)), clean.pixelColor(pixel(180, 237))),
          "Marker ignored the selected width");
    for (int i = 0; i < 10; ++i) {
        pointer(QEvent::MouseButtonPress, 65, 210);
        pointer(QEvent::MouseButtonRelease, 735, 210);
    }
    verify(canvas.captureFrame(true));
    click("pencilUndo");
    check(window.scene().annotations.frames.value(0).size() == 12, "Undo did not remove exactly one marker");
    check(window.writeProject(file, error), "Could not save marker strokes");
    open();
    const auto saved = window.scene().annotations.frames.value(0);
    check(saved.size() == 12, "Project lost marker strokes");
    const auto &last = std::get<PencilStroke>(saved.last());
    check(last.marker && last.width == 44. && last.color.alpha() == 102 &&
          marker->value() == 44. && pen->value() == 7., "Project lost marker properties");
    verify(canvas.captureFrame(true));

    // Picking follows the visible layers: the older opaque green line is on top.
    click("pencilTool");
    click("pencilEraser");
    pointer(QEvent::MouseButtonPress, 125, 210);
    pointer(QEvent::MouseButtonRelease, 125, 210);
    check(!nearColor(canvas.captureFrame(true).pixelColor(pixel(125, 210)), Qt::green),
          "Eraser picked a marker behind the visible pen");
    click("pencilUndo");
    verify(canvas.captureFrame(true));

    click("pencilMarquee");
    pointer(QEvent::MouseButtonPress, 190, 202);
    pointer(QEvent::MouseButtonRelease, 220, 218);
    click("pencilTransformSelection");
    pointer(QEvent::MouseButtonPress, 200, 210);
    pointer(QEvent::MouseMove, 200, 300);
    const auto moved = canvas.captureFrame(true);
    check(nearColor(moved.pixelColor(pixel(200, 210)), clean.pixelColor(pixel(200, 210))) &&
          !nearColor(moved.pixelColor(pixel(200, 300)), clean.pixelColor(pixel(200, 300))),
          "Group move left overlapping markers behind or lost the preview");
    pointer(QEvent::MouseButtonRelease, 200, 300);
    check(nearColor(moved.pixelColor(pixel(200, 300)), canvas.captureFrame(true).pixelColor(pixel(200, 300))),
          "Marker transform did not match the preview");
    click("viewportPencilUndo");
    verify(canvas.captureFrame(true));
}
} // namespace

int main(int argc, char **argv) {
    VideoCanvas::configureGraphics();
    QApplication app(argc, argv);
    applyTheme(app);
    QTemporaryDir dir;
    if (argc != 2 || !dir.isValid()) return 2;
    app.setOrganizationName("FrameViewerTests");
    app.setApplicationName("Marker");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
    try {
        exercise(dir.filePath("marker.frameview"), app.arguments().at(1));
    } catch (const std::exception &e) {
        qCritical("%s", e.what());
        return 1;
    }
    return 0;
}
