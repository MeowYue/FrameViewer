#include "DragSpinBox.h"
#include "Diagnostics.h"
#include "Icons.h"
#include "ReviewWindow.h"
#include "ProjectTabs.h"
#include "ProjectFrameBox.h"
#include "Timeline.h"

#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QScopedValueRollback>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStyleFactory>
#include <QStylePainter>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace fv {
namespace {
constexpr std::array speedPresets{.1, .25, .5, .75, 1., 1.25, 1.5, 2., 4., 8.};
QString speedLabel(double rate) {
    return QString::number(rate, 'g', QLocale::FloatingPointShortest) + "×";
}
void customSpeed(QWidget *parent, double rate, std::function<void(double)> apply) {
    auto *dialog = new QInputDialog(parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName("customPlaybackSpeedDialog");
    dialog->setWindowTitle("自定义播放倍速");
    dialog->setInputMode(QInputDialog::DoubleInput);
    dialog->setLabelText("播放倍速（0.1–8×）");
    dialog->setDoubleDecimals(6);
    dialog->setDoubleRange(PlaybackSpeed::minRate, PlaybackSpeed::maxRate);
    dialog->setDoubleStep(.05);
    dialog->setDoubleValue(rate);
    QObject::connect(dialog, &QInputDialog::doubleValueSelected, parent, std::move(apply));
    dialog->open();
}
class TransportBar final : public QWidget {
  public:
    TransportBar() {
        m_groups = new QBoxLayout(QBoxLayout::LeftToRight, this);
        m_groups->setContentsMargins(13, 8, 13, 8);
        m_groups->setSpacing(3);
        frameControls = new QHBoxLayout;
        frameControls->setSpacing(3);
        frameControls->setAlignment(Qt::AlignLeft);
        playbackControls = new QHBoxLayout;
        playbackControls->setSpacing(3);
        m_groups->addLayout(frameControls);
        m_groups->addLayout(playbackControls, 1);
    }
    QHBoxLayout *frameControls, *playbackControls;
    bool fitToWidth() {
        const auto margins = m_groups->contentsMargins();
        const int required = frameControls->minimumSize().width() + playbackControls->minimumSize().width()
                             + margins.left() + margins.right() + m_groups->spacing();
        const auto direction = width() < required ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight;
        if (direction == m_groups->direction()) return false;
        m_groups->setDirection(direction);
        return true;
    }
  protected:
    bool event(QEvent *event) override {
        if (m_groups && (event->type() == QEvent::Resize || event->type() == QEvent::LayoutRequest))
            fitToWidth();
        return QWidget::event(event);
    }
  private:
    QBoxLayout *m_groups{};
};
// Keep every tool reachable when the inspector takes up part of a small display.
class MonitorButton final : public QPushButton {
public:
    MonitorButton(const QIcon &icon, const QString &name) : QPushButton(icon, name) {
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    }
    QSize minimumSizeHint() const override { return {30, sizeHint().height()}; }
protected:
    void paintEvent(QPaintEvent *event) override {
        if (width() >= sizeHint().width()) {
            QPushButton::paintEvent(event);
            return;
        }
        QStyleOptionButton option;
        initStyleOption(&option);
        option.text.clear();
        QStylePainter painter(this);
        painter.drawControl(QStyle::CE_PushButton, option);
    }
};
// Stack the caption below the icon so every cell fits the same narrow column.
class InspectorToolButton final : public QPushButton {
  public:
    InspectorToolButton(Glyph glyph, const QString &name)
        : QPushButton(iconFor(glyph, theme::ink), name), m_selected(iconFor(glyph, theme::accent)) {
        setProperty("role", "inspectorTool");
        setCheckable(true);
        setAccessibleName(name);
        setFocusPolicy(Qt::TabFocus);
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    QSize sizeHint() const override {
        return {fontMetrics().horizontalAdvance(text()) + 6, fontMetrics().height() + symbolSize + 14};
    }
    QSize minimumSizeHint() const override { return sizeHint(); }
  protected:
    void paintEvent(QPaintEvent *) override {
        QStyleOptionButton option;
        initStyleOption(&option);
        option.text.clear();
        option.icon = {};
        QStylePainter painter(this);
        painter.drawControl(QStyle::CE_PushButton, option);
        (isChecked() ? m_selected : icon()).paint(&painter, 0, 6, width(), symbolSize);
        painter.setPen(isChecked() ? theme::accent : theme::ink);
        painter.drawText(rect().adjusted(0, symbolSize + 8, 0, -6), Qt::AlignCenter, text());
    }
  private:
    static constexpr int symbolSize = 20;
    static QIcon iconFor(Glyph glyph, QColor color) { return fv::icon(glyph, color, symbolSize); }
    QIcon m_selected;
};
QPushButton *button(const QString &name, Glyph glyph, const QString &tip = {}, const QString &role = {}) {
    const auto symbol = icon(glyph, role == "primary" || role == "play" ? theme::white : theme::ink);
    auto *b = role == "mode" ? new MonitorButton(symbol, name) : new QPushButton(symbol, name);
    b->setProperty("role", role);
    b->setToolTip(tip.isEmpty() ? name : tip);
    b->setAccessibleName(tip.isEmpty() ? name : tip);
    b->setFocusPolicy(Qt::TabFocus);
    b->setCursor(Qt::PointingHandCursor);
    b->setIconSize(QSize(17, 17));
    if (name.isEmpty())
        b->setFixedSize(30, 29);
    return b;
}
QLabel *label(const QString &s, const char *role = "") {
    auto *l = new QLabel(s);
    l->setTextFormat(Qt::PlainText);
    l->setProperty("role", role);
    return l;
}
QHBoxLayout *hbox(QWidget *w, int side, int vert, int spacing = 8) {
    auto *l = new QHBoxLayout(w);
    l->setContentsMargins(side, vert, side, vert);
    l->setSpacing(spacing);
    return l;
}
QSpinBox *spin(const char *id, int min = 0, int max = 100000000) {
    auto *s = new DragSpinBox<QSpinBox>;
    s->setObjectName(id);
    s->setRange(min, max);
    s->setKeyboardTracking(false);
    s->setMinimumWidth(66);
    s->setMaximumWidth(140);
    s->setAlignment(Qt::AlignRight);
    return s;
}
void line(QVBoxLayout *l) {
    auto *w = new QFrame;
    w->setObjectName("rule");
    w->setFixedHeight(1);
    l->addWidget(w);
}
} // namespace

void ReviewWindow::prepareCaptureLayout() {
    if (!m_tabs || m_tabs->activeProject() == this)
        return;
    // Hidden pages do not receive resize events. Lay out the canvas at the visible
    // page's size, including the transport which can change height at its new width.
    resize(m_tabs->activeProject()->size());
    ensurePolished();
    QList<QLayout *> layouts;
    for (auto *w = m_canvas->parentWidget(); w && w != parentWidget(); w = w->parentWidget())
        if (w->layout()) layouts.prepend(w->layout());
    auto activate = [&] {
        for (auto it = layouts.crbegin(); it != layouts.crend(); ++it)
            (*it)->invalidate();
        for (auto *layout : layouts)
            layout->activate();
    };
    activate();
    auto *transport = static_cast<TransportBar *>(m_frameUnit->parentWidget());
    if (transport->fitToWidth()) {
        transport->layout()->activate();
        transport->updateGeometry();
        activate();
    }
}

void ReviewWindow::syncTimeDisplay() {
    const bool time = QSettings().value("showProjectTime", false).toBool();
    m_frameUnit->setChecked(time);
    m_frameUnit->setText(time ? "工程时间" : "工程帧");
    m_frameUnit->setToolTip(time ? "切换到工程帧号" : "切换到工程时间");
    static_cast<ProjectFrameBox *>(m_frame)->setDisplay(time, m_scene.fps);
    m_frame->setAccessibleName(time ? "当前工程时间" : "当前工程帧号");
    m_frame->setToolTip(time ? "时:分:秒.毫秒 · 工程帧 0 为零，输入时间跳转到最近一帧"
                             : "当前工程帧号 · 输入可跳转，左右方向键按工程帧率步进");
    m_range->setText("/  " + (time ? ProjectFrameBox::timeText(m_last, m_scene.fps) : QString::number(m_last)));
    if (!m_focusFirst) return; // The transport is built before the footer.
    for (auto *field : {m_focusFirst, m_focusLast}) {
        const QSignalBlocker block(field);
        field->setEnabled(m_first < m_last);
        field->setRange(m_first, m_last);
        static_cast<ProjectFrameBox *>(field)->setDisplay(time, m_scene.fps);
        if (!time) {
            const auto digits = std::max(QString::number(m_first).size(), QString::number(m_last).size());
            field->setFixedWidth(qMax(66, field->fontMetrics().horizontalAdvance(QString(digits, '8')) + 18));
        }
    }
    syncFocusControls();
}

void ReviewWindow::syncFocusControls() {
    const auto view = m_timeline->focusRange();
    const bool active = view.first != m_first || view.last != m_last;
    for (auto *field : {m_focusFirst, m_focusLast}) {
        const QSignalBlocker block(field);
        const int value = field == m_focusFirst ? view.first : view.last;
        if (value != field->value()) field->setValue(value);
    }
    m_resetFocus->setEnabled(active);
    m_scope->setText(m_scene.overlapOnly ? "公共区间" : active ? "Focus" : "全段");
    m_scope->setToolTip(active ? "在 Focus 内播放 · 可进一步限制为可见素材的公共区间"
                               : "在工程全段和可见素材的公共区间之间切换");
    const auto [first, last] = playbackRange();
    m_timeline->setPlaybackRange(m_scene.overlapOnly, first, last);
}

void ReviewWindow::seekInFocus(int frame) {
    const auto view = m_timeline->focusRange();
    seek(std::clamp(frame, view.first, view.last));
}

void ReviewWindow::syncPlaybackSpeedControls() {
    const QSignalBlocker blocker(m_speed);
    const double rate = m_scene.playbackSpeed.global;
    const int customValueIndex = int(speedPresets.size());
    if (m_speed->count() > customValueIndex + 1 && m_speed->itemData(customValueIndex).toDouble() != rate)
        m_speed->removeItem(customValueIndex);
    int index = m_speed->findData(rate);
    if (index < 0) {
        m_speed->insertItem(customValueIndex, speedLabel(rate), rate);
        index = customValueIndex;
    }
    m_speed->setCurrentIndex(index);
    m_speed->setToolTip(QString("全局播放倍速 %1 · 与时间轴的局部倍速相乘").arg(speedLabel(rate)));
    m_timeline->setSpeedRanges(m_scene.playbackSpeed.ranges);
}
void ReviewWindow::showRangeSpeedMenu(int first, int last, QPoint globalPos) {
    auto *menu = new QMenu(this);
    menu->setObjectName("timelineSpeedMenu");
    connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);
    menu->addSection(first == last ? QString("工程帧 %1").arg(first)
                                   : QString("工程帧 %1 – %2").arg(first).arg(last));
    auto *focus = menu->addAction("设为 Focus 范围", this, [this, first, last] {
        m_timeline->clearSpeedSelection();
        m_timeline->setFocusRange(first, last);
    });
    focus->setObjectName("focusSelection");
    if (m_resetFocus->isEnabled())
        menu->addAction("恢复完整时间线", m_resetFocus, &QPushButton::click);
    menu->addSeparator();
    auto firstIntersection = [first](auto &ranges) {
        return std::lower_bound(ranges.begin(), ranges.end(), first,
                                [](const SpeedRange &range, int frame) { return range.last < frame; });
    };
    const auto &ranges = m_scene.playbackSpeed.ranges;
    const auto it = firstIntersection(ranges);
    const bool intersects = it != ranges.end() && it->first <= last;
    const bool editing = intersects && it->first == first && it->last == last;
    if ((intersects && !editing) || (!editing && ranges.size() >= PlaybackSpeed::maxRanges)) {
        menu->addAction(intersects ? "选区与已有倍速段重叠" : "局部倍速段已达上限")->setEnabled(false);
        menu->popup(globalPos);
        return;
    }
    const double currentRate = editing ? it->rate : 1.;
    auto apply = [this, first, last, firstIntersection](double rate) {
        auto speed = m_scene.playbackSpeed;
        auto pos = firstIntersection(speed.ranges);
        if (pos != speed.ranges.end() && pos->first <= last) {
            if (pos->first != first || pos->last != last)
                return;
            if (rate == 1.)
                speed.ranges.erase(pos);
            else
                pos->rate = rate;
        } else if (rate != 1.) {
            speed.ranges.insert(pos, SpeedRange{first, last, rate});
        }
        setPlaybackSpeed(speed);
        m_timeline->clearSpeedSelection();
    };
    auto *presets = menu->addMenu("倍速");
    presets->setObjectName("rangeSpeedPresets");
    for (double rate : speedPresets) {
        auto *action = presets->addAction(speedLabel(rate));
        action->setObjectName("setRangeSpeed");
        action->setData(rate);
        action->setCheckable(true);
        action->setChecked(rate == currentRate);
        connect(action, &QAction::triggered, this, [apply, rate] { apply(rate); });
    }
    presets->addSeparator();
    auto *custom = presets->addAction("自定义…");
    connect(custom, &QAction::triggered, this, [this, currentRate, apply] { customSpeed(this, currentRate, apply); });
    if (editing) {
        auto *remove = menu->addAction("移除这段倍速");
        remove->setObjectName("removeRangeSpeed");
        connect(remove, &QAction::triggered, this, [apply] { apply(1.); });
    }
    menu->popup(globalPos);
}

void ReviewWindow::buildUi() {
    setAcceptDrops(true);
    setWindowIcon(brandIcon());
    auto *root = new QWidget;
    setCentralWidget(root);
    root->setObjectName("root");
    auto *outer = new QVBoxLayout(root);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    auto *header = new QWidget;
    header->setObjectName("header");
    auto *head = hbox(header, 18, 9, 10);
    auto *mark = new QLabel;
    mark->setPixmap(icon(Glyph::Brand, theme::accent, 27).pixmap(27, 27));
    head->addWidget(mark);
    head->addWidget(label("FrameViewer", "brand"));
    head->addSpacing(7);
    head->addWidget(label("/", "subtle"));
    head->addSpacing(3);
    m_project = label("未命名工程", "muted");
    head->addWidget(m_project, 1);
    auto *add = button("导入素材", Glyph::Plus, "添加视频或图片到当前工程", "primary");
    head->addWidget(add);
    connect(add, &QPushButton::clicked, this, &ReviewWindow::openDialog);
    auto *save = button("保存工程", Glyph::Save);
    head->addWidget(save);
    connect(save, &QPushButton::clicked, this, [this] { saveDialog(); });
    auto *more = button("", Glyph::More, "工程菜单");
    head->addWidget(more);
    connect(more, &QPushButton::clicked, this,
            [this, more] { m_fileMenu->popup(more->mapToGlobal(QPoint(0, more->height()))); });
    outer->addWidget(header);
    line(outer);

    auto *body = new QWidget;
    auto *bodyRow = hbox(body, 0, 0, 0);
    outer->addWidget(body, 1);
    auto *desk = new QWidget;
    desk->setMinimumWidth(450);
    auto *work = new QVBoxLayout(desk);
    work->setContentsMargins(0, 0, 0, 0);
    work->setSpacing(0);
    bodyRow->addWidget(desk, 1);
    auto *monitor = new QWidget;
    auto *mh = hbox(monitor, 14, 8, 3);
    auto *tools = new QButtonGroup(this);
    m_scrubTool = button("逐帧", Glyph::Scrub, "逐帧工具 (A) · 在画面上左右拖动，每 8 像素步进一帧", "mode");
    m_transformTool = button("变换", Glyph::Select, "变换工具 (V) · 点选素材或当前帧的标注，Shift 加选标注\nW 移动，E 旋转 · 素材还可用 R 缩放，D 调整枢轴", "mode");
    m_pencilTool = button("画笔", Glyph::Pencil, "画笔工具 (B) · 在检查器中选择画线、马克笔、文字、橡皮擦或框选", "mode");
    m_scrubTool->setObjectName("scrubTool");
    m_transformTool->setObjectName("transformTool");
    m_pencilTool->setObjectName("pencilTool");
    for (auto *b : {m_scrubTool, m_transformTool, m_pencilTool}) {
        b->setCheckable(true);
        tools->addButton(b);
        mh->addWidget(b);
    }
    m_scrubTool->setChecked(true);
    connect(m_scrubTool, &QPushButton::clicked, this, [this] { setTool(ViewportTool::Scrub); });
    connect(m_transformTool, &QPushButton::clicked, this, [this] { setTool(ViewportTool::Transform); });
    connect(m_pencilTool, &QPushButton::clicked, this, &ReviewWindow::selectPencil);
    m_viewportPencilUndo = button("", Glyph::Undo, "撤销本帧标注操作 · " +
                                      QKeySequence(QKeySequence::Undo).toString(QKeySequence::NativeText));
    m_viewportPencilUndo->setObjectName("viewportPencilUndo");
    connect(m_viewportPencilUndo, &QPushButton::clicked, this, &ReviewWindow::undoAnnotation);
    mh->addWidget(m_viewportPencilUndo);
    mh->addStretch();
    auto *zoom = new QComboBox;
    zoom->setObjectName("zoom");
    zoom->setToolTip("监看倍率 · F 适屏所选素材，按住 Z 拖动缩放，双击视口恢复适应");
    zoom->addItem("适应", 0.);
    zoom->addItem("50%", .5);
    zoom->addItem("100%", 1.);
    zoom->addItem("200%", 2.);
    mh->addWidget(zoom);
    mh->addSpacing(6);
    auto *group = new QButtonGroup(this);
    const QStringList modes = {"单画面", "并排", "擦除", "叠化"};
    const Glyph symbols[] = {Glyph::Single, Glyph::Tiles, Glyph::Wipe, Glyph::Overlay};
    for (int i = 0; i < 4; i++) {
        auto *b = button(modes[i], symbols[i], modes[i] + QString(" (%1)").arg(i + 1), "mode");
        b->setCheckable(true);
        m_modes[i] = b;
        group->addButton(b, i);
        mh->addWidget(b);
        connect(b, &QPushButton::clicked, this, [this, i] { setMode(CompareMode(i)); });
    }
    mh->addSpacing(6);
    auto *full = button("", Glyph::Expand, "全屏 / 退出全屏 (F11)");
    mh->addWidget(full);
    connect(full, &QPushButton::clicked, this, [this] { window()->isFullScreen() ? window()->showNormal() : window()->showFullScreen(); });
    auto *inspectorToggle = button("", Glyph::Sidebar, "收起或展开素材检查器");
    inspectorToggle->setObjectName("toggleInspector");
    inspectorToggle->setCheckable(true);
    mh->addWidget(inspectorToggle);
    work->addWidget(monitor);
    line(work);
    m_stack = new QStackedWidget;
    m_stack->setAcceptDrops(true);
    work->addWidget(m_stack, 1);
    auto *empty = new QWidget;
    empty->setObjectName("empty");
    auto *ev = new QVBoxLayout(empty);
    ev->setAlignment(Qt::AlignCenter);
    ev->setSpacing(12);
    auto *big = new QLabel;
    big->setAlignment(Qt::AlignCenter);
    big->setPixmap(icon(Glyph::Film, theme::accent, 48).pixmap(48, 48));
    ev->addWidget(big);
    ev->addWidget(label("将视频或图片拖到这里", "emptyTitle"), 0, Qt::AlignHCenter);
    ev->addWidget(label("多选文件即可在同一条时间线上对比", "muted"), 0, Qt::AlignHCenter);
    auto *open = button("选择素材", Glyph::Open);
    ev->addWidget(open, 0, Qt::AlignHCenter);
    connect(open, &QPushButton::clicked, this, &ReviewWindow::openDialog);
    m_stack->addWidget(empty);
    m_canvas = new VideoCanvas;
    m_canvas->setObjectName("videoCanvas");
    m_stack->addWidget(m_canvas);
    connect(zoom, &QComboBox::currentIndexChanged, this,
            [this, zoom](int i) {
                if (i >= 0 && zoom->itemData(i).toDouble() >= 0)
                    m_canvas->setZoom(zoom->itemData(i).toDouble());
            });
    connect(m_canvas, &VideoCanvas::zoomChanged, zoom,
            [zoom](double v) {
                const QSignalBlocker block(zoom);
                int i = zoom->findData(v);
                if (v < 0 && i < 0) {
                    zoom->addItem("自定义", v);
                    i = zoom->count() - 1;
                } else if (v >= 0) {
                    int custom = zoom->findData(-1.);
                    if (custom >= 0) zoom->removeItem(custom);
                }
                zoom->setCurrentIndex(i);
            });
    connect(m_canvas, &VideoCanvas::scrubStarted, this, [this] {
        m_scrubStartFrame = m_scene.frame;
        // Let a queued move replace the playback target before presenting again.
        if (updatePlayback(0))
            schedule();
    });
    connect(m_canvas, &VideoCanvas::scrubOffsetChanged, this, [this](int offset) {
        const auto view = m_timeline->focusRange();
        int next = int(qBound(qint64(view.first), qint64(m_scrubStartFrame) + offset, qint64(view.last)));
        if (next != m_scene.frame)
            seek(next);
    });
    connect(m_canvas, &VideoCanvas::sourcePicked, this, [this](int index) {
        setPlayback(0);
        select(index);
    });
    connect(m_canvas, &VideoCanvas::sourceTransformChanged, this, &ReviewWindow::applyTransform);
    connect(m_canvas, &VideoCanvas::mixChanged, this, [this](double v) {
        m_scene.mix = v;
        bool prior = m_mix->blockSignals(true);
        m_mix->setValue(qRound(v * 100));
        m_mix->blockSignals(prior);
        m_mixText->setText(QString::number(qRound(v * 100)) + "%");
        markDirty();
    });

    m_pairPanel = new QWidget;
    auto *pairs = hbox(m_pairPanel, 13, 3, 8);
    pairs->addStretch();
    pairs->addWidget(label("对比素材", "muted"));
    m_reference = new QComboBox;
    m_reference->setMinimumContentsLength(11);
    m_reference->setMaximumWidth(190);
    pairs->addWidget(m_reference);
    pairs->addSpacing(6);
    m_mix = new QSlider(Qt::Horizontal);
    m_mix->setRange(0, 100);
    m_mix->setFixedWidth(86);
    pairs->addWidget(m_mix);
    m_mixText = label("50%", "mono");
    m_mixText->setMinimumWidth(34);
    pairs->addWidget(m_mixText);
    connect(m_reference, &QComboBox::currentIndexChanged, this, [this](int i) {
        if (m_updating || i < 0)
            return;
        m_scene.reference = m_reference->itemData(i).toInt();
        markDirty();
        updateRange();
        if (m_editReference)
            updateEditor();
        invalidate();
    });
    connect(m_mix, &QSlider::valueChanged, this, [this](int v) {
        if (m_updating)
            return;
        m_scene.mix = v / 100.;
        m_canvas->setMix(m_scene.mix);
        m_mixText->setText(QString::number(v) + "%");
        markDirty();
    });
    work->addWidget(m_pairPanel);
    line(work);

    auto *transport = new TransportBar;
    transport->setObjectName("transport");
    auto *tr = transport->frameControls;
    m_frameUnit = new QPushButton;
    m_frameUnit->setObjectName("projectTimeUnit");
    m_frameUnit->setProperty("role", "scope");
    m_frameUnit->setCursor(Qt::PointingHandCursor);
    m_frameUnit->setCheckable(true);
    m_frameUnit->setAccessibleName("切换工程帧与工程时间");
    tr->addWidget(m_frameUnit);
    m_frame = new DragSpinBox<ProjectFrameBox>;
    m_frame->setObjectName("projectFrame");
    m_frame->setRange(-100000000, 100000000);
    m_frame->setKeyboardTracking(false);
    m_frame->setAlignment(Qt::AlignRight);
    m_frame->setButtonSymbols(QAbstractSpinBox::NoButtons);
    m_frame->setProperty("role", "counter");
    m_frame->setFixedWidth(66);
    tr->addWidget(m_frame);
    connect(m_frame, &QSpinBox::valueChanged, this, [this](int f) {
        if (!m_updating)
            seek(f);
    });
    m_range = label("/  0", "mono");
    m_range->setObjectName("projectRange");
    tr->addWidget(m_range);
    syncTimeDisplay();
    connect(m_frameUnit, &QPushButton::clicked, this, [this](bool time) {
        QSettings().setValue("showProjectTime", time);
        syncTimeDisplay();
        if (m_tabs)
            for (auto *page : m_tabs->projects())
                if (page != this) page->syncTimeDisplay();
    });
    m_speed = new QComboBox;
    m_speed->setObjectName("globalPlaybackSpeed");
    m_speed->setAccessibleName("全局播放倍速");
    m_speed->setToolTip("全局播放倍速 · 与时间轴的局部倍速相乘");
    m_speed->setMinimumWidth(76);
    m_speed->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_speed->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_speed->view()->setMinimumWidth(98);
    for (double rate : speedPresets)
        m_speed->addItem(speedLabel(rate), rate);
    m_speed->addItem("自定义…");
    m_speed->setCurrentIndex(m_speed->findData(1.));
    tr->addWidget(m_speed);
    auto setGlobal = [this](double rate) {
        auto speed = m_scene.playbackSpeed;
        speed.global = rate;
        setPlaybackSpeed(speed);
    };
    connect(m_speed, &QComboBox::currentIndexChanged, this, [this, setGlobal](int i) {
        if (!m_updating && m_speed->itemData(i).isValid())
            setGlobal(m_speed->itemData(i).toDouble());
    });
    connect(m_speed, &QComboBox::activated, this, [this, setGlobal](int i) {
        if (!m_speed->itemData(i).isValid()) {
            syncPlaybackSpeedControls();
            customSpeed(this, m_scene.playbackSpeed.global, setGlobal);
        }
    });
    tr->addSpacing(3);
    m_scope = new QPushButton("全段");
    m_scope->setObjectName("overlapScope");
    m_scope->setProperty("role", "scope");
    m_scope->setCheckable(true);
    m_scope->setToolTip("切换播放范围：工程全段 / 当前画面的公共区间");
    tr->addWidget(m_scope);
    connect(m_scope, &QPushButton::clicked, this, &ReviewWindow::setOverlap);
    tr = transport->playbackControls;
    tr->addStretch();
    m_reverse = button("", Glyph::Reverse, "倒放 (J)");
    tr->addWidget(m_reverse);
    connect(m_reverse, &QPushButton::clicked, this, [this] { setPlayback(m_direction < 0 ? 0 : -1); });
    auto *prev = button("", Glyph::Back, "上一帧 (←)");
    tr->addWidget(prev);
    connect(prev, &QPushButton::clicked, this, [this] { seekInFocus(m_scene.frame - 1); });
    m_play = button("", Glyph::Play, "播放 / 暂停 (空格)", "play");
    m_play->setFixedSize(36, 29);
    tr->addWidget(m_play);
    connect(m_play, &QPushButton::clicked, this, [this] { setPlayback(m_direction ? 0 : 1); });
    auto *next = button("", Glyph::Forward, "下一帧 (→)");
    tr->addWidget(next);
    connect(next, &QPushButton::clicked, this, [this] { seekInFocus(m_scene.frame + 1); });
    m_loop = button("", Glyph::Loop, "循环播放");
    m_loop->setCheckable(true);
    tr->addWidget(m_loop);
    connect(m_loop, &QPushButton::clicked, this, [this](bool v) {
        m_scene.loop = v;
        markDirty();
    });
    tr->addStretch();
    m_sound = button("", Glyph::Sound, "播放主素材音频");
    m_sound->setCheckable(true);
    tr->addWidget(m_sound);
    connect(m_sound, &QPushButton::clicked, this, [this](bool v) {
        m_scene.sound = v;
        markDirty();
        updateEditor();
        syncAudio(true);
    });
    m_fps = new QComboBox;
    m_fps->setObjectName("fps");
    m_fps->setToolTip("工程帧率");
    m_fps->setMinimumWidth(91);
    for (double rate : {24000. / 1001, 24., 25., 30000. / 1001, 30., 48., 50., 60000. / 1001, 60., 120.})
        m_fps->addItem(QString::number(rate, 'g', 9) + " fps", rate);
    m_fps->addItem("自定义帧率…");
    tr->addWidget(m_fps);
    connect(m_fps, &QComboBox::currentIndexChanged, this, [this](int i) {
        if (!m_updating && m_fps->itemData(i).isValid())
            setRate(m_fps->itemData(i).toDouble());
    });
    connect(m_fps, &QComboBox::activated, this, [this](int i) {
        if (!m_fps->itemData(i).isValid()) {
            const QSignalBlocker blocker(m_fps);
            m_fps->setCurrentIndex(m_fps->findData(m_scene.fps));
            customRateDialog();
        } else {
            m_followRate = false;
        }
    });
    work->addWidget(transport);
    m_timeline = new Timeline;
    work->addWidget(m_timeline);
    connect(m_timeline, &Timeline::scrubbed, this, &ReviewWindow::seekInFocus);
    connect(m_timeline, &Timeline::laneSelected, this, &ReviewWindow::select);
    connect(m_timeline, &Timeline::speedMenuRequested, this, &ReviewWindow::showRangeSpeedMenu);

    auto *sidebar = new QWidget;
    sidebar->setObjectName("sidebar");
    sidebar->setFixedWidth(281);
    bodyRow->addWidget(sidebar);
    auto showInspector = [sidebar, inspectorToggle](bool show) {
        sidebar->setVisible(show);
        const QString text = show ? "收起素材检查器" : "展开素材检查器";
        inspectorToggle->setToolTip(text);
        inspectorToggle->setAccessibleName(text);
    };
    inspectorToggle->setChecked(QSettings().value("inspectorVisible", true).toBool());
    showInspector(inspectorToggle->isChecked());
    connect(inspectorToggle, &QPushButton::toggled, this, [this, showInspector](bool show) {
        showInspector(show);
        if (m_canvas->isVisible())
            m_canvas->setFocus(Qt::OtherFocusReason);
        QSettings().setValue("inspectorVisible", show);
    });
    auto *side = new QVBoxLayout(sidebar);
    side->setContentsMargins(1, 0, 0, 0);
    side->setSpacing(0);
    auto *sourceHeader = new QWidget;
    auto *sh = hbox(sourceHeader, 12, 8, 7);
    sh->addWidget(label("素材", "heading"));
    m_trackCount = label("0", "mono");
    sh->addWidget(m_trackCount);
    sh->addStretch();
    m_isolate = button("独显", Glyph::Single, "只看选中素材，再点一次恢复原对比布局");
    m_isolate->setObjectName("isolateSource");
    m_isolate->setCheckable(true);
    sh->addWidget(m_isolate);
    connect(m_isolate, &QPushButton::clicked, this, [this](bool on) { setIsolation(on ? editorIndex() : -1); });
    m_fitSource = button("", Glyph::Fit, "将选中素材完整适配画布 (F)");
    m_fitSource->setObjectName("fitSource");
    sh->addWidget(m_fitSource);
    connect(m_fitSource, &QPushButton::clicked, this, &ReviewWindow::fitSelection);
    auto *smallAdd = button("", Glyph::Plus, "添加素材");
    sh->addWidget(smallAdd);
    connect(smallAdd, &QPushButton::clicked, this, &ReviewWindow::openDialog);
    m_remove = button("", Glyph::Remove, "移除选中的素材");
    sh->addWidget(m_remove);
    connect(m_remove, &QPushButton::clicked, this, &ReviewWindow::removeSelected);
    auto *sources = new QVBoxLayout;
    sources->setSpacing(0);
    sources->addWidget(sourceHeader);
    m_list = new QListWidget;
    m_list->setObjectName("sources");
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list->setMinimumHeight(45);
    sources->addWidget(m_list);
    side->addLayout(sources);
    connect(m_list, &QListWidget::itemClicked, m_canvas, &VideoCanvas::clearAnnotationSelection);
    connect(m_list, &QListWidget::currentRowChanged, this, [this](int idx) {
        if (!m_updating)
            select(idx);
    });
    line(side);
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_inspector = new QWidget;
    auto *edit = new QVBoxLayout(m_inspector);
    edit->setContentsMargins(14, 14, 14, 14);
    edit->setSpacing(9);
    edit->addWidget(label("素材设置", "heading"));
    m_spec = label("", "muted");
    m_spec->setWordWrap(true);
    edit->addWidget(m_spec);
    m_srcFrame = label("", "mono");
    edit->addWidget(m_srcFrame);
    m_errorPanel = new QWidget;
    auto *err = new QVBoxLayout(m_errorPanel);
    err->setContentsMargins(0, 0, 0, 0);
    m_error = label("", "error");
    m_error->setWordWrap(true);
    err->addWidget(m_error);
    auto *locate = button("重新定位文件", Glyph::Link);
    err->addWidget(locate);
    connect(locate, &QPushButton::clicked, this, &ReviewWindow::relink);
    edit->addWidget(m_errorPanel);
    m_sizing = new QWidget;
    auto *fields = new QVBoxLayout(m_sizing);
    fields->setContentsMargins(0, 0, 0, 0);
    fields->setSpacing(10);
    line(fields);
    m_timingEdit = new QWidget;
    auto *timing = new QVBoxLayout(m_timingEdit);
    timing->setContentsMargins(0, 0, 0, 0);
    fields->addWidget(m_timingEdit);
    auto *trim = new QGridLayout;
    trim->setVerticalSpacing(5);
    trim->addWidget(label("入点 · 素材帧", "muted"), 0, 0);
    trim->addWidget(label("出点 · 素材帧", "muted"), 0, 1);
    m_in = spin("clipIn");
    m_in->setToolTip("I · 将当前素材帧设为入点");
    m_out = spin("clipOut");
    m_out->setToolTip("O · 将当前素材帧设为出点");
    trim->addWidget(m_in, 1, 0);
    trim->addWidget(m_out, 1, 1);
    timing->addLayout(trim);
    auto *off = new QHBoxLayout;
    m_offsetMode = new QComboBox;
    m_offsetMode->setObjectName("offsetMode");
    m_offsetMode->addItems({"距起点 Offset", "起始工程帧"});
    m_offsetMode->setAccessibleName("素材起播位置的坐标方式");
    m_offsetMode->setToolTip("按距时间线起点的帧数，或按绝对工程帧设置素材的起播位置");
    off->addWidget(m_offsetMode);
    off->addStretch();
    m_offset = spin("clipOffset", -100000000, 100000000);
    off->addWidget(m_offset);
    timing->addLayout(off);
    connect(m_offsetMode, &QComboBox::currentIndexChanged, this, [this] { updateEditor(); });
    connect(m_offset, &QSpinBox::valueChanged, this, [this](int value) {
        if (m_updating)
            return;
        const bool relative = m_offsetMode->currentIndex() == 0;
        setClipStart(relative ? m_first + value : value, relative);
    });
    auto *anchor = new QHBoxLayout;
    anchor->addWidget(label("源帧", "muted"));
    m_anchor = spin("anchorFrame");
    m_anchor->setToolTip("要对齐的素材帧号");
    anchor->addWidget(m_anchor);
    auto *align = button("对齐到播放头", Glyph::Link, "将左侧素材帧移动到当前工程帧");
    align->setObjectName("alignFrame");
    anchor->addWidget(align, 1);
    timing->addLayout(anchor);
    connect(align, &QPushButton::clicked, this, &ReviewWindow::applyAnchor);
    for (auto [w, i] : {std::pair{m_in, 0}, std::pair{m_out, 1}})
        connect(w, &QSpinBox::valueChanged, this, [this, i] {
            if (!m_updating)
                editClip(i);
        });
    line(fields);
    auto *transformHeader = new QHBoxLayout;
    transformHeader->addWidget(label("画面变换", "heading"), 1);
    m_resetTransform = new QPushButton("重置变换");
    m_resetTransform->setObjectName("resetTransform");
    m_resetTransform->setToolTip("恢复所选素材的默认位置、角度和大小");
    transformHeader->addWidget(m_resetTransform);
    fields->addLayout(transformHeader);
    connect(m_resetTransform, &QPushButton::clicked, this, [this] { applyTransform(editorIndex(), {}); });
    m_manipulators = new QWidget;
    auto *handles = hbox(m_manipulators, 0, 0, 3);
    const QStringList names = {"移动 W", "旋转 E", "缩放 R", "枢轴 D"};
    for (int i = 0; i < 4; ++i) {
        auto *handle = m_transformHandles[i] = new QPushButton(names[i]);
        handle->setProperty("role", "scope");
        handle->setCheckable(true);
        handle->setToolTip(i == 3 ? "移动或旋转枢轴；再按 D 确定" : names[i]);
        handles->addWidget(handle);
        connect(handle, &QPushButton::clicked, this, [this, i] {
            if (i == 3) m_canvas->togglePivotEdit();
            else m_canvas->setTransformMode(TransformMode(i));
            syncTransformTools();
        });
    }
    fields->addWidget(m_manipulators);
    auto *transformGrid = new QGridLayout;
    transformGrid->setSpacing(5);
    auto transformField = [this, transformGrid](int row, int col, const char *id, const QString &name,
                                                const QString &unit, double low, double high, double step,
                                                const QString &tip, auto editValue) {
        auto *field = new DragSpinBox<QDoubleSpinBox>;
        field->setObjectName(id);
        field->setAccessibleName(name);
        field->setToolTip(tip);
        field->setRange(low, high);
        field->setSingleStep(step);
        field->setSuffix(unit);
        field->setKeyboardTracking(false);
        field->setAlignment(Qt::AlignRight);
        field->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        auto *title = label(name, "muted");
        title->setBuddy(field);
        transformGrid->addWidget(title, row * 2, col);
        transformGrid->addWidget(field, row * 2 + 1, col);
        connect(field, &QDoubleSpinBox::valueChanged, this, [this, editValue](double value) {
            const int index = editorIndex();
            if (m_updating || !source(index))
                return;
            setPlayback(0);
            auto t = m_scene.clips[index].transform;
            editValue(t, value);
            applyTransform(index, t);
        });
        return field;
    };
    m_transformX = transformField(0, 0, "transformX", "位置 X", "%", -1.e6, 1.e6, .1,
                                  "相对于默认位置，占视口宽度的百分比，向右为正",
                                  [](ClipTransform &t, double v) { t.translation.setX(v / 100.); });
    m_transformY = transformField(0, 1, "transformY", "位置 Y", "%", -1.e6, 1.e6, .1,
                                  "相对于默认位置，占视口高度的百分比，向下为正",
                                  [](ClipTransform &t, double v) { t.translation.setY(v / 100.); });
    m_rotation = transformField(1, 0, "transformRotation", "旋转", "°", -360., 360., 1.,
                                "绕所设枢轴旋转，顺时针为正",
                                [](ClipTransform &t, double v) { t.rotation = std::fmod(v, 360.); });
    m_scale = transformField(1, 1, "transformScale", "缩放", "%", 100. * ClipTransform::minScale,
                             100. * ClipTransform::maxScale, 1., "相对于原有画面大小等比缩放",
                             [](ClipTransform &t, double v) { t.scale = v / 100.; });
    transformGrid->setColumnStretch(0, 1);
    transformGrid->setColumnStretch(1, 1);
    fields->addLayout(transformGrid);
    line(fields);
    auto *crop = new QPushButton("▸  画面裁剪（像素）");
    crop->setProperty("role", "disclosure");
    crop->setCheckable(true);
    fields->addWidget(crop);
    auto *cropBody = new QWidget;
    auto *cg = new QGridLayout(cropBody);
    cg->setContentsMargins(0, 0, 0, 0);
    cg->setSpacing(5);
    const QStringList edges = {"左", "上", "右", "下"};
    for (int i = 0; i < 4; i++) {
        cg->addWidget(label(edges[i], "muted"), i / 2, (i % 2) * 2);
        m_crop[i] = spin(qPrintable("crop" + QString::number(i)));
        m_crop[i]->setMaximumWidth(80);
        cg->addWidget(m_crop[i], i / 2, (i % 2) * 2 + 1);
        connect(m_crop[i], &QSpinBox::valueChanged, this, [this, i] {
            if (!m_updating)
                editClip(3 + i);
        });
    }
    cropBody->hide();
    fields->addWidget(cropBody);
    connect(crop, &QPushButton::toggled, this, [crop, cropBody](bool show) {
        cropBody->setVisible(show);
        crop->setText(show ? "▾  画面裁剪（像素）" : "▸  画面裁剪（像素）");
    });
    edit->addWidget(m_sizing);
    edit->addStretch();
    scroll->setWidget(m_inspector);
    m_inspectorPages = new QStackedWidget;
    m_inspectorPages->addWidget(scroll);
    auto *pencilPage = buildPencilInspector();
    m_inspectorPages->addWidget(pencilPage);
    auto *markTools = new QWidget;
    markTools->setObjectName("markTransformInspector");
    auto *markLayout = new QVBoxLayout(markTools);
    markLayout->setContentsMargins(14, 14, 14, 14);
    markLayout->setSpacing(9);
    auto *markTitle = label({}, "heading");
    markLayout->addWidget(markTitle);
    auto *markActions = new QHBoxLayout;
    for (int i = 0; i < 2; ++i) {
        auto *handle = m_markHandles[i] = new QPushButton(names[i]);
        handle->setCheckable(true);
        handle->setCursor(Qt::PointingHandCursor);
        connect(handle, &QPushButton::clicked, this, [this, i] {
            m_canvas->setTransformMode(i == 0 ? TransformMode::Move : TransformMode::Rotate);
            syncTransformTools();
            m_canvas->setFocus(Qt::ShortcutFocusReason);
        });
        markActions->addWidget(handle);
    }
    markLayout->addLayout(markActions);
    auto *markHint = label("按住 Shift 点选可增加或移除标注。\n多选时，标注绕选区中心旋转。", "muted");
    markHint->setWordWrap(true);
    markLayout->addWidget(markHint);
    auto *deselectMarks = new QPushButton("取消选择  Esc");
    connect(deselectMarks, &QPushButton::clicked, m_canvas, &VideoCanvas::clearAnnotationSelection);
    markLayout->addWidget(deselectMarks);
    markLayout->addStretch();
    m_inspectorPages->addWidget(markTools);
    connect(m_canvas, &VideoCanvas::annotationSelectionChanged, this, [this, markTitle](int count) {
        markTitle->setText(QString("标注变换 · 已选 %1 项").arg(count));
        syncTransformTools();
    });
    side->addWidget(m_inspectorPages, 1);
    // The drawing tools stay at the top regardless of how many clips are loaded.
    connect(m_inspectorPages, &QStackedWidget::currentChanged, side, [this, side, pencilPage] {
        side->setDirection(m_inspectorPages->currentWidget() == pencilPage
                           ? QBoxLayout::BottomToTop : QBoxLayout::TopToBottom);
    });
    line(outer);
    auto *footer = new QWidget;
    footer->setObjectName("footer");
    auto *foot = hbox(footer, 13, 3, 9);
    auto *dot = label("●", "accent");
    foot->addWidget(dot);
    m_status = label("就绪", "muted");
    m_status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    foot->addWidget(m_status, 1);
    m_cache = label({}, "mono");
    m_cache->setObjectName("cacheUsage");
    m_cache->setAccessibleName("应用内存和已缓存的视频帧");
    foot->addWidget(m_cache);
    auto *cacheSettings = new QPushButton("缓存设置…");
    cacheSettings->setObjectName("cacheSettings");
    cacheSettings->setProperty("role", "scope");
    cacheSettings->setToolTip("设置应用内存、工程与文件缓存限额，以及前后预读比例");
    cacheSettings->setCursor(Qt::PointingHandCursor);
    foot->addWidget(cacheSettings);
    connect(cacheSettings, &QPushButton::clicked, this, &ReviewWindow::showCacheSettings);
    auto *divider = new QFrame;
    divider->setObjectName("rule");
    divider->setFixedSize(1, 16);
    foot->addWidget(divider);
    auto *focusLabel = label("Focus", "muted");
    focusLabel->setToolTip("时间线显示和播放范围，包含起止帧。Shift 加左键选段后，也可右键设为 Focus。");
    foot->addWidget(focusLabel);
    auto *focusRange = new QHBoxLayout;
    focusRange->setSpacing(4);
    foot->addLayout(focusRange);
    auto focusField = [this, focusRange](bool first) {
        auto *field = new DragSpinBox<ProjectFrameBox>;
        field->setObjectName(first ? "focusFirst" : "focusLast");
        field->setAccessibleName(first ? "Focus 起点" : "Focus 终点");
        field->setToolTip(field->accessibleName() + " · 跟随左下角切换工程帧或工程时间");
        field->setButtonSymbols(QAbstractSpinBox::NoButtons);
        field->setKeyboardTracking(false);
        field->setAlignment(Qt::AlignCenter);
        connect(field, &QSpinBox::valueChanged, this, [this, first](int value) {
            const auto range = m_timeline->focusRange();
            if (first) m_timeline->setFocusRange(value, std::max(value, range.last));
            else m_timeline->setFocusRange(std::min(value, range.first), value);
        });
        focusRange->addWidget(field);
        return field;
    };
    m_focusFirst = focusField(true);
    focusRange->addWidget(label("–", "muted"));
    m_focusLast = focusField(false);
    m_resetFocus = new QPushButton("全长");
    m_resetFocus->setObjectName("resetFocus");
    m_resetFocus->setProperty("role", "scope");
    m_resetFocus->setToolTip("恢复完整时间线 · 也可双击时间轴");
    m_resetFocus->setCursor(Qt::PointingHandCursor);
    foot->addWidget(m_resetFocus);
    connect(m_resetFocus, &QPushButton::clicked, this, [this] { m_timeline->setFocusRange(m_first, m_last); });
    connect(m_timeline, &Timeline::focusRangeChanged, this, [this](Lane previous, Lane current, bool panning) {
        // Panning must not seek now or change the loop on the next playback tick.
        if (panning && m_direction && !m_playbackBeforePan)
            m_playbackBeforePan.emplace(previous.first, previous.last);
        if (!panning || (m_playbackBeforePan && *m_playbackBeforePan == std::pair{current.first, current.last}))
            m_playbackBeforePan.reset();
        syncFocusControls();
        if (panning) return;
        const auto [first, last] = playbackRange();
        if (m_direction && (m_scene.frame < first || m_scene.frame > last)) {
            if (first > last) setPlayback(0);
            else {
                m_audioNeedsSeek = true;
                setPosition(m_direction > 0 ? first : last);
                m_next = m_clock.nsecsElapsed() / 1.e6 + 1000. /
                    (m_scene.fps * m_scene.playbackSpeed.effectiveAt(m_scene.frame));
            }
        }
    });
    outer->addWidget(footer);
    for (auto *field : root->findChildren<QAbstractSpinBox *>()) {
        const auto tip = field->toolTip();
        field->setToolTip((tip.isEmpty() ? QString{} : tip + "\n") + field->accessibleDescription());
    }
    buildMenus();
    auto screen = QApplication::primaryScreen();
    QSize available = screen ? screen->availableGeometry().size() : QSize(1280, 800);
    setMinimumSize(qMin(805, qMax(1, available.width() - 24)), 495);
    resize(qMin(1380, int(available.width() * .88)), qMin(880, int(available.height() * .86)));
}

QWidget *ReviewWindow::buildPencilInspector() {
    auto *panel = new QWidget;
    panel->setObjectName("pencilInspector");
    auto *page = new QVBoxLayout(panel);
    page->setContentsMargins(0, 0, 0, 0);
    page->setSpacing(0);

    // Keep the tool grid pinned while the tool settings and ghost controls scroll.
    auto *header = new QVBoxLayout;
    header->setContentsMargins(14, 12, 14, 10);
    header->setSpacing(8);
    header->addWidget(label("标注 · Grease Pencil", "heading"));
    auto *grid = new QGridLayout;
    grid->setSpacing(4);
    constexpr int columns = 5;
    for (int column = 0; column < columns; ++column)
        grid->setColumnStretch(column, 1);
    constexpr struct {
        PencilTool tool;
        Glyph glyph;
        const char *id, *name, *tip;
    } tools[] = {
        {PencilTool::Draw, Glyph::Pencil, "pencilDraw", "画线", "在当前帧拖动画线，单击画点"},
        {PencilTool::Marker, Glyph::Marker, "pencilMarker", "马克笔", "半透明标记，反复涂抹仍可看见底色"},
        {PencilTool::Text, Glyph::Text, "pencilText", "文字", "点击画面输入或编辑文字 · 回车换行 · 点击外部确认 · Esc 取消"},
        {PencilTool::Eraser, Glyph::Eraser, "pencilEraser", "橡皮擦", "点击本帧的笔迹或文字，整项擦除"},
        {PencilTool::Marquee, Glyph::Marquee, "pencilMarquee", "框选", "拖框选中碰到的所有标注，按住 Shift 可加选"},
    };
    m_pencilTools = new QButtonGroup(panel);
    int cell = 0;
    for (const auto &tool : tools) {
        auto *item = new InspectorToolButton(tool.glyph, tool.name);
        item->setObjectName(tool.id);
        item->setToolTip(tool.tip);
        m_pencilTools->addButton(item, int(tool.tool));
        grid->addWidget(item, cell / columns, cell % columns);
        ++cell;
    }
    header->addLayout(grid);
    page->addLayout(header);
    line(page);

    auto *scroll = new QScrollArea;
    // Leave room for the current tool's actions even in a short multi-clip window.
    scroll->setMinimumHeight(130);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    page->addWidget(scroll, 1);
    auto *settingsPanel = new QWidget;
    auto *layout = new QVBoxLayout(settingsPanel);
    layout->setContentsMargins(14, 10, 14, 14);
    layout->setSpacing(9);
    auto *brushPanel = new QWidget;
    auto *brush = new QGridLayout(brushPanel);
    brush->setContentsMargins(0, 0, 0, 0);
    brush->addWidget(label("颜色", "muted"), 0, 0);
    auto *sizeLabel = label("粗细", "muted");
    brush->addWidget(sizeLabel, 0, 1);
    m_pencilColor = new QPushButton;
    m_pencilColor->setObjectName("pencilColor");
    m_pencilColor->setAccessibleName("标注颜色");
    m_pencilColor->setToolTip("选择新标注的颜色");
    brush->addWidget(m_pencilColor, 1, 0);
    auto *sizes = new QStackedWidget;
    sizes->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto strokeWidth = [sizes](const QString &id, const QString &name) {
        auto *field = new DragSpinBox<QDoubleSpinBox>;
        field->setObjectName(id);
        field->setAccessibleName(name);
        field->setToolTip(QString("按工程画布的像素设置%1").arg(name));
        field->setRange(PencilSettings::minWidth, PencilSettings::maxWidth);
        field->setSingleStep(0.5);
        field->setDecimals(2);
        field->setSuffix(" px");
        field->setKeyboardTracking(false);
        field->setAlignment(Qt::AlignRight);
        sizes->addWidget(field);
        return field;
    };
    m_pencilWidth = strokeWidth("pencilWidth", "画笔粗细");
    m_markerWidth = strokeWidth("pencilMarkerWidth", "马克笔粗细");
    m_fontSize = new DragSpinBox<QDoubleSpinBox>;
    m_fontSize->setObjectName("pencilFontSize");
    m_fontSize->setAccessibleName("文字字号");
    m_fontSize->setToolTip("按工程画布的像素设置文字字号");
    m_fontSize->setRange(PencilSettings::minFontSize, PencilSettings::maxFontSize);
    m_fontSize->setSuffix(" px");
    m_fontSize->setDecimals(1);
    m_fontSize->setKeyboardTracking(false);
    m_fontSize->setAlignment(Qt::AlignRight);
    sizes->addWidget(m_fontSize);
    brush->addWidget(sizes, 1, 1);
    brush->setColumnStretch(0, 1);
    brush->setColumnStretch(1, 1);
    layout->addWidget(brushPanel);

    auto *markerHint = label(QString("不透明度固定 %1%，重叠处仍可见底色。")
                             .arg(qRound(PencilStroke::markerAlpha * 100. / 255.)), "muted");
    markerHint->setWordWrap(true);
    layout->addWidget(markerHint);
    auto *eraseHint = label("点击本帧的笔迹或文字，整项擦除。", "muted");
    eraseHint->setWordWrap(true);
    layout->addWidget(eraseHint);
    auto *selectionPanel = new QWidget;
    auto *selection = new QVBoxLayout(selectionPanel);
    selection->setContentsMargins(0, 0, 0, 0);
    selection->setSpacing(7);
    auto *actions = new QHBoxLayout;
    auto *count = label("已选 0 项");
    count->setObjectName("pencilSelectionCount");
    actions->addWidget(count, 1);
    auto *transform = button("变换选区", Glyph::Select, "切换到变换工具 (V)，保留选中的标注");
    transform->setObjectName("pencilTransformSelection");
    transform->setEnabled(false);
    actions->addWidget(transform);
    selection->addLayout(actions);
    auto *hint = label("拖框触碰笔迹或文字即可选中。\nShift 加选 · Esc 取消 · W 移动 · E 旋转", "muted");
    hint->setWordWrap(true);
    selection->addWidget(hint);
    layout->addWidget(selectionPanel);
    connect(m_canvas, &VideoCanvas::annotationSelectionChanged, this, [count, transform](int n) {
        count->setText(QString("已选 %1 项").arg(n));
        transform->setEnabled(n > 0);
    });
    connect(transform, &QPushButton::clicked, this, [this] { setTool(ViewportTool::Transform); });
    connect(m_pencilTools, &QButtonGroup::idToggled, this,
            [this, sizes, sizeLabel, brushPanel, markerHint, eraseHint, selectionPanel, scroll](int id, bool checked) {
        if (!checked) return;
        const auto tool = PencilTool(id);
        m_canvas->setPencilTool(tool);
        const bool text = tool == PencilTool::Text;
        const bool marker = tool == PencilTool::Marker;
        sizes->setCurrentWidget(text ? m_fontSize : marker ? m_markerWidth : m_pencilWidth);
        sizeLabel->setText(text ? "字号" : "粗细");
        brushPanel->setVisible(text || marker || tool == PencilTool::Draw);
        markerHint->setVisible(marker);
        eraseHint->setVisible(tool == PencilTool::Eraser);
        selectionPanel->setVisible(tool == PencilTool::Marquee);
        scroll->verticalScrollBar()->setValue(0);
    });
    m_pencilTools->button(int(m_canvas->pencilTool()))->setChecked(true);

    m_pencilUndo = new QPushButton("撤销本帧标注操作");
    m_pencilUndo->setObjectName("pencilUndo");
    m_pencilUndo->setToolTip(m_viewportPencilUndo->toolTip());
    layout->addWidget(m_pencilUndo);
    connect(m_pencilUndo, &QPushButton::clicked, this, &ReviewWindow::undoAnnotation);
    line(layout);
    m_ghosting = new QCheckBox("显示前后帧残影");
    m_ghosting->setObjectName("pencilGhosting");
    m_ghosting->setToolTip("在当前画面上叠加附近工程帧的笔迹");
    layout->addWidget(m_ghosting);
    auto *options = new QWidget;
    auto *ghost = new QGridLayout(options);
    ghost->setContentsMargins(0, 0, 0, 0);
    ghost->setSpacing(5);
    ghost->addWidget(label("当前帧之前", "muted"), 0, 0);
    ghost->addWidget(label("当前帧之后", "muted"), 0, 1);
    m_ghostBefore = spin("pencilBefore", 0, PencilSettings::maxGhostFrames);
    m_ghostAfter = spin("pencilAfter", 0, PencilSettings::maxGhostFrames);
    m_ghostBefore->setAccessibleName("显示当前帧之前的帧数");
    m_ghostAfter->setAccessibleName("显示当前帧之后的帧数");
    m_ghostBefore->setToolTip("显示前几帧的笔迹，填 0 关闭这一侧");
    m_ghostAfter->setToolTip("显示后几帧的笔迹，填 0 关闭这一侧");
    m_ghostBefore->setSuffix(" 帧");
    m_ghostAfter->setSuffix(" 帧");
    ghost->addWidget(m_ghostBefore, 1, 0);
    ghost->addWidget(m_ghostAfter, 1, 1);
    ghost->addWidget(label("残影显示", "muted"), 2, 0, 1, 2);
    m_ghostStyle = new QComboBox;
    m_ghostStyle->setObjectName("pencilGhostStyle");
    m_ghostStyle->setAccessibleName("残影显示方式");
    m_ghostStyle->addItems({"随距离渐淡", "实心"});
    ghost->addWidget(m_ghostStyle, 3, 0, 1, 2);
    ghost->setColumnStretch(0, 1);
    ghost->setColumnStretch(1, 1);
    layout->addWidget(options);
    layout->addStretch();
    scroll->setWidget(settingsPanel);

    auto change = [this](auto member, auto value) {
        auto &settings = m_scene.annotations.settings;
        if (m_updating || settings.*member == value)
            return;
        settings.*member = value;
        m_canvas->setAnnotations(m_scene.annotations);
        markDirty();
    };
    connect(m_pencilColor, &QPushButton::clicked, this, [this, change] {
        const QColor color = QColorDialog::getColor(m_scene.annotations.settings.color, this, "画笔颜色");
        if (color.isValid()) {
            change(&PencilSettings::color, color);
            syncPencilControls();
        }
    });
    connect(m_pencilWidth, &QDoubleSpinBox::valueChanged, this,
            [change](double width) { change(&PencilSettings::width, width); });
    connect(m_markerWidth, &QDoubleSpinBox::valueChanged, this,
            [change](double width) { change(&PencilSettings::markerWidth, width); });
    connect(m_fontSize, &QDoubleSpinBox::valueChanged, this,
            [change](double size) { change(&PencilSettings::fontSize, size); });
    connect(m_ghosting, &QCheckBox::toggled, this, [change, options](bool on) {
        options->setEnabled(on);
        change(&PencilSettings::ghosting, on);
    });
    options->setEnabled(false);
    connect(m_ghostBefore, &QSpinBox::valueChanged, this,
            [change](int count) { change(&PencilSettings::before, count); });
    connect(m_ghostAfter, &QSpinBox::valueChanged, this,
            [change](int count) { change(&PencilSettings::after, count); });
    connect(m_ghostStyle, &QComboBox::currentIndexChanged, this,
            [change](int i) { change(&PencilSettings::fade, i == 0); });
    return panel;
}

void ReviewWindow::syncPencilControls() {
    QScopedValueRollback guard(m_updating, true);
    const auto &settings = m_scene.annotations.settings;
    QPixmap swatch(16, 16);
    swatch.fill(theme::muted);
    {
        QPainter painter(&swatch);
        painter.fillRect(1, 1, 14, 14, settings.color);
    }
    m_pencilColor->setIcon(QIcon(swatch));
    m_pencilColor->setText(settings.color.name().toUpper());
    m_pencilWidth->setValue(settings.width);
    m_markerWidth->setValue(settings.markerWidth);
    m_fontSize->setValue(settings.fontSize);
    m_ghosting->setChecked(settings.ghosting);
    m_ghostBefore->setValue(settings.before);
    m_ghostAfter->setValue(settings.after);
    m_ghostStyle->setCurrentIndex(settings.fade ? 0 : 1);
    updatePencilUndo();
}

void ReviewWindow::syncTransformTools() {
    const bool marks = m_canvas->hasAnnotationSelection();
    m_inspectorPages->setCurrentIndex(m_canvas->tool() == ViewportTool::Pencil ? 1 : marks ? 2 : 0);
    for (int i = 0; i < 2; ++i)
        m_markHandles[i]->setChecked(i == int(m_canvas->transformMode()));
    m_manipulators->setVisible(m_canvas->tool() == ViewportTool::Transform);
    for (int i = 0; i < 4; ++i)
        m_transformHandles[i]->setChecked(m_canvas->pivotEditing() ? i == 3 : i == int(m_canvas->transformMode()));
}

void ReviewWindow::selectPencil() {
    const auto tool = m_canvas->pencilTool();
    if (tool == PencilTool::Marker || tool == PencilTool::Eraser || tool == PencilTool::Marquee)
        m_pencilTools->button(int(PencilTool::Draw))->setChecked(true);
    setTool(ViewportTool::Pencil);
}

void ReviewWindow::customRateDialog() {
    auto *dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle("自定义工程帧率");
    auto *layout = new QVBoxLayout(dialog);
    layout->addWidget(label("输入 0.001–1000 fps，可用小数或分数，例如 58.73 或 30000/1001。"));
    auto *input = new QLineEdit(QString::number(m_scene.fps, 'g', QLocale::FloatingPointShortest));
    input->setObjectName("customFpsInput");
    input->setAccessibleName("工程帧率");
    layout->addWidget(input);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText("确定");
    buttons->button(QDialogButtonBox::Cancel)->setText("取消");
    layout->addWidget(buttons);
    auto readRate = [input] {
        const auto parts = input->text().trimmed().split('/');
        const double numerator = parts.front().toDouble();
        const double denominator = parts.size() == 1 ? 1. : parts.last().toDouble();
        return parts.size() <= 2 && numerator > 0. && denominator > 0. ? numerator / denominator : 0.;
    };
    connect(input, &QLineEdit::textChanged, dialog, [buttons, readRate] {
        buttons->button(QDialogButtonBox::Ok)->setEnabled(isValidProjectRate(readRate()));
    });
    connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(dialog, &QDialog::accepted, this, [this, readRate] { setRate(readRate()); });
    dialog->open();
    input->setFocus();
    input->selectAll();
}

void ReviewWindow::buildMenus() {
    const auto makeMenu = [this](const QString &name) {
        auto *menu = new QMenu(name, this);
        m_projectMenus.append(menu);
        if (!m_tabs)
            menuBar()->addMenu(menu);
        return menu;
    };
    m_fileMenu = makeMenu("文件");
    auto *create = m_fileMenu->addAction(m_tabs ? "新建工程标签" : "新建工程…", QKeySequence::New,
                                         this, &ReviewWindow::newProject);
    if (m_tabs) {
        create->setShortcuts({QKeySequence::New, QKeySequence("Ctrl+T")});
        auto *close = m_fileMenu->addAction("关闭工程标签", this, [this] { m_tabs->requestClose(this); });
        close->setShortcuts(QKeySequence::Close);
    }
    m_fileMenu->addAction("打开工程…", QKeySequence("Ctrl+Shift+O"), this, &ReviewWindow::projectDialog);
    m_fileMenu->addAction("导入素材…", QKeySequence::Open, this, &ReviewWindow::openDialog);
    m_fileMenu->addSeparator();
    m_fileMenu->addAction("保存工程", QKeySequence::Save, this, [this] { saveDialog(); });
    m_fileMenu->addAction("工程另存为…", QKeySequence::SaveAs, this, [this] { saveDialog(true); });
    m_fileMenu->addAction("另存为审阅包（含原始素材）…", this, [this] { saveDialog(true, true); });
    auto *play = makeMenu("播放");
    play->addAction("播放 / 暂停", QKeySequence(Qt::Key_Space), this,
                    [this] { setPlayback(m_direction ? 0 : 1); });
    play->addAction("正放", QKeySequence("L"), this, [this] { setPlayback(1); });
    play->addAction("暂停", QKeySequence("K"), this, [this] { setPlayback(0); });
    play->addAction("倒放", QKeySequence("J"), this, [this] { setPlayback(-1); });
    auto step = [this](int distance) {
        if (auto *s = qobject_cast<QAbstractSpinBox *>(QApplication::focusWidget()))
            s->clearFocus();
        seekInFocus(m_scene.frame + distance);
    };
    play->addAction("上一帧", QKeySequence(Qt::Key_Left), this, [step] { step(-1); });
    play->addAction("下一帧", QKeySequence(Qt::Key_Right), this, [step] { step(1); });
    play->addAction("后退十帧", QKeySequence("Shift+Left"), this, [step] { step(-10); });
    play->addAction("前进十帧", QKeySequence("Shift+Right"), this, [step] { step(10); });
    play->addAction("跳到起点", QKeySequence(Qt::Key_Home), this, [this] { seek(m_timeline->focusRange().first); });
    play->addAction("跳到终点", QKeySequence(Qt::Key_End), this, [this] { seek(m_timeline->focusRange().last); });
    play->addSeparator();
    m_overlapAction = play->addAction("仅播放当前视图的公共区间");
    m_overlapAction->setCheckable(true);
    connect(m_overlapAction, &QAction::triggered, this, &ReviewWindow::setOverlap);
    auto *clip = makeMenu("素材");
    clip->addAction("当前素材帧设为入点", QKeySequence("I"), this, [this] { trimAtPlayhead(true); });
    clip->addAction("当前素材帧设为出点", QKeySequence("O"), this, [this] { trimAtPlayhead(false); });
    clip->addSeparator();
    clip->addAction("向前移动一工程帧", QKeySequence("["), this, [this] { nudgeClip(-1); });
    clip->addAction("向后移动一工程帧", QKeySequence("]"), this, [this] { nudgeClip(1); });
    auto *view = makeMenu("视图");
    view->addAction("逐帧工具", QKeySequence("A"), this, [this] { setTool(ViewportTool::Scrub); });
    view->addAction("选取与变换工具", QKeySequence("V"), this, [this] { setTool(ViewportTool::Transform); });
    view->addAction("画笔工具", QKeySequence("B"), this, &ReviewWindow::selectPencil);
    m_pencilUndoAction = new QAction("撤销本帧标注操作", this);
    m_pencilUndoAction->setShortcut(QKeySequence::Undo);
    m_pencilUndoAction->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    addAction(m_pencilUndoAction);
    view->addAction(m_pencilUndoAction);
    connect(m_pencilUndoAction, &QAction::triggered, this, &ReviewWindow::undoAnnotation);
    view->addSeparator();
    QStringList modes = {"单画面", "并排", "擦除", "叠化"};
    for (int i = 0; i < 4; i++) {
        auto *shortcut = new QShortcut(QKeySequence(QString::number(i + 1)), this);
        connect(shortcut, &QShortcut::activated, this, [this, i] {
            if (!qobject_cast<QAbstractSpinBox *>(QApplication::focusWidget()))
                setMode(CompareMode(i));
        });
        view->addAction(modes[i], this, [this, i] { setMode(CompareMode(i)); });
    }
    view->addAction("所选素材适屏 (F)", this, &ReviewWindow::fitSelection);
    view->addAction("全屏", QKeySequence("F11"), this,
                    [this] { window()->isFullScreen() ? window()->showNormal() : window()->showFullScreen(); });
    auto *esc = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    connect(esc, &QShortcut::activated, this, [this] {
        if (m_canvas->hasAnnotationSelection() || m_canvas->marqueeActive())
            m_canvas->clearAnnotationSelection();
        else if (window()->isFullScreen())
            window()->showNormal();
        else
            setPlayback(0);
    });
    auto *help = makeMenu("帮助");
    auto *about = new QAction("关于 FrameViewer", this);
    about->setObjectName("aboutFrameViewer");
    about->setMenuRole(QAction::AboutRole);
    help->addAction(about);
    connect(about, &QAction::triggered, this, &ReviewWindow::showAbout);
    if (m_tabs) m_tabs->addUpdateActions(help);
    help->addAction("打开日志文件夹", this, [this] {
        const auto directory = logDirectory();
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(directory))) {
            qWarning() << "Could not open diagnostic directory:" << directory;
            QMessageBox::warning(this, "日志", "无法打开日志文件夹。\n" + QDir::toNativeSeparators(directory));
        }
    });
    help->addAction("操作说明", this, [this] {
        QMessageBox::information(
            this, "FrameViewer 操作说明",
            "将视频或图片拖入窗口，或使用「导入素材」。素材帧号从 0 开始。静态图片在整个时间线上保持。\n\n"
            "点击素材切换主画面。在擦除或叠化模式下，使用画面下方的菜单选择第二路素材。\n\n"
            "左右方向键每次移动一个工程帧，各路素材按同一时刻的显示时间戳取帧。"
            "播放栏可选择工程帧率，或输入 58.73、30000/1001 等自定义值。\n\n"
            "A 逐帧工具：在视口按住左键，每向左或向右拖动 8 像素移动一帧。\n"
            "V 变换工具：W 移动，E 旋转，R 等比缩放。D 编辑枢轴，可移动和旋转，再按 D 确定。"
            "在素材检查器中也可输入位置、角度和缩放，按住数值上下拖动微调，或按原始像素裁去四边。"
            "任一工具下都可从右侧素材列表选中画面，点「独显」临时隐藏其他画面，F 将所选素材适配画布。\n\n"
            "变换工具下可点选本帧笔迹和文字，Shift 加选或取消，W 移动，E 绕选区中心旋转。Esc 取消选择。\n\n"
            "B 画笔工具　在检查器顶部切换画线、马克笔、文字、橡皮擦和框选。"
            "选择文字后点击画布直接输入，点击已有文字块可修改。回车换行，点击外部或按 ⌘ / Ctrl + 回车确认，Esc 取消。"
            "马克笔可单独设置粗细，不透明度固定，反复涂抹仍可看见底色。"
            "拖框碰到本帧的笔迹或文字就会选中整项。"
            "按住 Shift 加选，Esc 取消。按 V 或点「变换选区」可一起移动和旋转。"
            "检查器可设置笔色、粗细和前后帧残影。"
            "在画布上按 ⌘Z / Ctrl+Z 撤销本帧上个标注。笔迹随工程保存。\n\n"
            "入点与出点均包含该素材帧。「距起点 Offset」指定从时间线起点到素材起播的工程帧数。起播前保持入点帧且静音。"
            "也可切到「起始工程帧」输入绝对帧号。指定素材帧后点击「对齐到播放头」，即可对"
            "齐两个动作。\n\n"
            "轻按空格 播放或暂停　 空格或 Ctrl 加左键拖动 平移画布　 按住 Z 拖动 缩放　 F11 全屏\n"
            "J / K / L 倒放、暂停、正放　 ← / → 逐帧　 Shift + ← / → 十帧　 1–4 切换视图\nI "
            "/ O 设素材入点或出点　 [ / ] 微调素材偏移\n"
            "右下角 Focus 编辑时间线的显示和播放范围。按住 Shift 左键拖选，右键可设为 Focus 或调整局部倍速。"
            "双指滑动只平移时间线，捏合缩放。播放中平移会保留本轮播放范围。"
            "按住 Alt（Mac 上为 Option），中键拖动平移，右键拖动缩放。双击恢复全长。"
            "鼠标滚轮逐帧，⌘ / Ctrl 加滚轮缩放。"
            "右键已有色条可修改或移除。工程帧号旁的全局倍速与局部倍速相乘。\n\n"
            "播放头旁的「全段」可切换为公共区间。监看倍率 100% 对应原始像素，Alt "
            "/ Option + 拖动可平移。");
    });
}
} // namespace fv
