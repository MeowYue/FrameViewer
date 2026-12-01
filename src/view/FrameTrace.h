#pragma once

#include <QString>

namespace fv {

struct CanvasSource;

struct PaintStamp {
    quint64 revision = 0;
    int projectFrame = 0;
    int direction = 0;
};

// All callers run on the UI thread. Each canvas has an id within the process trace.
class FrameTrace {
public:
    FrameTrace();
    bool enabled() const { return canvasId != 0; }
    void record(const char *stage, PaintStamp stamp, const CanvasSource *source = nullptr,
                const QString &detail = {}) const;
private:
    int canvasId = 0;
};

} // namespace fv
