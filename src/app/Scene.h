#pragma once

#include "Annotations.h"
#include "ClipTransform.h"

#include <QJsonObject>
#include <QMargins>
#include <QString>
#include <QVector>

namespace fv {

struct ClipSettings {
    QString path;
    int in = 0;
    int out = -1;   // Inclusive source frame; -1 follows the last available frame.
    int offset = 0; // Project frame at which the source in-point appears.
    QMargins crop;
    double phaseSeconds = 0; // Source time between the in-point and the first project tick.
    ClipTransform transform;
};

struct SpeedRange {
    int first;
    int last; // Both endpoints are project frames, inclusive.
    double rate;
    bool operator==(const SpeedRange &) const = default;
};

struct PlaybackSpeed {
    static constexpr double minRate = 0.1, maxRate = 8.;
    static constexpr int maxRanges = 4096;
    double global = 1.;
    QVector<SpeedRange> ranges;

    bool operator==(const PlaybackSpeed &) const = default;
    bool isValid() const;
    double effectiveAt(int frame) const;
    int nextBoundary(int frame, int direction, int limit) const;
    QJsonObject toJson() const;
    bool retime(double oldFps, double newFps);
};

struct Scene {
    static constexpr int maxNoteLength = 4096;
    QString title;
    QJsonObject metadata;
    QString note() const { return metadata.value("note").toString(); }
    QVector<ClipSettings> clips;
    Annotations annotations;
    PlaybackSpeed playbackSpeed;
    double fps = 24.0;
    int frame = 0;
    int primary = 0;
    int reference = 1;
    int mode = 1;
    double mix = 0.5;
    bool loop = true;
    bool sound = true;
    bool overlapOnly = false;
    // Preserve the visible origin when a relative offset moves the earliest clip.
    int timelineStart = 0;
};

bool readSceneDocument(const QJsonObject &object, const QString &path, Scene &scene, QString &error);
bool loadScene(const QString &path, Scene &scene, QString &error);
bool isValidProjectRate(double fps);
bool isValidPlaybackSpeed(double speed);
double snapTick(double tick, double magnitude = 0.);
bool saveScene(const QString &path, const Scene &scene, QString &error);
QString sourceTag(int index);

} // namespace fv
