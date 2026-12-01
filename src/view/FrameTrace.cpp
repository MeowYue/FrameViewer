#include "FrameTrace.h"
#include "VideoCanvas.h"
#include "media/VideoSource.h"

#include <QDebug>
#include <QElapsedTimer>
#include <QFile>
#include <QStringList>

namespace fv {
namespace {
struct TraceFile {
    QFile file;
    QElapsedTimer clock;
    qint64 flushedAt = 0;
    int nextCanvas = 1;

    TraceFile() {
        const QString path = qEnvironmentVariable("FRAMEVIEWER_FRAME_TRACE");
        if (path.isEmpty()) return;
        file.setFileName(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            qWarning() << "Cannot create frame trace:" << file.errorString();
            return;
        }
        clock.start();
        file.write("elapsed_us,canvas,stage,revision,project_frame,direction,clip,mapped_frame,decoded_frame,pts,pixel_sample,detail\n");
    }
};

TraceFile &traceFile() {
    static TraceFile trace;
    return trace;
}

// FNV-1a of a 24 x 16 grid of cell-center luma bytes (red for RGBA). A cheap
// cross-run comparison on the decoder output; different frames can look identical.
QString samplePixels(const VideoFrame &frame) {
    if (!frame.data[0] || !frame.width || !frame.height) return {};
    quint32 hash = 2166136261u;
    const int pixelStride = frame.layout == PixelLayout::Rgba ? 4 : 1;
    for (int row = 0; row < 16; ++row) {
        const int y = int(qint64(2 * row + 1) * frame.height / 32);
        const auto *line = frame.data[0] + qint64(y) * frame.stride[0];
        for (int col = 0; col < 24; ++col) {
            const int x = int(qint64(2 * col + 1) * frame.width / 48);
            hash = (hash ^ line[qint64(x) * pixelStride]) * 16777619u;
        }
    }
    return QString::number(hash, 16).rightJustified(8, '0');
}
} // namespace

FrameTrace::FrameTrace() {
    auto &sink = traceFile();
    if (sink.file.isOpen()) {
        canvasId = sink.nextCanvas++;
        record("session", {}, nullptr, QString("FrameViewer %1 / Qt %2")
               .arg(QStringLiteral(FRAMEVIEWER_VERSION), qVersion()));
    }
}

void FrameTrace::record(const char *stage, PaintStamp stamp, const CanvasSource *source,
                        const QString &detail) const {
    if (!enabled()) return;
    auto &sink = traceFile();
    if (!sink.file.isOpen()) return;
    const qint64 us = sink.clock.nsecsElapsed() / 1000;
    QStringList fields{QString::number(us), QString::number(canvasId), QString::fromLatin1(stage),
                       QString::number(stamp.revision), QString::number(stamp.projectFrame),
                       QString::number(stamp.direction), {}, {}, {}, {}, {}, {}};
    if (source) {
        fields[6] = QString::number(source->projectIndex);
        fields[7] = QString::number(source->sourceFrame);
        if (const auto &frame = source->frame) {
            fields[8] = QString::number(frame->ordinal);
            if (frame->pts != std::numeric_limits<qint64>::min())
                fields[9] = QString::number(frame->pts);
            fields[10] = samplePixels(*frame);
        }
    }
    if (!detail.isEmpty())
        fields[11] = '"' + QString(detail).replace('"', "\"\"").replace('\r', ' ').replace('\n', ' ') + '"';
    const auto row = fields.join(',').toUtf8() + '\n';
    if (sink.file.write(row) != row.size() || (us - sink.flushedAt >= 1000000 && !sink.file.flush())) {
        qWarning() << "Frame trace write failed:" << sink.file.errorString();
        sink.file.close();
    } else if (us - sink.flushedAt >= 1000000) {
        sink.flushedAt = us;
    }
}
} // namespace fv
