#pragma once
#include "DisplayWindow.h"
#include "Scene.h"
#include "media/VideoSource.h"
#include "media/FrameCache.h"
#include "view/VideoCanvas.h"
#include <QElapsedTimer>
#include <QHash>
#include <QTimer>
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QAudioOutput;
class QButtonGroup;
class QMediaPlayer;
class QComboBox;
class QCheckBox;
class QSpinBox;
class QDoubleSpinBox;
class QPushButton;
class QLabel;
class QListWidget;
class QStackedWidget;
class QSlider;
class QMenu;
class QAction;

namespace fv {
class Timeline;
class ProjectTabs;
class ReviewWindow final : public DisplayWindow {
  public:
    explicit ReviewWindow(QWidget *parent = nullptr, ProjectTabs *tabs = nullptr);
    QString projectName() const;
    void renameProject(const QString &name);
    QString suggestedProjectPath() const;
    void prepareCaptureLayout();
    const QString &projectPath() const { return m_path; }
    bool isDirty() const { return m_dirty; }
    void openPaths(const QStringList &paths);
    void addMedia(const QStringList &paths);
    bool removeClip(int index);
    bool addAnnotation(const QString &tool, const QJsonObject &args, QString &error);
    bool openProject(const QString &path, QString &error);
    bool writeProject(const QString &path, QString &error);
    void commitTextEdit();
    void seek(int frame);
    void setMode(CompareMode mode);
    int presentedFrame() const { return m_presented; }
    int currentFrame() const { return m_scene.frame; }
    const Scene &scene() const { return m_scene; }
    const VideoSource *source(int index) const;
    int lastFrame() const { return m_last; }
    void setPlayback(int direction);

  protected:
    bool eventFilter(QObject *object, QEvent *event) override;
    void closeEvent(QCloseEvent *) override;

