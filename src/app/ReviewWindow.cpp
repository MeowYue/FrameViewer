#include "ReviewWindow.h"
#include "ReviewPackage.h"
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QTextEdit>
#include "Icons.h"
#include "ProjectTabs.h"
#include "ReviewPackage.h"
#include "Timeline.h"

#include <QAction>
#include <QApplication>
#include <QAudioOutput>
#include <QCloseEvent>
#include <QComboBox>
#include <QDir>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QKeyEvent>
#include <QListWidget>
#include <QLocale>
#include <QLoggingCategory>
#include <QMediaPlayer>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QPointer>
#include <QProgressDialog>
#include <QThread>
#include <QScopedValueRollback>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <climits>

namespace fv {
namespace {
Q_LOGGING_CATEGORY(projectLog, "frameviewer.project")
const QString videoFilter = "视频和图片 (*.mov *.mp4 *.m4v *.mkv *.avi *.webm *.mpg *.mpeg *.m2ts *.mts *.ts "
                            "*.mxf *.wmv *.flv *.ogv *.vob *.png *.jpg *.jpeg *.bmp *.tif *.tiff *.webp *.tga *.gif *.apng);;"
                            "图片 (*.png *.jpg *.jpeg *.bmp *.tif *.tiff *.webp *.tga *.gif *.apng);;所有文件 (*)";
const QString sceneFilter = "FrameViewer 工程和审阅包 (*.frameview *.frameviewpkg)";
const QString projectFilter = "工程文件 (*.frameview)";
const QString packageFilter = "审阅包，含原始素材 (*.frameviewpkg)";
QSet<QString> exportingPackages;
QString packageKey(const QString &path) {
    const QFileInfo file(path);
    const auto canonicalParent = file.absoluteDir().canonicalPath();
    const auto key = canonicalParent.isEmpty() ? file.absoluteFilePath() : QDir(canonicalParent).filePath(file.fileName());
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    return key.normalized(QString::NormalizationForm_C).toCaseFolded();
#else
    return key;
#endif
}
QString fpsText(double rate) { return QString::number(rate, 'g', 9); }
int boundedFrame(double value) { return int(std::clamp(value, -1000000000., 1000000000.)); }
} // namespace

ReviewWindow::ReviewWindow(QWidget *parent, ProjectTabs *tabs) : DisplayWindow(parent), m_tabs(tabs) {
    if (tabs)
        setWindowFlags(Qt::Widget);
    m_cachePool = tabs ? tabs->m_cachePool : std::make_shared<FrameCachePool>(savedCacheLimits());
    if (!tabs)
        m_cachePool->setActiveProject(cacheProjectId());
    buildUi();
    connect(m_canvas, &VideoCanvas::pencilPressed, this, [this] {
        // Freeze the image under the pointer, even if a newer seek is still decoding.
        if (!m_annotationFrame)
            return;
        if (m_scene.frame != *m_annotationFrame)
            seek(*m_annotationFrame);
        else
            setPlayback(0);
    });
    connect(m_canvas, &VideoCanvas::strokeFinished, this,
            [this](int frame, const QSizeF &referenceSize, const PencilStroke &stroke) {
        if (m_annotationFrame != frame || stroke.points.isEmpty())
            return;
        appendAnnotation(frame, referenceSize, stroke);
    });
    connect(m_canvas, &VideoCanvas::annotationEraseRequested, this, &ReviewWindow::eraseAnnotation);
    connect(m_canvas, &VideoCanvas::annotationsTransformed, this, &ReviewWindow::transformAnnotations);
    connect(m_canvas, &VideoCanvas::textPlaced, this,
            [this](int frame, const QSizeF &reference, const PencilText &note) {
        if (m_annotationFrame == frame) appendAnnotation(frame, reference, note);
    });
    syncPencilControls();
    syncPlaybackSpeedControls();
    qApp->installEventFilter(this);
    m_clock.start();
    m_timer.setTimerType(Qt::PreciseTimer);
    connect(&m_timer, &QTimer::timeout, this, &ReviewWindow::pump);
    rebuildList();
    updateRange();
    updateEditor();
    updateTitle();
}
const VideoSource *ReviewWindow::source(int index) const {
    return index >= 0 && size_t(index) < m_sources.size() ? m_sources[size_t(index)].media.get() : nullptr;
}
bool ReviewWindow::eventFilter(QObject *object, QEvent *event) {
    if (event->type() == QEvent::MouseButtonPress && m_canvas->editingText()) {
        const auto *widget = qobject_cast<QWidget *>(object);
        if (widget && widget->window() == window() && widget != m_canvas && !m_canvas->isAncestorOf(widget))
            commitTextEdit();
    }
    if ((object == this || object == m_stack) && (event->type() == QEvent::DragEnter ||
        event->type() == QEvent::DragMove || event->type() == QEvent::Drop)) {
        handleFileDrag(static_cast<QDropEvent *>(event));
        return true;
    }
    if ((object == window() && event->type() == QEvent::WindowDeactivate) ||
        (object == this && event->type() == QEvent::Hide)) {
        m_canvas->releasePanKey();
        m_canvas->setZoomKeyDown(false);
    }
    if (event->type() != QEvent::ShortcutOverride && event->type() != QEvent::KeyPress &&
        event->type() != QEvent::KeyRelease)
        return false;
    const auto *target = qobject_cast<QWidget *>(object);
    auto *key = static_cast<QKeyEvent *>(event);
    if (event->type() == QEvent::KeyRelease && key->key() == Qt::Key_Z && m_canvas->zoomKeyDown() && !key->isAutoRepeat()) {
        m_canvas->setZoomKeyDown(false);
        return true;
    }
    if (!target || !isVisible() || target->window() != window() || m_canvas->editingText() ||
        qobject_cast<const QLineEdit *>(target) ||
        qobject_cast<const QPlainTextEdit *>(target) || qobject_cast<const QTextEdit *>(target))
        return false;
    if (key->key() == Qt::Key_Z && key->modifiers() == Qt::NoModifier) {
        event->accept();
        if (event->type() != QEvent::ShortcutOverride && !key->isAutoRepeat())
            m_canvas->setZoomKeyDown(event->type() == QEvent::KeyPress);
        return true;
    }
    if (key->modifiers() == Qt::NoModifier) {
        const int k = key->key();
        const bool markKey = m_canvas->hasAnnotationSelection() && (k == Qt::Key_W || k == Qt::Key_E);
        const bool transformKey = markKey || (m_canvas->tool() == ViewportTool::Transform &&
            (k == Qt::Key_W || k == Qt::Key_E || k == Qt::Key_R || k == Qt::Key_D));
        if (k == Qt::Key_F || transformKey) {
            event->accept();
            if (event->type() == QEvent::KeyPress && !key->isAutoRepeat()) {
                if (markKey) setTool(ViewportTool::Transform);
                if (k == Qt::Key_F) fitSelection();
                else if (k == Qt::Key_D) m_canvas->togglePivotEdit();
                else m_canvas->setTransformMode(k == Qt::Key_W ? TransformMode::Move :
                                                k == Qt::Key_E ? TransformMode::Rotate : TransformMode::Scale);
                if (transformKey) syncTransformTools();
            }
            return true;
        }
    }
    if (key->key() != Qt::Key_Space || (key->modifiers() != Qt::NoModifier && !m_canvas->panKeyDown()))
        return false;
    // A tap toggles transport on release, once we know it wasn't a pan.
    event->accept();
    if (event->type() == QEvent::ShortcutOverride || key->isAutoRepeat())
        return true;
    if (event->type() == QEvent::KeyPress)
        m_canvas->pressPanKey();
    else if (m_canvas->releasePanKey())
        setPlayback(m_direction ? 0 : 1);
    return true;
}
void ReviewWindow::handleFileDrag(QDropEvent *drop) {
    QStringList paths;
    for (const auto &url : drop->mimeData()->urls())
        if (url.isLocalFile())
            paths.append(url.toLocalFile());
    // Import references local files. Never tell Finder/Explorer to move the originals.
    const auto action = drop->possibleActions().testFlag(Qt::CopyAction) ? Qt::CopyAction : Qt::LinkAction;
    if (paths.isEmpty() || !drop->possibleActions().testFlag(action)) {
        drop->ignore();
        return;
    }
    drop->setDropAction(action);
    drop->accept();
    if (drop->type() == QEvent::Drop) {
        const bool showNew = paths.size() == 1 && !isProjectFile(paths.front()) &&
                             m_scene.mode == int(CompareMode::Single);
        openPaths(paths);
        if (showNew)
            select(int(m_scene.clips.size()) - 1);
    }
}
void ReviewWindow::openDialog() {
    auto files = QFileDialog::getOpenFileNames(this, "导入素材", QSettings().value("lastFolder").toString(),
                                               videoFilter);
    if (!files.isEmpty())
        addMedia(files);
}
void ReviewWindow::projectDialog() {
    const auto path = QFileDialog::getOpenFileName(this, "打开工程",
                                                   QSettings().value("lastFolder").toString(), sceneFilter);
    if (!path.isEmpty())
        openPaths({path});
}
void ReviewWindow::openPaths(const QStringList &paths) {
    if (paths.isEmpty())
        return;
    if (m_tabs) {
        m_tabs->openPaths(paths);
        return;
    }
    QStringList videos;
    for (const auto &path : paths) {
        if (isProjectFile(path)) {
            if (!allowReplace())
                return;
            QString error;
            if (!openProject(path, error))
                QMessageBox::warning(this, "打开失败", error);
        } else
            videos.append(path);
    }
    if (!videos.isEmpty())
        addMedia(videos);
}
void ReviewWindow::addMedia(const QStringList &paths) {
    if (paths.isEmpty())
        return;
    setPlayback(0);
    const bool first = m_sources.empty();
    for (const auto &path : paths) {
        ClipSettings clip;
        clip.path = QFileInfo(path).absoluteFilePath();
        m_scene.clips.push_back(clip);
        m_sources.push_back({openSource(clip.path), {}});
    }
    if (first) {
        m_scene.primary = 0;
        m_scene.reference = m_sources.size() > 1 ? 1 : 0;
    } else if (m_sources.size() > 1 && m_scene.primary == m_scene.reference)
        m_scene.reference = m_scene.primary ? 0 : 1;
    QSettings().setValue("lastFolder", QFileInfo(paths.first()).absolutePath());
    markDirty();
    rebuildList();
    updateRange(false);
    updateEditor();
    invalidate();
}
bool ReviewWindow::openProject(const QString &path, QString &error) {
    if (!m_packageDestination.isEmpty() || exportingPackages.contains(packageKey(path))) {
        error = "审阅包正在保存，完成后可打开。";
        return false;
    }
    Scene scene;
    const bool loaded = isReviewPackage(path) ? loadReviewPackage(path, scene, error) : loadScene(path, scene, error);
    if (!loaded) {
        qCCritical(projectLog) << "Open failed:" << path << error;
        return false;
    }
    setPlayback(0);
    stopAudio();
    m_canvas->setSources({});
    m_sources.clear();
    m_isolatedSource = -1;
    m_fitPending = false;
    m_canvas->setIsolatedSource(-1);
    m_canvas->setZoom(0);
    ++m_reviewRevision;
    m_scene = std::move(scene);
    m_timeline->resetView();
    syncPlaybackSpeedControls();
    m_annotationFrame.reset();
    m_canvas->setAnnotationFrame(std::nullopt);
    m_pencilHistory.clear();
    syncAnnotationDisplay();
    syncPencilControls();
    m_editReference = false;
    m_path = QFileInfo(path).absoluteFilePath();
    m_dirty = false;
    m_suggestRenamedPath = false;
    m_followRate = false;
    QSettings().setValue("lastFolder", QFileInfo(path).absolutePath());
    for (const auto &clip : m_scene.clips)
        m_sources.push_back({openSource(clip.path), {}});
    if (m_scene.primary == m_scene.reference && m_sources.size() > 1)
        m_scene.reference = m_scene.primary ? 0 : 1;
    m_canvas->setMode(CompareMode(m_scene.mode));
    m_canvas->setMix(m_scene.mix);
    rebuildList();
    updateRange(false);
    updateEditor();
    updateTitle();
    invalidate();
    return true;
}
bool ReviewWindow::canWriteProject(const QString &path, QString &error) const {
    if (!m_packageDestination.isEmpty() || exportingPackages.contains(packageKey(path))) {
        error = "正在保存审阅包，请稍后重试。";
        return false;
    }
    if (m_tabs) {
        const QFileInfo target(path);
        for (const auto *other : m_tabs->projects()) {
            if (other != this && !other->projectPath().isEmpty() && QFileInfo(other->projectPath()) == target) {
                error = "此文件已在另一个标签打开。";
                return false;
            }
        }
    }
    return true;
}

void ReviewWindow::commitTextEdit() {
    m_canvas->finishTextEdit();
}

bool ReviewWindow::writeProject(const QString &path, QString &error) {
    commitTextEdit();
    if (!canWriteProject(path, error)) return false;
    const bool saved = isReviewPackage(path) ? saveReviewPackage(path, m_scene, error) : saveScene(path, m_scene, error);
    if (!saved) {
        qCCritical(projectLog) << "Save failed:" << path << error;
        return false;
    }
    didSaveProject(path, m_reviewRevision, m_scene.title);
    return true;
}

void ReviewWindow::didSaveProject(const QString &path, quint64 revision, const QString &savedTitle) {
    m_path = QFileInfo(path).absoluteFilePath();
    m_dirty = m_reviewRevision != revision;
    m_suggestRenamedPath = m_dirty && m_scene.title != savedTitle && !m_scene.title.isEmpty() &&
                           QFileInfo(path).completeBaseName() != reviewFileName(m_scene.title);
    updateTitle();
    m_status->setText(m_dirty ? "先前版本已保存，当前修改待保存" : "工程已保存");
}

void ReviewWindow::writePackageAsync(const QString &path, std::function<void(bool, QString)> done) {
    commitTextEdit();
    const auto key = packageKey(path);
    QString unavailable;
    if (!canWriteProject(path, unavailable)) {
        done(false, unavailable);
        return;
    }
    m_packageDestination = key;
    exportingPackages.insert(key);
    m_status->setText("正在保存审阅包…");
    // Capture a scene snapshot. Animators can keep editing while the media is
    // compressed, and those subsequent edits must remain dirty.
    const quint64 revision = m_reviewRevision;
    auto error = std::make_shared<QString>();
    auto *worker = QThread::create([path, scene = m_scene, error] {
        if (!saveReviewPackage(path, scene, *error) && error->isEmpty()) *error = "审阅包保存失败。";
    });
    worker->setParent(qApp);
    connect(worker, &QThread::finished, qApp,
            [worker, window = QPointer(this), path, key, revision, savedTitle = m_scene.title, error, done = std::move(done)] {
        exportingPackages.remove(key);
        if (window) {
            window->m_packageDestination.clear();
            if (error->isEmpty()) window->didSaveProject(path, revision, savedTitle);
            else {
                window->m_status->setText("审阅包保存失败");
                qCCritical(projectLog) << "Package save failed:" << path << *error;
            }
        }
        worker->deleteLater();
        done(error->isEmpty(), *error);
    }, Qt::QueuedConnection);
    worker->start();
}

bool ReviewWindow::saveDialog(bool as, bool package, bool waitForCommit) {
    auto path = m_path;
    if (as || path.isEmpty() || m_suggestRenamedPath) {
        auto proposed = suggestedProjectPath();
        if (package && !isReviewPackage(proposed))
            proposed = QFileInfo(proposed).absoluteDir().filePath(QFileInfo(proposed).completeBaseName() + ".frameviewpkg");
        QString selected = isReviewPackage(proposed) ? packageFilter : projectFilter;
        path = QFileDialog::getSaveFileName(this, package ? "保存审阅包" : "保存工程", proposed,
                                            package ? packageFilter : projectFilter + ";;" + packageFilter, &selected);
        if (path.isEmpty()) return false;
        if (selected == packageFilter && path.endsWith(".frameview", Qt::CaseInsensitive))
            path.chop(10);
        if (!isProjectFile(path)) path += selected == packageFilter ? ".frameviewpkg" : ".frameview";
    }
    if (isReviewPackage(path)) {
        if (!waitForCommit) {
            writePackageAsync(path, [window = QPointer(this)](bool ok, const QString &error) {
                if (!ok && window) QMessageBox::warning(window, "审阅包保存失败", error);
            });
            return true;
        }
        // The close confirmation must wait for an actual commit before discarding
        // the window. Paint and receive network uploads while the worker finishes.
        QProgressDialog progress("正在保存审阅包…", QString(), 0, 0, this);
        progress.setCancelButton(nullptr);
        progress.setWindowModality(Qt::ApplicationModal);
        progress.setMinimumDuration(0);
        QEventLoop wait;
        bool completed = false, saved = false;
        QString failure;
        writePackageAsync(path, [&](bool ok, const QString &why) {
            saved = ok;
            failure = why;
            completed = true;
            wait.quit();
        });
        if (!completed) {
            progress.show();
            wait.exec();
        }
        if (!saved) QMessageBox::warning(this, "审阅包保存失败", failure);
        return saved && !m_dirty;
    }
    QString error;
    if (writeProject(path, error))
        return true;
    QMessageBox::warning(this, "保存失败", error);
    return false;
}
bool ReviewWindow::allowReplace() {
    commitTextEdit();
    if (!m_dirty)
        return true;
    setPlayback(0);
    auto answer = QMessageBox::question(this, "保存工程", "要保存当前工程的修改吗？",
                                        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
                                        QMessageBox::Save);
    return answer == QMessageBox::Discard || (answer == QMessageBox::Save && saveDialog(false, false, true));
}
void ReviewWindow::newProject() {
    if (m_tabs) {
        m_tabs->newTab();
        return;
    }
    if (!m_packageDestination.isEmpty() || !allowReplace())
        return;
    setPlayback(0);
    stopAudio();
    m_canvas->setSources({});
    m_sources.clear();
    m_isolatedSource = -1;
    m_fitPending = false;
    m_canvas->setIsolatedSource(-1);
    m_canvas->setZoom(0);
    ++m_reviewRevision;
    m_scene = {};
    m_timeline->resetView();
    syncPlaybackSpeedControls();
    m_annotationFrame.reset();
    m_canvas->setAnnotationFrame(std::nullopt);
    m_pencilHistory.clear();
    syncAnnotationDisplay();
    syncPencilControls();
    m_editReference = false;
    m_path.clear();
    m_dirty = false;
    m_suggestRenamedPath = false;
    m_followRate = true;
    rebuildList();
    updateRange();
    updateEditor();
    updateTitle();
    invalidate();
}
void ReviewWindow::closeEvent(QCloseEvent *event) {
    if (allowReplace()) {
        setPlayback(0);
        m_timer.stop();
        event->accept();
    } else
        event->ignore();
}
void ReviewWindow::markDirty() {
    ++m_reviewRevision;
    if (!m_dirty) {
        m_dirty = true;
        updateTitle();
    }
}
void ReviewWindow::renameProject(const QString &name) {
    const QString title = name.trimmed().left(160);
    if (title.isEmpty() || title == projectName()) return;
    m_scene.title = title;
    m_suggestRenamedPath = !m_path.isEmpty() && QFileInfo(m_path).completeBaseName() != reviewFileName(title);
    markDirty();
    updateTitle();
}
QString ReviewWindow::suggestedProjectPath() const {
    const QDir directory = m_path.isEmpty() ? QDir(QSettings().value("lastFolder", QDir::homePath()).toString())
                                             : QFileInfo(m_path).absoluteDir();
    const QString suffix = isReviewPackage(m_path) ? ".frameviewpkg" : ".frameview";
    return directory.filePath(reviewFileName(projectName()) + suffix);
}
QString ReviewWindow::projectName() const {
    if (!m_scene.title.isEmpty()) return m_scene.title;
    if (!m_path.isEmpty())
        return QFileInfo(m_path).completeBaseName();
    if (!m_scene.clips.isEmpty())
        return QFileInfo(m_scene.clips.front().path).completeBaseName();
    return QStringLiteral("未命名工程");
}
void ReviewWindow::updateTitle() {
    const auto name = projectName();
    m_project->setText(name + (m_dirty ? "  •" : ""));
    setWindowTitle(name + "[*] — FrameViewer");
    if (m_tabs)
        m_tabs->refreshTitle(this);
    else
        setWindowModified(m_dirty);
}
void ReviewWindow::setIsolation(int index) {
    if ((index >= 0 && !source(index)) || index == m_isolatedSource) return;
    m_isolatedSource = index;
    m_fitPending = false;
    m_canvas->setIsolatedSource(index);
    updateEditor();
    updateRange();
    invalidate();
    syncAudio(true);
}
void ReviewWindow::fitSelection() {
    if (!source(editorIndex())) return;
    if (m_renderDirty) m_fitPending = true;
    else m_canvas->fitSelectedSource();
}
void ReviewWindow::select(int index) {
    m_canvas->clearAnnotationSelection();
    if (!source(index) || editorIndex() == index)
        return;
    m_fitPending = false;
    if (m_isolatedSource >= 0) {
        setIsolation(index);
        return;
    }
    // Editing either member of a wipe or overlay keeps the two comparison roles in place.
    if (m_canvas->tool() != ViewportTool::Scrub && m_scene.mode >= int(CompareMode::Wipe) &&
        (index == m_scene.primary || index == m_scene.reference)) {
        m_editReference = index == m_scene.reference && index != m_scene.primary;
        updateEditor();
        updateRange();
        return;
    }
    m_editReference = false;
    if (m_scene.reference == index)
        m_scene.reference = m_scene.primary;
    m_scene.primary = index;
    markDirty();
    updateEditor();
    updateRange();
    invalidate();
    syncAudio(true);
}
void ReviewWindow::setTool(ViewportTool tool) {
    if (m_canvas->tool() == tool)
        return;
    m_canvas->setTool(tool);
    m_transformTool->setChecked(tool == ViewportTool::Transform);
    m_scrubTool->setChecked(tool == ViewportTool::Scrub);
    m_pencilTool->setChecked(tool == ViewportTool::Pencil);
    updatePencilUndo();
    if (m_canvas->isVisible())
        m_canvas->setFocus(Qt::ShortcutFocusReason);
    updateEditor();
    updateRange();
}
void ReviewWindow::applyTransform(int index, const ClipTransform &transform) {
    if (!source(index))
        return;
    if (m_scene.clips[index].transform != transform) {
        m_scene.clips[index].transform = transform;
        m_canvas->setSourceTransform(index, transform);
        markDirty();
    }
    if (index == editorIndex())
        updateTransformFields();
}
void ReviewWindow::updateTransformFields() {
    QScopedValueRollback guard(m_updating, true);
    const auto &t = m_scene.clips[editorIndex()].transform;
    m_transformX->setValue(t.translation.x() * 100.);
    m_transformY->setValue(t.translation.y() * 100.);
    m_rotation->setValue(t.rotation);
    m_scale->setValue(t.scale * 100.);
    m_resetTransform->setEnabled(t != ClipTransform{});
}
void ReviewWindow::removeSelected() {
    removeClip(editorIndex());
}
bool ReviewWindow::removeClip(int index) {
    if (!source(index))
        return false;
    setPlayback(0);
    stopAudio();
    m_sources.erase(m_sources.begin() + index);
    m_scene.clips.removeAt(index);
    if (index <= m_isolatedSource) {
        m_isolatedSource = index == m_isolatedSource ? -1 : m_isolatedSource - 1;
        m_canvas->setIsolatedSource(m_isolatedSource);
    }
    m_fitPending = false;
    if (index < m_scene.primary)
        --m_scene.primary;
    else if (index == m_scene.primary)
        m_scene.primary = qMin(index, qMax(0, int(m_sources.size()) - 1));
    if (index == m_scene.reference)
        m_editReference = false;
    m_scene.reference = qMax(0, m_scene.reference - (m_scene.reference >= index));
    if (m_scene.reference == m_scene.primary && m_sources.size() > 1)
        m_scene.reference = m_scene.primary ? 0 : 1;
    if (m_sources.empty()) {
        m_followRate = true;
        m_scene.timelineStart = 0;
    }
    m_canvas->setSources({});
    markDirty();
    rebuildList();
    updateRange();
    updateEditor();
    invalidate();
    return true;
}
void ReviewWindow::relink() {
    const int index = editorIndex();
    if (!source(index))
        return;
    auto path = QFileDialog::getOpenFileName(
        this, "重新定位素材", QFileInfo(m_scene.clips[m_scene.primary].path).absolutePath(), videoFilter);
    if (path.isEmpty())
        return;
    replaceMedia(index, path);
}
void ReviewWindow::replaceMedia(int index, const QString &path) {
    setPlayback(0);
    if (m_player && m_audioPath == m_scene.clips[index].path) {
        m_player->setSource({});
        m_audioPath.clear();
    }
    auto &clip = m_scene.clips[index];
    const auto absolutePath = QFileInfo(path).absoluteFilePath();
    if (clip.path != absolutePath) {
        clip.path = absolutePath;
        markDirty();
    } else {
        ++m_reviewRevision;
    }
    m_sources[index] = {openSource(clip.path), {}};
    rebuildList();
    updateRange();
    updateEditor();
    invalidate();
}
void ReviewWindow::rebuildList() {
    QScopedValueRollback guard(m_updating, true);
    m_list->clear();
    m_trackCount->setText(QString::number(m_sources.size()));
    for (int i = 0; i < int(m_sources.size()); ++i) {
        auto &s = m_sources[i];
        QFileInfo file(m_scene.clips[i].path);
        auto *item = new QListWidgetItem(m_list);
        item->setSizeHint(QSize(230, 45));
        item->setToolTip(file.absoluteFilePath());
        auto *w = new QWidget;
        w->setAttribute(Qt::WA_TransparentForMouseEvents);
        auto *row = new QHBoxLayout(w);
        row->setContentsMargins(10, 2, 8, 2);
        row->setSpacing(9);
        auto *badge = new QLabel(sourceTag(i));
        badge->setAlignment(Qt::AlignCenter);
        badge->setFixedSize(24, 24);
        const auto &track = theme::tracks[i % theme::tracks.size()];
        badge->setStyleSheet(QString("border-radius:4px;color:%1;background:%2;font-weight:600;")
                                 .arg(track.ink.name(), track.wash.name()));
        row->addWidget(badge);
        auto *labels = new QVBoxLayout;
        labels->setSpacing(0);
        auto *name = new QLabel;
        name->setTextFormat(Qt::PlainText);
        name->setText(name->fontMetrics().elidedText(file.fileName(), Qt::ElideMiddle, 202));
        labels->addWidget(name);
        auto *meta = new QLabel;
        meta->setProperty("role", "mono");
        meta->setText(s.info.ready ? QString("%1 × %2   ·   %3")
                                         .arg(s.info.width)
                                         .arg(s.info.height)
                                         .arg(s.info.stillImage ? QStringLiteral("静态图片") : fpsText(s.info.fps) + " fps")
                      : s.info.error.isEmpty() ? "正在建立帧索引…"
                                               : "素材不可用");
        labels->addWidget(meta);
        row->addLayout(labels, 1);
        m_list->setItemWidget(item, w);
    }
    m_list->setMaximumHeight(qBound(45, int(m_sources.size()) * 45 + 3, 181));
    m_list->setCurrentRow(editorIndex());
    m_stack->setCurrentIndex(m_sources.empty() ? 0 : 1);
    updateTitle();
}
int ReviewWindow::outPoint(int index) const {
    const auto &info = m_sources[index].info;
    const int out = m_scene.clips[index].out;
    if (out < 0)
        return info.frameCount - 1;
    return info.indexComplete ? std::min(out, info.frameCount - 1) : out;
}
double ReviewWindow::clipStartSeconds(int index) const {
    return m_sources[index].media->timeAtFrame(m_scene.clips[index].in);
}
double ReviewWindow::sourceSeconds(int index, int frame) const {
    const auto &c = m_scene.clips[index];
    return clipStartSeconds(index) + c.phaseSeconds + (double(frame) - c.offset) / m_scene.fps;
}
double ReviewWindow::lastClipTick(int index, const ClipSettings &c, double rate) const {
    const auto &s = m_sources[index];
    if (!s.info.ready)
        return c.offset - 1;
    double start = s.media->timeAtFrame(c.in);
    double end = s.info.durationSeconds;
    const double nominal = s.info.fps > 0 ? s.info.fps : rate;
    // Estimates only size the timeline. Presentation and edits use decoded PTS.
    if (!std::isfinite(start))
        start = c.in / nominal;
    if (c.out >= 0 && c.out < INT_MAX &&
        (!s.info.indexComplete || c.out < s.info.frameCount - 1)) {
        double afterOut = s.media->timeAtFrame(c.out + 1);
        if (!std::isfinite(afterOut))
            afterOut = (double(c.out) + 1) / nominal;
        end = std::min(end, afterOut);
    }
    const double ticks = (end - start - c.phaseSeconds) * rate;
    const double count = std::ceil(snapTick(ticks, end * rate));
    return c.offset + std::max(0., count) - 1.;
}
int ReviewWindow::endFrame(int index) const {
    return boundedFrame(lastClipTick(index, m_scene.clips[index], m_scene.fps));
}
int ReviewWindow::sourceFrame(int index, int frame) const {
    const auto &s = m_sources[index];
    const auto &c = m_scene.clips[index];
    if (s.info.stillImage) return 0;
    if (!s.info.ready || frame < c.offset || frame > endFrame(index))
        return -1;
    const double seconds = sourceSeconds(index, frame);
    if (!std::isfinite(seconds))
        return -1;
    const int ordinal = s.media->frameAtTime(seconds);
    if (ordinal < 0)
        return -1;
    return s.info.indexComplete ? std::clamp(ordinal, c.in, outPoint(index)) : ordinal;
}
int ReviewWindow::displayFrame(int index, int frame) const {
    const auto &clip = m_scene.clips[index];
    if (m_sources[index].info.ready && frame < clip.offset)
        return clip.in;
    return sourceFrame(index, frame);
}
void ReviewWindow::updateSourceFrameLabel(int index) {
    if (m_sources[index].info.stillImage) {
        m_srcFrame->setText("静态图片   ·   全时间线保持");
        return;
    }
    const int frame = displayFrame(index, m_scene.frame);
    if (frame < 0 && !m_sources[index].info.indexComplete && m_scene.frame >= m_scene.clips[index].offset &&
        m_scene.frame <= endFrame(index))
        m_srcFrame->setText("正在确认源帧号…");
    else if (frame < 0)
        m_srcFrame->setText("当前播放头在素材范围外");
    else if (m_scene.frame < m_scene.clips[index].offset)
        m_srcFrame->setText(QString("入点定格   ·   素材帧 %1").arg(frame));
    else
        m_srcFrame->setText(QString("当前素材帧   %1").arg(frame));
}
void ReviewWindow::updateRange(bool clamp) {
    m_first = m_scene.timelineStart;
    m_last = 0;
    QVector<Lane> lanes;
    bool loading = false;
    for (int i = 0; i < int(m_sources.size()); ++i) {
        auto &s = m_sources[i];
        int start = m_scene.clips[i].offset, end = endFrame(i);
        if (s.info.ready && !s.info.stillImage) {
            m_first = std::min(m_first, start);
            m_last = std::max(m_last, end);
        }
        if (!s.info.indexComplete && s.info.error.isEmpty())
            loading = true;
        lanes.append({start, end});
    }
    for (int i = 0; i < int(m_sources.size()); ++i)
        if (m_sources[i].info.stillImage) lanes[i] = {m_first, m_last};
    if (clamp && !loading)
        m_scene.frame = qBound(m_first, m_scene.frame, m_last);
    m_timeline->setExtent(m_first, m_last, lanes, editorIndex());
    m_timeline->setFrame(m_scene.frame);
    QScopedValueRollback guard(m_updating, true);
    const int first = std::min(m_first, m_scene.frame), last = std::max(m_last, m_scene.frame);
    if (first != m_frame->minimum() || last != m_frame->maximum())
        m_frame->setRange(first, last);
    if (m_frame->value() != m_scene.frame)
        m_frame->setValue(m_scene.frame);
    syncTimeDisplay();
    m_cacheVersions.clear();
    m_statTime = -1000;
}
std::pair<int, int> ReviewWindow::playbackRange() const {
    auto [start, end] = m_timeline->focusRange();
    if (m_playbackBeforePan) {
        start = std::max(m_first, m_playbackBeforePan->first);
        end = std::min(m_last, m_playbackBeforePan->second);
    }
    if (!m_scene.overlapOnly)
        return {start, end};
    for (int i : visibleIndices()) {
        if (!m_sources[i].info.ready)
            return {0, -1};
        if (m_sources[i].info.stillImage) continue;
        start = std::max(start, m_scene.clips[i].offset);
        end = std::min(end, endFrame(i));
    }
    return {start, end};
}
void ReviewWindow::setOverlap(bool enabled) {
    if (enabled == m_scene.overlapOnly)
        return;
    setPlayback(0);
    m_scene.overlapOnly = enabled;
    markDirty();
    updateRange();
    updateEditor();
    invalidate();
}
void ReviewWindow::setRate(double rate) {
    commitTextEdit();
    if (!isValidProjectRate(rate))
        return;
    m_followRate = false;
    if (rate == m_scene.fps)
        return;
    const double scale = rate / m_scene.fps;
    const auto focus = m_timeline->focusRange();
    const bool focused = focus.first != m_first || focus.last != m_last;
    const double frame = std::round(m_scene.frame * scale);
    const double timelineStart = std::floor(snapTick(m_scene.timelineStart * scale));
    auto reportRangeError = [this, rate] {
        const auto message = QString("无法切换到 %1 fps，换算后的帧号超出工程范围。").arg(fpsText(rate));
        updateEditor();
        m_status->setText(message);
        qCWarning(projectLog) << message;
    };
    const auto &marks = m_scene.annotations.frames;
    if (std::abs(frame) > 1000000000. || timelineStart < -100000000. ||
        (!marks.isEmpty() && (std::abs(std::round(marks.firstKey() * scale)) > 1000000000. ||
                              std::abs(std::round(marks.lastKey() * scale)) > 1000000000.))) {
        reportRangeError();
        return;
    }
    auto clips = m_scene.clips;
    for (int i = 0; i < clips.size(); ++i) {
        auto &c = clips[i];
        // Keep the sub-frame phase separate from the potentially very large timeline origin.
        const double nearbyTick = std::round(c.offset * scale);
        const double product = c.offset * rate;
        // Remainder of offset * rate / oldRate around nearbyTick, including the product's rounding error.
        const double remainder = (std::fma(-nearbyTick, m_scene.fps, product) +
                                  std::fma(double(c.offset), rate, -product)) / m_scene.fps;
        const double start = std::fma(-c.phaseSeconds, rate, snapTick(remainder, nearbyTick));
        const double first = std::ceil(snapTick(start));
        const double offset = nearbyTick + first;
        if (std::abs(offset) > 100000000.) {
            reportRangeError();
            return;
        }
        c.offset = int(offset);
        c.phaseSeconds = qBound(0., (first - start) / rate, std::nextafter(1. / rate, 0.));
        if (lastClipTick(i, c, rate) > 1000000000.) {
            reportRangeError();
            return;
        }
    }
    auto speed = m_scene.playbackSpeed;
    if (!speed.retime(m_scene.fps, rate)) {
        reportRangeError();
        return;
    }
    setPlayback(0);
    m_scene.clips = std::move(clips);
    m_scene.playbackSpeed = std::move(speed);
    m_timeline->clearSpeedSelection();
    syncPlaybackSpeedControls();
    m_scene.annotations.retime(m_scene.fps, rate);
    m_canvas->setAnnotationFrame(std::nullopt);
    m_annotationFrame.reset();
    // Retiming can merge frames and change the indices stored in undo entries.
    m_pencilHistory.clear();
    syncAnnotationDisplay();
    m_scene.frame = int(frame);
    m_scene.timelineStart = int(timelineStart);
    m_scene.fps = rate;
    markDirty();
    updateRange();
    if (focused) {
        // Convert the half-open time interval, then restore inclusive frame bounds.
        const int first = boundedFrame(std::ceil(snapTick(focus.first * scale)));
        const int last = boundedFrame(std::ceil(snapTick((double(focus.last) + 1.) * scale)) - 1.);
        m_timeline->setFocusRange(first, std::max(first, last));
    }
    updateEditor();
    invalidate();
}
FrameCacheLimits ReviewWindow::savedCacheLimits() {
    QSettings settings;
    const auto previous = settings.value("cacheGiB", 2).toLongLong();
    const qint64 defaultMiB = (previous >= 1 && previous <= 32 ? previous : 2) * 1024;
    const auto bytes = [&](const char *key) {
        const auto mib = settings.value(key, defaultMiB).toLongLong();
        return (mib >= 1 && mib <= 1048576 ? mib : defaultMiB) << 20;
    };
    FrameCacheLimits limits;
    limits.applicationBytes = bytes("cache/applicationMiB");
    limits.projectBytes = bytes("cache/projectMiB");
    limits.fileBytes = bytes("cache/fileMiB");
    limits.beforePercent = qBound(1, settings.value("cache/beforePercent", 33).toInt(), 99);
    return limits;
}
void ReviewWindow::setCacheLimits(const FrameCacheLimits &limits) {
    m_cachePool->setLimits(limits);
    QSettings settings;
    settings.setValue("cache/applicationMiB", limits.applicationBytes >> 20);
    settings.setValue("cache/projectMiB", limits.projectBytes >> 20);
    settings.setValue("cache/fileMiB", limits.fileBytes >> 20);
    settings.setValue("cache/beforePercent", limits.beforePercent);
    updateCacheDisplay();
}
std::unique_ptr<VideoSource> ReviewWindow::openSource(const QString &path) {
    return std::make_unique<VideoSource>(path, m_cachePool->open(cacheProjectId(), path));
}
void ReviewWindow::setMode(CompareMode mode) {
    if (m_isolatedSource >= 0) setIsolation(-1);
    if (int(mode) == m_scene.mode)
        return;
    if (m_editReference && mode < CompareMode::Wipe) {
        std::swap(m_scene.primary, m_scene.reference);
        m_editReference = false;
    }
    m_scene.mode = int(mode);
    markDirty();
    updateRange();
    updateEditor();
    invalidate();
}
void ReviewWindow::updateEditor() {
    QScopedValueRollback guard(m_updating, true);
    const int index = editorIndex();
    m_list->setCurrentRow(index);
    bool exists = source(index) != nullptr;
    m_remove->setEnabled(exists);
    m_isolate->setEnabled(exists);
    m_isolate->setChecked(m_isolatedSource >= 0);
    m_isolate->setText(m_isolatedSource >= 0 ? "退出独显" : "独显");
    m_fitSource->setEnabled(exists);

    m_inspector->setVisible(exists);
    m_modes[m_scene.mode]->setChecked(true);
    m_canvas->setMode(CompareMode(m_scene.mode));
    m_canvas->setMix(m_scene.mix);
    m_canvas->setSelectedSource(exists ? index : -1);
    syncTransformTools();
    bool pair = m_scene.mode >= 2 && m_sources.size() >= 2;
    m_pairPanel->setVisible(pair && m_isolatedSource < 0);
    m_reference->clear();
    if (pair)
        for (int i = 0; i < int(m_sources.size()); i++)
            if (i != m_scene.primary) {
                m_reference->addItem(sourceTag(i) + "   " + QFileInfo(m_scene.clips[i].path).fileName(), i);
                if (m_scene.reference == i)
                    m_reference->setCurrentIndex(m_reference->count() - 1);
            }
    m_mix->setValue(qRound(m_scene.mix * 100));
    m_mixText->setText(QString::number(m_mix->value()) + "%");
    m_loop->setChecked(m_scene.loop);
    m_sound->setChecked(m_scene.sound);
    m_sound->setIcon(icon(m_scene.sound ? Glyph::Sound : Glyph::Mute));
    bool hasAudio = exists && m_sources[m_isolatedSource >= 0 ? m_isolatedSource : m_scene.primary].info.hasAudio;
    m_sound->setToolTip(hasAudio ? "播放当前监看的主素材音频" : "当前监看的主素材没有音轨");
    m_sound->setEnabled(hasAudio);
    m_loop->setEnabled(exists);
    m_play->setIcon(icon(m_direction ? Glyph::Pause : Glyph::Play, theme::white));
    auto addRate = [this](double rate) {
        if (isValidProjectRate(rate) && m_fps->findData(rate) < 0)
            m_fps->insertItem(m_fps->count() - 1,
                              QString::number(rate, 'g', QLocale::FloatingPointShortest) + " fps", rate);
    };
    for (const auto &s : m_sources) {
        if (s.info.ready) addRate(s.info.fps);
    }
    addRate(m_scene.fps);
    m_fps->setCurrentIndex(m_fps->findData(m_scene.fps));
    m_fps->setToolTip(QString("工程帧率 %1 fps，每步 %2 ms。各路素材按同一时刻的显示时间戳取帧。")
                          .arg(fpsText(m_scene.fps), QString::number(1000. / m_scene.fps, 'g', 8)));
    m_scope->setChecked(m_scene.overlapOnly);
    m_overlapAction->setChecked(m_scene.overlapOnly);
    if (!exists)
        return;
    updateTransformFields();
    const auto &s = m_sources[index];
    const auto &c = m_scene.clips[index];
    m_sizing->setVisible(s.info.ready);
    m_timingEdit->setVisible(!s.info.stillImage);
    m_errorPanel->setVisible(!s.info.error.isEmpty());
    m_error->setText(s.info.error);
    m_spec->setText(s.info.stillImage ? QString("%1   ·   静态图片").arg(s.info.codec.toUpper())
                 : s.info.ready ? QString(s.info.indexComplete ? "%1   ·   %2 帧   ·   %3 s" : "%1   ·   约 %2 帧   ·   %3 s")
                                       .arg(s.info.codec.toUpper())
                                       .arg(s.info.frameCount)
                                       .arg(s.info.durationSeconds, 0, 'f', 2)
                                 : "");
    if (!s.info.ready) {
        m_srcFrame->clear();
        return;
    }
    m_in->setRange(0, std::max(c.in, outPoint(index)));
    m_in->setValue(c.in);
    m_out->setRange(c.in, std::max({c.in, c.out, s.info.frameCount - 1}));
    m_out->setValue(outPoint(index));
    const bool relative = m_offsetMode->currentIndex() == 0;
    m_offset->setRange(relative ? 0 : -100000000, relative ? 100000000 - m_first : 100000000);
    m_offset->setValue(relative ? c.offset - m_first : c.offset);
    m_offset->setAccessibleName(m_offsetMode->currentText());
    m_offset->setToolTip(QString("时间线起点 %1，素材从工程帧 %2 开始播放。起播前显示入点帧，音频静音。")
                             .arg(m_first).arg(c.offset));
    updateSourceFrameLabel(index);
    m_anchor->setRange(c.in, outPoint(index));
    int f = sourceFrame(index, m_scene.frame);
    m_anchor->setValue(f < 0 ? c.in : f);
    int values[] = {c.crop.left(), c.crop.top(), c.crop.right(), c.crop.bottom()};
    for (int i = 0; i < 4; i++) {
        m_crop[i]->setRange(0, (i % 2 ? s.info.height : s.info.width) - values[(i + 2) % 4] - 1);
        m_crop[i]->setValue(values[i]);
    }
}
void ReviewWindow::editClip(int field) {
    int i = editorIndex();
    if (!source(i) || !m_sources[i].info.ready)
        return;
    setPlayback(0);
    auto &c = m_scene.clips[i];
    if (field == 0) {
        c.in = m_in->value();
        c.phaseSeconds = 0.;
    }
    if (field == 1)
        c.out = m_out->value();
    if (field >= 3)
        c.crop = QMargins(m_crop[0]->value(), m_crop[1]->value(), m_crop[2]->value(), m_crop[3]->value());
    markDirty();
    updateRange();
    updateEditor();
    invalidate();
}
void ReviewWindow::setClipStart(int frame, bool preserveTimelineStart) {
    const int index = editorIndex();
    if (!source(index) || !m_sources[index].info.ready || m_sources[index].info.stillImage)
        return;
    frame = qBound(-100000000, frame, 100000000);
    auto &clip = m_scene.clips[index];
    if (clip.offset == frame)
        return;
    setPlayback(0);
    if (preserveTimelineStart && clip.offset == m_first && frame > m_first)
        m_scene.timelineStart = m_first;
    clip.offset = frame;
    markDirty();
    updateRange();
    updateEditor();
    invalidate();
}
void ReviewWindow::nudgeClip(int frames) {
    const int index = editorIndex();
    if (source(index))
        setClipStart(m_scene.clips[index].offset + frames, m_offsetMode->currentIndex() == 0);
}
void ReviewWindow::trimAtPlayhead(bool inPoint) {
    const int index = editorIndex();
    if (!source(index) || m_sources[index].info.stillImage)
        return;
    const int ordinal = sourceFrame(index, m_scene.frame);
    if (ordinal < 0) {
        if (m_sources[index].info.ready && !m_sources[index].info.indexComplete &&
            m_scene.frame >= m_scene.clips[index].offset && m_scene.frame <= endFrame(index))
            m_status->setText("正在确认这一帧的源帧号，暂时无法设置入点或出点");
        return;
    }
    setPlayback(0);
    auto &clip = m_scene.clips[index];
    if (inPoint) {
        auto &media = *m_sources[index].media;
        const double sourceTime = media.timeAtFrame(clip.in) + clip.phaseSeconds +
                                  (double(m_scene.frame) - clip.offset) / m_scene.fps;
        const double elapsed = qMax(0., sourceTime - media.timeAtFrame(ordinal));
        // The playhead can sit several project ticks into a slow source frame.
        const double ticks = std::floor(snapTick(elapsed * m_scene.fps, sourceTime * m_scene.fps));
        clip.offset = boundedFrame(m_scene.frame - ticks);
        clip.phaseSeconds = qBound(0., elapsed - ticks / m_scene.fps, std::nextafter(1. / m_scene.fps, 0.));
        clip.in = ordinal;
    } else
        clip.out = ordinal;
    markDirty();
    updateRange();
    updateEditor();
    invalidate();
}
void ReviewWindow::applyAnchor() {
    int i = editorIndex();
    if (!source(i) || !m_sources[i].info.ready)
        return;
    setPlayback(0);
    auto &clip = m_scene.clips[i];
    auto &s = m_sources[i];
    const double anchorTime = s.media->timeAtFrame(m_anchor->value());
    const double dt = anchorTime - s.media->timeAtFrame(clip.in);
    if (!std::isfinite(dt)) {
        m_status->setText("正在确认对应的源时间，暂时无法设置同步锚点");
        return;
    }
    const auto whole = std::floor(snapTick(dt * m_scene.fps, anchorTime * m_scene.fps));
    clip.offset = qBound(-100000000, boundedFrame(m_scene.frame - whole), 100000000);
    clip.phaseSeconds = qBound(0., dt - whole / m_scene.fps, std::nextafter(1. / m_scene.fps, 0.));
    markDirty();
    updateRange();
    updateEditor();
    invalidate();
}
} // namespace fv
