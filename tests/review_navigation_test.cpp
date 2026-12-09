#include "app/ReviewWindow.h"

#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QImage>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <stdexcept>

using namespace fv;

namespace {
void require(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}
template<class T> T *widget(QWidget &window, const char *id) {
    auto *result = window.findChild<T *>(id);
    require(result, id);
    return result;
}
bool green(const QImage &image, double x) {
    const auto color = image.pixelColor(int(image.width() * x), image.height() / 2);
    return color.green() > 140 && color.red() < 40;
}
bool red(const QImage &image, double x) {
    const auto color = image.pixelColor(int(image.width() * x), image.height() / 2);
    return color.red() > 140 && color.green() < 40;
}
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    QTemporaryDir dir;
    app.setOrganizationName("FrameViewerTest");
    app.setApplicationName("ReviewNavigation");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
    try {
        ReviewWindow window;
        window.resize(1180, 760);
        window.show();
        QStringList paths;
        for (const auto color : {QColor(Qt::red), QColor(Qt::green)}) {
            QImage image(320, 180, QImage::Format_RGB32);
            image.fill(color);
            paths << dir.filePath(QString::number(paths.size()) + ".png");
            require(image.save(paths.last()), "PNG fixture");
        }
        window.addMedia(paths);
        auto *canvas = widget<VideoCanvas>(window, "videoCanvas");
        auto *list = widget<QListWidget>(window, "sources");
        auto *solo = widget<QPushButton>(window, "isolateSource");
        auto *zoom = widget<QComboBox>(window, "zoom");
        auto ready = [&] {
            QElapsedTimer deadline;
            deadline.start();
            do {
                QTest::qWait(5);
                if (window.presentedFrame() == 0 && window.source(1) && window.source(1)->info().ready) return;
            } while (deadline.elapsed() < 8000);
            throw std::runtime_error("Presentation timed out");
        };
        window.setMode(CompareMode::Tiles);
        ready();
        widget<QPushButton>(window, "pencilTool")->click();
        list->setCurrentRow(1);
        list->setFocus();
        ready();
        auto original = canvas->captureFrame(false);
        require(red(original, .25) && green(original, .75), "Expected red and green tiles");
        QString error;
        require(window.writeProject(dir.filePath("saved.frameview"), error), "Save");
        solo->click();
        ready();
        const auto isolated = canvas->captureFrame(false);
        require(!red(isolated, .25) && green(isolated, .75), "Isolate must hide other assets in place");
        require(canvas->tool() == ViewportTool::Pencil, "Inspector stole the pencil tool");
        QTest::keyClick(list, Qt::Key_F);
        require(zoom->currentData().toDouble() < 0. && !window.isFullScreen(), "F from the list must fit the selected asset");
        require(green(canvas->captureFrame(false), .5), "F did not center the selected image");
        const QPoint anchor(canvas->width() / 2, canvas->height() / 2);
        auto projection = [&] { return canvas->referenceToImage(canvas->size()); };
        const auto beforeZoom = projection();
        const QPointF underCursor = beforeZoom.inverted().map(QPointF(anchor));
        QTest::keyPress(list, Qt::Key_Z);
        require(canvas->zoomKeyDown(), "Hold Z from the list");
        QTest::mousePress(canvas, Qt::LeftButton, Qt::NoModifier, anchor);
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::NoModifier, anchor + QPoint(120, 0));
        require(projection().m11() > beforeZoom.m11() * 1.4 &&
                QLineF(projection().map(underCursor), anchor).length() < .01, "Zoom did not stay anchored at cursor");
        QTest::keyRelease(canvas, Qt::Key_Z);
        require(!canvas->zoomKeyDown(), "Z release across focus");
        const QPoint panBy(-31, 24);
        QTest::mousePress(canvas, Qt::LeftButton, Qt::ControlModifier, anchor);
        QTest::mouseRelease(canvas, Qt::LeftButton, Qt::ControlModifier, anchor + panBy);
        require(QLineF(projection().map(underCursor), anchor + panBy).length() < .01 &&
                window.scene().annotations.frames.isEmpty(), "Ctrl-drag should pan while using the pencil");
        zoom->setCurrentIndex(zoom->findData(0.));
        require(zoom->findData(-1.) < 0, "Reset must clear the custom zoom entry");
        solo->click();
        ready();
        require(window.scene().mode == int(CompareMode::Tiles) && canvas->captureFrame(false) == original &&
                !window.isDirty(), "Navigation changed the saved composition");
        window.setMode(CompareMode::Overlay);
        const int a = window.scene().primary, b = window.scene().reference;
        list->setCurrentRow(b);
        require(window.scene().primary == a && window.scene().reference == b, "Picking a reference with B swapped the pair");
        solo->click();
        ready();
        const auto reference = canvas->captureFrame(false);
        require(b == 0 ? red(reference, .5) : green(reference, .5), "Isolating reference must ignore overlay opacity");
        list->setCurrentRow(a);
        ready();
        require(canvas->isolatedSource() == a && window.scene().primary == a, "Selection in isolate must follow list");
        solo->click();
        require(window.scene().primary == a && window.scene().reference == b, "Lost original pair");
        widget<QPushButton>(window, "transformTool")->click();
        QTest::keyClick(list, Qt::Key_R);
        require(canvas->transformMode() == TransformMode::Scale, "R from list");
        QTest::keyClick(list, Qt::Key_D);
        require(canvas->pivotEditing(), "D from list");
        QTest::keyClick(canvas, Qt::Key_D);
        require(!canvas->pivotEditing(), "D from viewport");
        QLineEdit editor(&window);
        editor.show();
        editor.setFocus();
        QTest::keyClicks(&editor, "fwerdz");
        require(editor.text() == "fwerdz" && canvas->transformMode() == TransformMode::Scale &&
                !canvas->pivotEditing(), "Editing text must preserve letters and gizmo mode");
        solo->click();
        require(window.removeClip(canvas->isolatedSource()), "Remove isolated item");
        require(canvas->isolatedSource() == -1 && !solo->isChecked(), "Deleting the isolated item must exit isolate");
        return 0;
    } catch (const std::exception &e) {
        qCritical("%s", e.what());
        return 1;
    }
}