  private:
    friend class ReviewControl;
    friend class ProjectTabs;
    ProjectTabs *m_tabs{};
    QList<QMenu *> m_projectMenus;
    struct Source {
        std::unique_ptr<VideoSource> media;
        VideoInfo info;
    };
    Scene m_scene;
    quint64 m_reviewRevision = 0;
    std::vector<Source> m_sources;
    QString m_path;
    bool m_suggestRenamedPath = false;
    bool m_dirty = false, m_followRate = true, m_updating = false, m_renderDirty = true;
    bool m_editReference = false;
    int m_isolatedSource = -1; // Per-tab viewing state, independent of the saved comparison.
    bool m_fitPending = false;
    int m_scrubStartFrame = 0;
    int m_first = 0, m_last = 0, m_presented = -1, m_direction = 0, m_hint = 0;
    std::optional<std::pair<int, int>> m_playbackBeforePan;
    std::optional<int> m_annotationFrame;
    struct PencilEdit {
        qsizetype index;
        std::optional<PencilMark> erased;
        // One inverse edit per gesture, even when multiple marks moved.
        QVector<std::pair<int, PencilMark>> originals;
    };
    QHash<int, QVector<PencilEdit>> m_pencilHistory;
    std::shared_ptr<FrameCachePool> m_cachePool;
    QVector<quint64> m_cacheVersions;
    quint64 cacheProjectId() const { return quint64(quintptr(this)); }
    double m_next = 0;
    QElapsedTimer m_clock;
    qint64 m_statTime = -1000, m_audioCheck = -1000, m_indexUiTime = -1000;
    QTimer m_timer;
    VideoCanvas *m_canvas{};
    Timeline *m_timeline{};
    QStackedWidget *m_stack{}, *m_inspectorPages{};
    QWidget *m_inspector{}, *m_pairPanel{}, *m_sizing{}, *m_errorPanel{};
    QWidget *m_timingEdit{};
    QLabel *m_project{}, *m_trackCount{}, *m_spec{}, *m_srcFrame{}, *m_status{}, *m_cache{}, *m_range{},
        *m_mixText{}, *m_error{};
    QListWidget *m_list{};
    QComboBox *m_reference{}, *m_fps{}, *m_speed{};
    QSpinBox *m_frame{}, *m_in{}, *m_out{}, *m_offset{}, *m_anchor{};
    QSpinBox *m_focusFirst{}, *m_focusLast{};
    QPushButton *m_resetFocus{};
    QComboBox *m_offsetMode{};
    QButtonGroup *m_pencilTools{};
    std::array<QSpinBox *, 4> m_crop{};
    std::array<QPushButton *, 4> m_modes{};
    QPushButton *m_frameUnit{}, *m_play{}, *m_reverse{}, *m_loop{}, *m_sound{}, *m_remove{};
    QPushButton *m_isolate{}, *m_fitSource{};
    QWidget *m_manipulators{};
    std::array<QPushButton *, 4> m_transformHandles{};
    std::array<QPushButton *, 2> m_markHandles{};
    void syncTransformTools();
    QPushButton *m_scrubTool{}, *m_transformTool{}, *m_pencilTool{}, *m_resetTransform{};
    QPushButton *m_pencilColor{}, *m_pencilUndo{}, *m_viewportPencilUndo{};
    QDoubleSpinBox *m_pencilWidth{}, *m_markerWidth{}, *m_fontSize{};
    QCheckBox *m_ghosting{};
    QSpinBox *m_ghostBefore{}, *m_ghostAfter{};
    QComboBox *m_ghostStyle{};
    QAction *m_pencilUndoAction{};
    QDoubleSpinBox *m_transformX{}, *m_transformY{}, *m_rotation{}, *m_scale{};
    QSlider *m_mix{};
    QMenu *m_fileMenu{};
    QAction *m_overlapAction{};
    QPushButton *m_scope{};
    QMediaPlayer *m_player{};
    QAudioOutput *m_audio{};
    QString m_audioPath;
    bool m_audioNeedsSeek = false;
    bool m_waitingForPlaybackFrame = false;
    double m_requestedAudioRate = 1.0;
    void buildUi();
    void buildMenus();
    void showAbout();
    void openDialog();
    void handleFileDrag(QDropEvent *event);
    void projectDialog();
    bool saveDialog(bool as = false, bool package = false, bool waitForCommit = false);
    void writePackageAsync(const QString &path, std::function<void(bool, QString)> done);
    bool canWriteProject(const QString &path, QString &error) const;
    void didSaveProject(const QString &path, quint64 revision, const QString &savedTitle);
    QString m_packageDestination;
    bool allowReplace();
    void newProject();
    void select(int index);
    int editorIndex() const { return m_isolatedSource >= 0 ? m_isolatedSource : (m_editReference ? m_scene.reference : m_scene.primary); }
    void setIsolation(int index);
    void fitSelection();
    void setTool(ViewportTool tool);
    void selectPencil();
    QWidget *buildPencilInspector();
    void syncPencilControls();
    void syncAnnotationDisplay();
    void appendAnnotation(int frame, const QSizeF &reference, PencilMark mark);
    void eraseAnnotation(int frame, int index);
    void transformAnnotations(int frame, const QVector<int> &indices, const PencilMarks &replacements);
    void updatePencilUndo();
    void undoAnnotation();
    void updateTransformFields();
    void applyTransform(int index, const ClipTransform &transform);
    void removeSelected();
    void relink();
    void replaceMedia(int index, const QString &path);
    void markDirty();
    void updateTitle();
    void rebuildList();
    void updateEditor();
    void updateRange(bool clamp = true);
    void setRate(double rate);
    void setPlaybackSpeed(const PlaybackSpeed &speed);
    void syncPlaybackSpeedControls();
    void showRangeSpeedMenu(int first, int last, QPoint globalPos);
    void customRateDialog();
    std::pair<int, int> playbackRange() const;
    void setOverlap(bool enabled);
    static FrameCacheLimits savedCacheLimits();
    void setCacheLimits(const FrameCacheLimits &limits);
    void showCacheSettings();
    void syncTimeDisplay();
    void syncFocusControls();
    void seekInFocus(int frame);
    void updateCacheDisplay();
    double clipStartSeconds(int index) const;
    double sourceSeconds(int index, int frame) const;
    std::unique_ptr<VideoSource> openSource(const QString &path);
    void editClip(int field);
    void setClipStart(int frame, bool preserveTimelineStart);
    void nudgeClip(int frames);
    void trimAtPlayhead(bool inPoint);
    void applyAnchor();
    void pump();
    void schedule();
    void setPosition(int frame);
    bool updatePlayback(int direction);
    void syncAudio(bool force);
    void stopAudio();
    bool updateMetadata();
    bool present();
    void invalidate();
    QVector<int> layoutIndices() const;
    QVector<int> visibleIndices() const;
    int sourceFrame(int index, int frame) const;
    int displayFrame(int index, int frame) const;
    void updateSourceFrameLabel(int index);
    double lastClipTick(int index, const ClipSettings &clip, double rate) const;
    int endFrame(int index) const;
    int outPoint(int index) const;
};
} // namespace fv
