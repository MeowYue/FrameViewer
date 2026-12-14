#include "app/ReviewWindow.h"
#include "app/Theme.h"
#include "app/Timeline.h"
#include "view/InlineTextEditor.h"
#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QInputMethodEvent>
#include <QJsonArray>
#include <QMouseEvent>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <utility>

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
QColor sample(QWidget &widget, QPoint pos) {
    const QImage image = widget.grab().toImage();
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
void checkPencilTools(ReviewWindow &w, VideoCanvas &canvas) {
    check(!w.findChild<QComboBox *>("pencilMarkType"), "Pencil tool dropdown still present");
    const std::pair<QPushButton *, PencilTool> tools[] = {
        {field<QPushButton>(w, "pencilDraw"), PencilTool::Draw},
        {field<QPushButton>(w, "pencilMarker"), PencilTool::Marker},
        {field<QPushButton>(w, "pencilText"), PencilTool::Text},
        {field<QPushButton>(w, "pencilEraser"), PencilTool::Eraser},
        {field<QPushButton>(w, "pencilMarquee"), PencilTool::Marquee},
    };
    check(tools[0].first->isChecked(), "Pencil should start in draw mode");
    QApplication::processEvents();
    const auto *sidebar = field<QWidget>(w, "sidebar");
    const auto *width = field<QDoubleSpinBox>(w, "pencilWidth");
    const auto *markerWidth = field<QDoubleSpinBox>(w, "pencilMarkerWidth");
    QRect previous;
    for (const auto &[button, mode] : tools) {
        check(button->isVisible() && !button->icon().isNull() && !button->toolTip().isEmpty() &&
                  !button->accessibleName().isEmpty(), "Missing pencil tool icon or description");
        const QRect tile(button->mapTo(sidebar, QPoint()), button->size());
        check(button->fontMetrics().horizontalAdvance(button->text()) + 4 <= tile.width(),
              "Inspector tool caption does not fit");
        check(sidebar->rect().contains(tile) && (previous.isNull() ||
              (tile.top() == previous.top() && tile.left() > previous.right())),
              "Pencil tool row is clipped or overlapping");
        previous = tile;
        button->click();
        check(canvas.pencilTool() == mode, "Inspector button selected the wrong tool");
        check(width->isVisible() == (mode == PencilTool::Draw) &&
              markerWidth->isVisible() == (mode == PencilTool::Marker),
              "Independent draw and marker width controls are not switching");
        for (const auto &[candidate, other] : tools)
            check(candidate->isChecked() == (other == mode), "Pencil tools are not mutually exclusive");
    }
    const auto normal = w.size();
    w.resize(805, 495);
    QApplication::processEvents();
    const auto *inspector = field<QWidget>(w, "pencilInspector");
    auto *settings = inspector->findChild<QScrollArea *>();
    const auto *marquee = field<QPushButton>(w, "pencilMarquee");
    const auto top = marquee->mapTo(sidebar, QPoint());
    check(settings && top.y() < 65 && sidebar->rect().contains(QRect(top, marquee->size())),
          "Tools should stay at the top of a compact Inspector");
    auto *scroll = settings->verticalScrollBar();
    scroll->setValue(scroll->maximum());
    check(marquee->mapTo(sidebar, QPoint()) == top, "Scrolling the settings moved the tool grid");
    w.resize(normal);
    QApplication::processEvents();
    QTest::keyClick(w.windowHandle(), Qt::Key_B);
    check(canvas.pencilTool() == PencilTool::Draw && tools[0].first->isChecked() && !w.isDirty(),
          "Returning from marquee to draw changed the project or left stale tool state");
    field<QPushButton>(w, "pencilMarker")->click();
    QTest::keyClick(w.windowHandle(), Qt::Key_B);
    check(canvas.pencilTool() == PencilTool::Draw && tools[0].first->isChecked() && !w.isDirty(),
          "B did not return from marker to drawing without editing the project");
}
void checkTextAndRemoteDrawing(ReviewWindow &w, VideoCanvas &canvas, const QString &project) {
    canvas.setFocus();
    QTest::keyClick(w.windowHandle(), Qt::Key_B);
    field<QPushButton>(w, "pencilText")->click();
    auto &font = *field<QDoubleSpinBox>(w, "pencilFontSize");
    font.setValue(22);
    auto &ghost = *field<QAbstractButton>(w, "pencilGhosting");
    if (ghost.isChecked()) ghost.click();
    seek(w, 8);
    const auto literal = QStringLiteral("手腕 ↑\n<hold> & back");
    auto edit = [&](QPoint point) {
        QTest::mouseClick(w.windowHandle(), Qt::LeftButton, {}, canvas.mapTo(&w, point));
        auto *input = canvas.findChild<InlineTextEditor *>("pencilTextEditor");
        check(!QApplication::activeModalWidget() && input && input->isVisible() && input->hasFocus() &&
              canvas.gestureActive(), "Text did not open directly on the canvas");
        return input;
    };
    const QPoint where(canvas.width() / 4, canvas.height() / 4);
    auto *editor = edit(where);
    QInputMethodEvent preedit(QStringLiteral("shou"), {});
    QApplication::sendEvent(editor, &preedit);
    check(editor->text().isEmpty(), "Uncommitted IME preedit became annotation text");
    QInputMethodEvent commit;
    commit.setCommitString(QStringLiteral("手腕 ↑"));
    QApplication::sendEvent(editor, &commit);
    QTest::keyClick(w.windowHandle(), Qt::Key_Return);
    QTest::keyClicks(editor, "<hold> & back");
    check(editor->text() == literal && w.currentFrame() == 8 && canvas.tool() == ViewportTool::Pencil,
          "IME text, Return, spaces or single-key shortcuts interrupted inline typing");
    QTest::keyClick(editor, Qt::Key_Return, Qt::ControlModifier);
    check(!canvas.gestureActive() && canvas.hasFocus(), "Commit failed to return keyboard focus");
    const auto plain = canvas.captureFrame(false);
    check(!plain.isNull() && canvas.captureFrame(true) != plain, "text was not drawn on the canvas");
    const auto small = plain.size().scaled(320, 240, Qt::KeepAspectRatio);
    auto meta = canvas.pencilMetadata(small, true);
    check(!meta["has_strokes"].toBool() && meta["has_text"].toBool() && meta["has_annotations"].toBool(),
          "text-only frame was reported as a stroke or missed");
    const auto savedText = meta["layers"].toArray()[0].toObject()["texts"].toArray()[0].toObject();
    check(savedText["text"] == literal && savedText["font_size"] == 22 && savedText["index"] == 0,
          "typed Unicode text or style was not returned literally");
    auto current = [&] { return w.scene().annotations.frames.value(8); };
    auto note = [&] { return std::get<PencilText>(current().first()); };
    const auto initial = note();
    const auto hit = canvas.referenceToImage(canvas.size()).map(initial.position + QPointF(84, 7)).toPoint();
    editor = edit(hit); // Blank part of the shorter first line of this multiline note.
    check(editor->text() == literal, "Multiline block hit created a new note");
    QTest::keySequence(editor, QKeySequence::SelectAll);
    QTest::keyClicks(editor, "ba v wez 1234");
    check(editor->text() == "ba v wez 1234" && w.currentFrame() == 8 && !canvas.zoomKeyDown(),
          "Viewport hotkeys leaked through the text editor");
    QInputMethodEvent tooLong;
    tooLong.setCommitString(QString(PencilSettings::maxTextLength, 'x'));
    QApplication::sendEvent(editor, &tooLong);
    check(editor->text() == "ba v wez 1234", "Excess input discarded a valid draft");
    QTest::keyClick(editor, Qt::Key_Escape);
    check(!canvas.editingText() && current().size() == 1 && note().text == literal, "Escape changed the note");
    editor = edit(hit);
    QTest::keySequence(editor, QKeySequence::SelectAll);
    QTest::keyClicks(editor, "changed");
    QTest::mouseClick(editor->viewport(), Qt::LeftButton, {}, QPoint(20, 20));
    check(!canvas.editingText() && current().size() == 1 && note().text == "changed" &&
          note().position == initial.position && note().color == initial.color && note().fontSize == initial.fontSize,
          "Click outside failed to replace the existing note in place");
    field<QAbstractButton>(w, "pencilUndo")->click();
    check(current().size() == 1 && note().text == literal, "Undo did not restore the previous text");
    editor = edit(hit);
    QTest::keySequence(editor, QKeySequence::SelectAll);
    QTest::keyClick(editor, Qt::Key_Backspace);
    QTest::keyClick(editor, Qt::Key_Enter, Qt::ControlModifier);
    check(note().text == literal, "Empty edits should preserve existing notes");
    editor = edit(QPoint(20, 20));
    QTest::keyClick(editor, Qt::Key_Space);
    QTest::keyClick(editor, Qt::Key_Enter, Qt::ControlModifier);
    check(current().size() == 1, "Blank text produced an annotation");
    editor = edit(hit);
    QTest::keySequence(editor, QKeySequence::SelectAll);
    QTest::keyClicks(editor, "frame 8");
    seek(w, 7);
    check(!canvas.editingText() && current().size() == 1 && note().text == "frame 8" &&
          !w.scene().annotations.frames.contains(7), "Frame change lost text or applied it to another frame");
    seek(w, 8);
    field<QAbstractButton>(w, "pencilUndo")->click();
    check(note().text == literal, "Undo did not restore the previous frame's note");
    const auto omitted = canvas.pencilMetadata(small, false);
    check(omitted["has_text"].toBool() && !omitted.contains("layers"), "omit leaked text or lost presence flags");

    const QPointF imgPt(small.width() / 2, small.height() / 2);
    QJsonObject args{{"frame", 9}, {"image_width", small.width()}, {"image_height", small.height()},
                     {"color", "#ff00ff"}};
    auto textArgs = args;
    textArgs.insert("text", literal);
    textArgs.insert("x", imgPt.x());
    textArgs.insert("y", imgPt.y());
    textArgs.insert("font_size", 17);
    QString error;
    check(w.addAnnotation("add_text_annotation", textArgs, error), qPrintable(error));
    args.insert("points", QJsonArray{imgPt.x(), imgPt.y(), -1, 1});
    check(!w.addAnnotation("add_stroke_annotation", args, error) &&
          w.scene().annotations.frames.value(9).size() == 1, "invalid coordinates partially added a stroke");
    args.insert("points", QJsonArray{imgPt.x(), imgPt.y()});
    args.insert("width", 20);
    check(w.addAnnotation("add_stroke_annotation", args, error) && w.currentFrame() == 8,
          "remote mark moved the playhead or failed");
    check(w.writeProject(project, error) && w.openProject(project, error), "mixed mark save/reopen failed");
    seek(w, 9);
    meta = canvas.pencilMetadata(small, true);
    const auto layer = meta["layers"].toArray()[0].toObject();
    const auto text = layer["texts"].toArray()[0].toObject();
    const auto line = layer["strokes"].toArray()[0].toObject();
    const auto transform = canvas.referenceToImage(small);
    const auto position = transform.map(QPointF(text["x"].toDouble(), text["y"].toDouble()));
    check(QLineF(position, imgPt).length() < 0.001 && text["text"] == literal &&
          std::abs(text["font_size"].toDouble() * transform.m22() - 17) < 0.001,
          "scaled PNG did not round-trip text geometry or content");
    check(line["color"] == "#ffff00ff" && std::abs(line["width"].toDouble() * transform.m11() - 20) < 0.001,
          "scaled PNG stroke style or paint order lost");
    check(difference(sample(canvas, QPoint(canvas.width() / 2, canvas.height() / 2)), Qt::magenta) <= 3,
          "remote coordinates landed on the wrong output pixels");
    field<QAbstractButton>(w, "pencilUndo")->click();
    check(w.scene().annotations.frames[9].size() == 1 &&
          std::holds_alternative<PencilText>(w.scene().annotations.frames[9].front()), "undo lost chronological paint order");
    ghost.click();
    field<QSpinBox>(w, "pencilBefore")->setValue(1);
    seek(w, 10);
    meta = canvas.pencilMetadata(small, true);
    check(meta["has_ghosts"].toBool() && !meta["has_text"].toBool() &&
          meta["layers"].toArray()[0].toObject()["texts"].toArray()[0].toObject()["text"] == literal &&
          canvas.captureFrame(true) != canvas.captureFrame(false), "neighbor text missing from ghost layer");
}

void checkEraseUndoAndTimeline(ReviewWindow &w, VideoCanvas &canvas, const QString &project) {
    w.activateWindow();
    QApplication::setActiveWindow(&w);
    canvas.setFocus();
    auto &timeline = *field<Timeline>(w, "timeline");
    auto &draw = *field<QPushButton>(w, "pencilDraw");
    auto &eraser = *field<QPushButton>(w, "pencilEraser");
    auto &undo = *field<QAbstractButton>(w, "viewportPencilUndo");
    check(eraser.isVisible(), "eraser is missing from the Pencil Inspector");
    constexpr int frame = 16;
    const QPoint marker(qRound(35. + frame * (timeline.width() - 51.) / w.lastFrame()), timeline.height() - 29);
    seek(w, frame + 1);
    const QColor emptyMarker = sample(timeline, marker);
    seek(w, frame);
    draw.click();
    const QPoint center(canvas.width() / 2, canvas.height() / 2);
    stroke(canvas, center - QPoint(65, 0), center + QPoint(65, 0));
    stroke(canvas, center - QPoint(0, 32), center + QPoint(0, 32));
    const auto marks = w.scene().annotations.frames.value(frame);
    check(marks.size() == 2, "fixture did not draw two intersecting strokes");
    seek(w, frame + 1);
    check(sample(timeline, marker) != emptyMarker, "annotated frame was missing its timeline mark");

    QTest::keyClick(w.windowHandle(), Qt::Key_E);
    check(canvas.tool() == ViewportTool::Pencil && draw.isChecked(), "E changed the annotation tool");
    eraser.click();
    stroke(canvas, center, center);
    check(w.scene().annotations.frames.value(frame).size() == 2 &&
          !w.scene().annotations.frames.contains(frame + 1), "eraser changed a neighboring ghost frame");
    QTest::mouseClick(&timeline, Qt::LeftButton, {}, marker);
    check(w.currentFrame() == frame, "clicking the annotation marker did not select its frame");
    seek(w, frame);
    stroke(canvas, center - QPoint(0, 32), center + QPoint(0, 32));
    check(w.scene().annotations.frames.value(frame).size() == 2, "dragging accidentally erased a stroke");
    stroke(canvas, center, center);
    const auto remaining = w.scene().annotations.frames.value(frame);
    check(remaining.size() == 1 && std::get<PencilStroke>(remaining.first()).points ==
              std::get<PencilStroke>(marks.first()).points, "eraser did not remove exactly the topmost whole stroke");
    undo.click();
    const auto restored = w.scene().annotations.frames.value(frame);
    check(restored.size() == 2 && std::get<PencilStroke>(restored.last()).points ==
              std::get<PencilStroke>(marks.last()).points, "toolbar undo did not restore the erased stroke in place");

    stroke(canvas, center, center);
    stroke(canvas, center, center);
    check(!w.scene().annotations.frames.contains(frame) && undo.isEnabled(),
          "the last erase left a mark or could not be undone");
    seek(w, frame + 1);
    check(sample(timeline, marker) == emptyMarker && !undo.isEnabled(),
          "erase left a timeline marker or leaked undo history to another frame");
    seek(w, frame);
    QTest::keyClick(w.windowHandle(), Qt::Key_A);
    undo.setFocus(Qt::OtherFocusReason);
    QTest::keySequence(&undo, QKeySequence(QKeySequence::Undo));
    check(w.scene().annotations.frames.value(frame).size() == 1,
          "Undo shortcut outside the canvas or Pencil tool did not restore a stroke");
    QTest::keySequence(&undo, QKeySequence(QKeySequence::Undo));
    check(w.scene().annotations.frames.value(frame).size() == 2, "repeated undo lost an erased stroke");
    seek(w, frame + 1);
    check(sample(timeline, marker) != emptyMarker, "Undo did not restore the timeline marker");

    const int textFrame = 8;
    seek(w, textFrame);
    QTest::keyClick(w.windowHandle(), Qt::Key_B);
    check(canvas.tool() == ViewportTool::Pencil && draw.isChecked(), "B did not return to drawing");
    eraser.click();
    const auto text = std::get<PencilText>(w.scene().annotations.frames.value(textFrame).first());
    const auto imagePoint = canvas.referenceToImage(canvas.size()).map(text.position + QPointF(14, 9));
    stroke(canvas, imagePoint.toPoint(), imagePoint.toPoint());
    check(!w.scene().annotations.frames.contains(textFrame), "eraser missed the text block");
    QString error;
    check(w.writeProject(project, error) && w.openProject(project, error), "edited annotations could not reopen");
    seek(w, frame + 1);
    check(!w.scene().annotations.frames.contains(textFrame) && sample(timeline, marker) != emptyMarker,
          "reopening lost the removed mark or the remaining timeline marker");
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
    checkPencilTools(w, cv);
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
    check(std::get<PencilStroke>(w.scene().annotations.frames.value(0).first()).width == 12, "width was lost");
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
    checkTextAndRemoteDrawing(w, cv, project);
    checkEraseUndoAndTimeline(w, cv, project);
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
