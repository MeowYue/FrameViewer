#include "app/ReviewWindow.h"
#include "view/InlineTextEditor.h"

#include <QApplication>
#include <QJsonArray>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QWindow>
#include <cmath>
#include <stdexcept>

using namespace fv;

namespace {
void check(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}
void pointer(VideoCanvas &canvas, QEvent::Type type, QPointF point, Qt::KeyboardModifiers modifiers = {}) {
    const auto button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
    const auto held = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton;
    QMouseEvent event(type, point, canvas.mapToGlobal(point), button, held, modifiers);
    QCoreApplication::sendEvent(&canvas, &event);
}
void drag(VideoCanvas &canvas, QPointF from, QPointF to, Qt::KeyboardModifiers modifiers = {}) {
    pointer(canvas, QEvent::MouseButtonPress, from, modifiers);
    pointer(canvas, QEvent::MouseMove, to, modifiers);
    pointer(canvas, QEvent::MouseButtonRelease, to, modifiers);
}
void seek(ReviewWindow &window, int frame) {
    check(QTest::qWaitFor([&] { return window.lastFrame() >= frame; }, 8000), "Timeline not ready");
    window.seek(frame);
    check(QTest::qWaitFor([&] { return window.presentedFrame() == frame; }, 8000), "Frame not presented");
}

void exercise(const QString &path, const QString &movie) {
    ReviewWindow window;
    window.resize(1160, 780);
    window.show();
    window.activateWindow();
    QCoreApplication::processEvents();
    auto &canvas = *window.findChild<VideoCanvas *>();
    Scene scene;
    scene.sound = false;
    scene.clips.append(ClipSettings{movie});
    scene.mode = int(CompareMode::Single);
    auto &notes = scene.annotations;
    notes.referenceSize = {800, 480};
    notes.settings.ghosting = true;
    notes.settings.before = 1;
    notes.settings.after = 0;
    const QPointF a(280, 200), b(520, 280), center(400, 240), origin(370, 216);
    const QPointF tail(20, 0), ghost(310, 98);
    const QString literal = QStringLiteral("Move\n文字");
    notes.frames[0] = {PencilStroke{Qt::red, 9., {ghost}}};
    notes.frames[1] = {PencilStroke{Qt::yellow, 6., {a - tail, a, a + tail}},
                       PencilText{Qt::green, 20., origin, literal},
                       PencilStroke{Qt::magenta, 6., {b - tail, b + tail}}};
    notes.frames[4] = {PencilStroke{Qt::red, 20., {{220, 200}, {420, 200}}},
                       PencilStroke{Qt::blue, 12., {{520, 250}}},
                       PencilStroke{Qt::red, 4., {{240, 300}, {400, 460}}},
                       PencilStroke{Qt::transparent, 20., {{260, 420}}},
                       PencilText{Qt::green, 26., {470, 130}, "I           I"},
                       PencilStroke{Qt::yellow, 8., {{440, 350}, {560, 350}}},
                       PencilStroke{Qt::blue, 8., {{500, 310}, {500, 390}}}};
    notes.frames[6] = {PencilText{Qt::yellow, 24., origin, "lower"},
                       PencilText{Qt::red, 24., origin, "upper"}};
    QString error;
    check(saveScene(path, scene, error) && window.openProject(path, error), "Open fixture");
    check(QTest::qWaitFor([&] { return window.lastFrame() >= 2; }, 8000), "Timeline not ready");
    seek(window, 1);
    canvas.setFocus();
    window.findChild<QPushButton *>("transformTool")->click();
    const auto map = [&] {
        const double dpr = canvas.devicePixelRatioF();
        const auto pixels = (QSizeF(canvas.size()) * dpr).toSize();
        return canvas.referenceToImage(pixels) * QTransform::fromScale(1. / dpr, 1. / dpr);
    };
    const auto click = [&](QPointF ref, bool shift = false) {
        const auto point = map().map(ref);
        drag(canvas, point, point, shift ? Qt::ShiftModifier : Qt::NoModifier);
    };
    auto marks = [&] { return window.scene().annotations.frames.value(1); };
    auto same = [](QPointF p, QPointF q) { return QLineF(p, q).length() < 1.e-5; };
    int commits = 0, selected = 0;
    QObject::connect(&canvas, &VideoCanvas::annotationsTransformed, [&] { ++commits; });
    QObject::connect(&canvas, &VideoCanvas::annotationSelectionChanged, [&](int count) { selected = count; });
    auto *pencil = window.findChild<QPushButton *>("pencilTool");
    auto *marquee = window.findChild<QPushButton *>("pencilMarquee");
    auto *transform = window.findChild<QPushButton *>("pencilTransformSelection");
    auto *count = window.findChild<QLabel *>("pencilSelectionCount");
    check(pencil && marquee && transform && count, "Missing marquee tool or selection controls");
    const auto box = [&](QPointF from, QPointF to, bool shift = false) {
        drag(canvas, map().map(from), map().map(to), shift ? Qt::ShiftModifier : Qt::NoModifier);
    };
    pencil->click();
    marquee->click();
    seek(window, 4);
    // Only one pixel of the stroke's width, between sampled points.
    const auto ink = canvas.captureFrame(true);
    pointer(canvas, QEvent::MouseButtonPress, map().map(QPointF(380, 235)));
    const auto edge = map().map(QPointF(360, 209));
    pointer(canvas, QEvent::MouseMove, edge);
    check(canvas.marqueeActive() && canvas.captureFrame(true) == ink, "Marquee leaked into captured pixels");
    pointer(canvas, QEvent::MouseButtonRelease, edge);
    check(selected == 1, "Reverse marquee missed the edge of a long stroke");
    box({355, 185}, {355, 216});
    check(selected == 1, "A one-pixel-wide sweep missed the stroke");
    box({429, 209}, {450, 230});
    check(!selected, "Empty corner outside a round cap selected its bounding box");
    box({429, 195}, {450, 205});
    check(selected == 1, "Marquee missed the round end of a stroke");
    box({245, 410}, {275, 435});
    check(!selected, "Transparent ink or empty space inside a diagonal stroke's bounds was selected");
    box({500, 133}, {518, 149});
    check(!selected, "Marquee selected whitespace between letters");
    box({505, 235}, {535, 265});
    check(selected == 1, "Marquee missed a single-point mark");
    box({500, 350}, {500.25, 350.25});
    check(selected == 2, "Tiny marquee at an intersection only selected the topmost stroke");
    seek(window, 1);
    check(!selected && !transform->isEnabled(), "Marquee selection survived a frame change");
    box(ghost - QPointF(20, 10), ghost + QPointF(20, 10));
    check(!selected, "Marquee picked a ghost");
    pointer(canvas, QEvent::MouseButtonPress, map().map(QPointF(245, 178)));
    pointer(canvas, QEvent::MouseMove, map().map(QPointF(542, 304)));
    QTest::keyClick(&canvas, Qt::Key_Escape);
    pointer(canvas, QEvent::MouseButtonRelease, map().map(QPointF(542, 304)));
    check(!selected && !canvas.marqueeActive(), "Esc allowed a pending marquee to commit");
    box({245, 178}, {312, 224});
    box({290, 180}, {430, 260}, true); // Hits the first stroke again, and adds the text.
    check(selected == 2 && canvas.tool() == ViewportTool::Pencil && transform->isVisible() &&
          transform->isEnabled() && count->text().contains('2'),
          "Shift-marquee did not form a union in the Pencil Inspector");
    click(a, true);
    check(selected == 1, "Shift-click in marquee mode did not toggle a mark");
    QTest::keyClick(&canvas, Qt::Key_V);
    check(selected == 1 && canvas.tool() == ViewportTool::Transform, "V dropped the marquee selection");
    QTest::keyClick(&canvas, Qt::Key_Escape);
    check(!selected && !commits && !window.isDirty(), "Selecting or clearing marks edited the project");
    for (auto key : {Qt::Key_E, Qt::Key_W}) {
        pencil->click();
        marquee->click();
        box({245, 178}, {550, 308});
        QTest::keyClick(&canvas, key);
        check(selected == 3 && canvas.tool() == ViewportTool::Transform &&
              canvas.transformMode() == (key == Qt::Key_E ? TransformMode::Rotate : TransformMode::Move),
              "W/E failed to transfer the marquee selection directly to Transform");
        QTest::keyClick(&canvas, Qt::Key_Escape);
    }
    const auto image = canvas.captureFrame(false);
    const auto marked = canvas.captureFrame(true);
    check(image != marked, "Fixture must have visible annotations");
    click(ghost, true);
    check(selected == 0, "Shift selected an adjacent-frame ghost");
    click(a);
    check(selected == 1 && window.findChild<QWidget *>("markTransformInspector")->isVisible(),
          "Hit on a stroke did not switch to annotation controls");
    check(canvas.captureFrame(false) == image && canvas.captureFrame(true) == marked,
          "Selection outlines leaked into captured pixels");
    click(b, true);
    click(a, true);
    check(selected == 1 && !window.isDirty(), "Shift did not toggle without editing the project");

    const QPointF delta(20, -12);
    drag(canvas, map().map(b), map().map(b + delta));
    auto firstEdit = marks();
    check(commits == 1 && same(std::get<PencilStroke>(firstEdit[2]).points.front(), b - tail + delta) &&
          std::get<PencilStroke>(firstEdit[0]).points == std::get<PencilStroke>(notes.frames[1][0]).points &&
          std::get<PencilText>(firstEdit[1]).position == origin, "Individual movement changed another annotation");
    auto *undo = window.findChild<QPushButton *>("viewportPencilUndo");
    undo->click();
    check(canvas.captureFrame(true) == marked, "Undo failed to restore the original stroke");
    click(a);
    click(b, true);
    const auto textHit = origin + QPointF(10, 12);
    click(textHit, true);
    check(selected == 3, "Shift did not include text in a mixed selection");

    // A camera gesture should not edit data, and the next drag must use zoomed reference coordinates.
    const auto anchor = map().map(center);
    canvas.setZoomKeyDown(true);
    drag(canvas, anchor, anchor + QPointF(81, 0));
    canvas.setZoomKeyDown(false);
    drag(canvas, anchor, anchor + QPointF(12, 8), Qt::ControlModifier);
    check(selected == 3 && commits == 1, "Camera navigation changed the annotation selection");
    QTest::keyClick(&canvas, Qt::Key_Escape);
    pencil->click();
    marquee->click();
    box({560, 320}, {235, 187});
    transform->click();
    check(selected == 3 && canvas.tool() == ViewportTool::Transform &&
          window.findChild<QWidget *>("markTransformInspector")->isVisible(),
          "Zoomed mixed marquee did not transfer to Transform");
    const auto start = map().map(a), finish = map().map(a + delta);
    pointer(canvas, QEvent::MouseButtonPress, start);
    pointer(canvas, QEvent::MouseMove, finish);
    check(canvas.pencilGestureActive() && std::get<PencilText>(marks()[1]).position == origin,
          "Preview changed the project before release");
    const auto preview = canvas.captureFrame(true);
    pointer(canvas, QEvent::MouseButtonRelease, finish);
    check(canvas.captureFrame(true) == preview && selected == 3 && commits == 2 &&
          same(std::get<PencilText>(marks()[1]).position, origin + delta), "Group translation or preview failed");
    QTest::keyClick(&canvas, Qt::Key_E);
    const auto pivot = map().map(center + delta);
    drag(canvas, pivot + QPointF(38, 0), pivot + QPointF(0, 38));
    auto rotated = marks();
    const auto turn = [&](QPointF p) { return center + delta + QPointF(center.y() - p.y(), p.x() - center.x()); };
    const auto text = std::get<PencilText>(rotated[1]);
    check(commits == 3 && selected == 3 && same(text.position, turn(origin)) &&
          std::abs(text.rotation - 90.) < .001 && text.text == literal &&
          same(std::get<PencilStroke>(rotated[0]).points.back(), turn(a + tail)) &&
          same(std::get<PencilStroke>(rotated[2]).points.front(), turn(b - tail)),
          "Group rotation did not preserve paint order, geometry and Unicode text");
    check(window.scene().clips[0].transform == ClipTransform{}, "Mark gestures moved the underlying clip");
    check(canvas.captureFrame(true) != preview, "Rotation did not update the overlay");
    const auto layers = canvas.pencilMetadata(canvas.size(), true)["layers"].toArray();
    const auto label = layers.last().toObject()["texts"].toArray().first().toObject();
    check(label["text"] == literal && std::abs(label["rotation_degrees"].toDouble() - 90.) < .001,
          "MCP metadata lost transformed text or its rotation");
    undo->click();
    check(canvas.captureFrame(true) == preview && std::get<PencilText>(marks()[1]).rotation == 0.,
          "A single Undo did not revert the entire rotation");
    click(a + delta);
    click(b + delta, true);
    click(textHit + delta, true);
    drag(canvas, pivot + QPointF(38, 0), pivot + QPointF(0, 38));
    seek(window, 2);
    check(!canvas.hasAnnotationSelection(), "Changing frames preserved a stale selection");
    seek(window, 1);
    check(window.writeProject(path, error) && window.openProject(path, error), "Project round-trip");
    seek(window, 1);
    const auto reopened = std::get<PencilText>(marks()[1]);
    check(reopened.text == literal && same(reopened.position, text.position) &&
          std::abs(reopened.rotation - 90.) < .001, "Rotated text did not survive project reload");
    QTest::keyClick(&canvas, Qt::Key_W);
    click(turn(textHit));
    check(selected == 1, "Rotated text was not selectable");
    const auto clean = canvas.captureFrame(true);
    pointer(canvas, QEvent::MouseButtonPress, map().map(turn(textHit)));
    pointer(canvas, QEvent::MouseMove, map().map(turn(textHit) - delta));
    canvas.clearAnnotationSelection();
    pointer(canvas, QEvent::MouseButtonRelease, map().map(turn(textHit) - delta));
    check(canvas.captureFrame(true) == clean && !window.isDirty(), "Cancelled drag committed or left a preview");
    pencil->click();
    auto *textTool = window.findChild<QPushButton *>("pencilText");
    auto edit = [&](QPointF ref) {
        click(ref);
        auto *editor = canvas.findChild<InlineTextEditor *>("pencilTextEditor");
        check(editor && editor->isVisible(), "Text editor missing");
        return editor;
    };
    textTool->click();
    auto *editor = edit(turn(textHit));
    check(editor->text() == literal, "Rotated text was not editable after zooming and panning");
    QTest::keySequence(editor, QKeySequence::SelectAll);
    QTest::keyClicks(editor, "rotated");
    marquee->click();
    const auto changed = std::get<PencilText>(marks()[1]);
    check(!canvas.editingText() && marks().size() == 3 && changed.text == "rotated" &&
          changed.rotation == reopened.rotation && changed.position == reopened.position &&
          changed.color == reopened.color && changed.fontSize == reopened.fontSize,
          "Tool switch lost the edit, changed style or moved the rotated text");
    undo->click();
    check(canvas.captureFrame(true) == clean, "Undo failed to restore rotated text in place");
    box(turn(origin + QPointF(1, 6)), turn(origin + QPointF(20, 19)));
    check(selected == 1, "Marquee missed rotated text");
    window.findChild<QPushButton *>("pencilEraser")->click();
    click(turn(textHit));
    check(marks().size() == 2 && std::holds_alternative<PencilStroke>(marks()[1]),
          "Eraser failed to hit a rotated text item");
    textTool->click();
    seek(window, 7);
    editor = edit(textHit);
    check(editor->text().isEmpty(), "Text tool picked a ghost on another frame");
    QTest::keyClick(editor, Qt::Key_Escape);
    seek(window, 6);
    editor = edit(textHit);
    check(editor->text() == "upper", "Text tool failed to pick topmost overlapping text");
    QTest::keySequence(editor, QKeySequence::SelectAll);
    QTest::keyClicks(editor, "saved");
    check(window.writeProject(path, error) && !canvas.editingText() && window.openProject(path, error),
          "Could not save with an active text edit");
    const auto overlap = window.scene().annotations.frames.value(6);
    check(overlap.size() == 2 && std::get<PencilText>(overlap[0]).text == "lower" &&
          std::get<PencilText>(overlap[1]).text == "saved", "Save moved, duplicated or dropped edited text");
}
}

int main(int argc, char **argv) {
    VideoCanvas::configureGraphics();
    QApplication app(argc, argv);
    QTemporaryDir folder;
    QCoreApplication::setOrganizationName("FrameViewerTests");
    QCoreApplication::setApplicationName("MarkTransform");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, folder.path());
    try {
        check(folder.isValid() && argc == 2, "Missing media fixture");
        exercise(folder.filePath("marks.frameview"), app.arguments().at(1));
        return 0;
    } catch (const std::exception &error) {
        qCritical("%s", error.what());
        return 1;
    }
}
