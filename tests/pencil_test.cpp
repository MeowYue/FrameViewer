#include "app/ReviewWindow.h"
#include "app/Theme.h"
#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QMouseEvent>
#include <QSettings>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>
#include <cstdio>
#include <stdexcept>

using namespace fv;
namespace {
void check(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}
template <class T> T *field(ReviewWindow &w, const char *name) {
    auto *item = w.findChild<T *>(name);
    check(item != nullptr, name);
    return item;
}
void stroke(VideoCanvas &canvas, QPoint start, QPoint end) {
    const auto send = [&](QEvent::Type type, QPoint pos, Qt::MouseButton button, Qt::MouseButtons held) {
        QMouseEvent event(type, QPointF(pos), QPointF(canvas.mapToGlobal(pos)), button, held, {});
        QApplication::sendEvent(&canvas, &event);
    };
    send(QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
    if (end != start)
        send(QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, end, Qt::LeftButton, Qt::NoButton);
}
QColor sample(VideoCanvas &canvas, QPoint pos) {
    const QImage image = canvas.grab().toImage();
    return image.pixelColor(qRound(pos.x() * image.devicePixelRatio()),
                            qRound(pos.y() * image.devicePixelRatio()));
}
int difference(QColor a, QColor b) {
    return std::max(
        {std::abs(a.red() - b.red()), std::abs(a.green() - b.green()), std::abs(a.blue() - b.blue())});
}
void seek(ReviewWindow &w, int frame) {
    check(QTest::qWaitFor([&] { return w.lastFrame() >= frame; }, 15000), "media timeline not ready");
    w.seek(frame);
    check(QTest::qWaitFor([&] { return w.presentedFrame() == frame; }, 15000),
          "project frame never presented");
}
void run(const QString &fixture, const QString &dir) {
    const QString project = dir + "/review.frameview";
    Scene original;
    original.fps = 60;
    original.clips.append(ClipSettings{fixture});
    original.mode = int(CompareMode::Single);
    original.sound = false;
    QString error;
    check(saveScene(project, original, error), "could not create old-format fixture");
    ReviewWindow w;
    w.resize(1060, 720);
    w.show();
    check(w.openProject(project, error), "could not open unannotated project");
    seek(w, 0);
    auto &cv = *field<VideoCanvas>(w, "videoCanvas");
    w.raise();
    w.activateWindow();
    QApplication::setActiveWindow(&w);
    cv.setFocus();
    QTest::keyClick(w.windowHandle(), Qt::Key_B);
    check(cv.tool() == ViewportTool::Pencil, "B did not select Pencil");
    auto &width = *field<QDoubleSpinBox>(w, "pencilWidth");
    width.setValue(12);
    auto &ghost = *field<QAbstractButton>(w, "pencilGhosting");
    auto &before = *field<QSpinBox>(w, "pencilBefore");
    auto &after = *field<QSpinBox>(w, "pencilAfter");
    auto &style = *field<QComboBox>(w, "pencilGhostStyle");
    auto &undo = *field<QAbstractButton>(w, "pencilUndo");
    const QPoint a(cv.width() / 3, cv.height() / 2), b(cv.width() * 2 / 3, cv.height() / 2);
    const QPoint tail(22, 7);
    const QColor ink = w.scene().annotations.settings.color;
    const QColor backgroundA = sample(cv, a);
    stroke(cv, a - tail, a + tail);
    check(w.scene().annotations.frames.value(0).size() == 1 && undo.isEnabled(), "first stroke was lost");
    check(w.scene().annotations.frames.value(0).first().width == 12, "width was lost");
    check(difference(sample(cv, a), ink) <= 3, "missing solid pencil on single-video canvas");
    seek(w, 1);
    check(difference(sample(cv, a), backgroundA) <= 3 && !undo.isEnabled(),
          "mark leaked onto repeated source image with ghosting off");
    seek(w, 2);
    stroke(cv, b, b);
    check(difference(sample(cv, b), ink) <= 3, "single-click dot not rendered");
    seek(w, 1);
    const QColor backgroundB = sample(cv, b);
    ghost.click();
    before.setValue(1);
    after.setValue(2);
    style.setCurrentIndex(0);
    auto blended = [&](QPoint pt, QColor background, double alpha) {
        const auto mix = [alpha](int lo, int hi) { return qRound((1 - alpha) * lo + alpha * hi); };
        QColor expected(mix(background.red(), ink.red()), mix(background.green(), ink.green()),
                        mix(background.blue(), ink.blue()));
        check(difference(sample(cv, pt), expected) <= 4, "wrong ghost opacity or frame distance");
    };
    blended(a, backgroundA, .5);
    blended(b, backgroundB, 2. / 3.);
    style.setCurrentIndex(1);
    blended(a, backgroundA, 1);
    blended(b, backgroundB, 1);
    before.setValue(0);
    blended(a, backgroundA, 0);
    blended(b, backgroundB, 1);
    after.setValue(0);
    blended(b, backgroundB, 0);
    check(w.writeProject(project, error), "unable to save marks");
    Scene loaded;
    check(loadScene(project, loaded, error) && loaded.annotations.referenceSize.isValid(),
          "missing brush reference");
    check(loaded.annotations.frames.keys() == QList<int>{0, 2} && loaded.annotations.settings.ghosting &&
              !loaded.annotations.settings.fade && loaded.annotations.settings.before == 0,
          "project changed mark settings");
    check(w.openProject(project, error), "saved scene could not reopen");
    seek(w, 2);
    check(difference(sample(cv, b), ink) <= 3, "dot missing after reopening project");
    before.setValue(1);
    after.setValue(2);
    undo.click();
    check(!w.scene().annotations.frames.contains(2) && w.scene().annotations.frames.contains(0),
          "undo changed the wrong project frame");
    // The two marks below occupy adjacent ticks at 60 fps and merge on the 24 fps grid.
    seek(w, 1);
    stroke(cv, b, b);
    auto &fps = *field<QComboBox>(w, "fps");
    fps.setCurrentIndex(fps.findData(24.));
    check(w.scene().fps == 24 && w.scene().annotations.frames.value(0).size() == 2,
          "rate change dropped colliding marks");
    QTest::keyClick(w.windowHandle(), Qt::Key_A);
    check(cv.tool() == ViewportTool::Scrub, "A failed to restore scrub");
    QTest::keyClick(w.windowHandle(), Qt::Key_V);
    check(cv.tool() == ViewportTool::Transform, "V failed to restore transform");
}
} // namespace
int main(int argc, char **argv) {
    VideoCanvas::configureGraphics();
    QApplication app(argc, argv);
    applyTheme(app);
    QTemporaryDir dir;
    app.setOrganizationName("FrameViewerTests");
    app.setApplicationName("Pencil");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
    try {
        check(dir.isValid() && app.arguments().size() == 2, "missing test media/directory");
        run(app.arguments()[1], dir.path());
        return 0;
    } catch (const std::exception &err) {
        std::fprintf(stderr, "Pencil test: %s\n", err.what());
        return 1;
    }
}
