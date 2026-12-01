#include "VideoSource.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QLoggingCategory>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavcodec/codec_desc.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/display.h>
#include <libavutil/frame.h>
#include <libavutil/pixdesc.h>
#include <libavutil/samplefmt.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace fv {
namespace {
Q_LOGGING_CATEGORY(decodeLog, "frameviewer.decoder")

struct MissingMedia : std::runtime_error {
    MissingMedia() : std::runtime_error("打开视频失败 — 找不到素材文件") {}
};

void check(int result, const char *operation)
{
    if (result >= 0)
        return;
    char detail[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(result, detail, sizeof(detail));
    throw std::runtime_error(std::string(operation) + " — " + detail);
}

int rotationOf(const uint8_t *matrix, size_t bytes)
{
    if (!matrix || bytes < 9 * sizeof(int32_t))
        return 0;
    double degrees = -av_display_rotation_get(reinterpret_cast<const int32_t *>(matrix));
    return std::isfinite(degrees) ? (int(std::round(degrees / 90)) * 90 + 360) % 360 : 0;
}

YuvMatrix matrixOf(AVColorSpace cs, int height)
{
    switch (cs) {
    case AVCOL_SPC_BT2020_NCL:
    case AVCOL_SPC_BT2020_CL: return YuvMatrix::Bt2020;
    case AVCOL_SPC_BT709: return YuvMatrix::Bt709;
    case AVCOL_SPC_SMPTE170M:
    case AVCOL_SPC_BT470BG:
    case AVCOL_SPC_FCC:
    case AVCOL_SPC_SMPTE240M: return YuvMatrix::Bt601;
    default: return height >= 720 ? YuvMatrix::Bt709 : YuvMatrix::Bt601;
    }
}

void addName(QJsonObject &out, const char *key, const char *name)
{
    if (name && *name)
        out.insert(key, QString::fromUtf8(name));
}

void addPositive(QJsonObject &out, const char *key, qint64 value)
{
    if (value > 0)
        out.insert(key, value);
}

void addRatio(QJsonObject &out, const char *key, AVRational ratio)
{
    if (ratio.num > 0 && ratio.den > 0)
        out.insert(key, QString::number(ratio.num) + '/' + QString::number(ratio.den));
}

bool isMovDemuxer(const AVFormatContext *format)
{
    return QByteArray(format->iformat->name).split(',').contains("mov");
}

void addVideoDetails(QJsonObject &out, AVFormatContext *format, AVStream *stream,
                     AVFrame *picture, const AVCodecContext *decoder)
{
    const auto &p = *stream->codecpar;
    const int width = picture ? picture->width : p.width, height = picture ? picture->height : p.height;
    addPositive(out, "width", width);
    addPositive(out, "height", height);
    // Before a picture is decoded, coded_width may simply mirror the visible width.
    if (picture && decoder) {
        addPositive(out, "codedWidth", decoder->coded_width);
        addPositive(out, "codedHeight", decoder->coded_height);
        if (decoder->has_b_frames >= 0) out.insert("reorderDepthFrames", decoder->has_b_frames);
    }
    const auto pix = AVPixelFormat(picture ? picture->format : p.format);
    addName(out, "pixelFormat", av_get_pix_fmt_name(pix));
    if (p.bits_per_raw_sample > 0)
        out.insert("bitDepth", p.bits_per_raw_sample);
    else if (const auto *desc = av_pix_fmt_desc_get(pix); desc && desc->nb_components)
        out.insert("bitDepth", desc->comp[0].depth);
    addRatio(out, "averageFrameRate", stream->avg_frame_rate);
    addRatio(out, "nominalFrameRate", stream->r_frame_rate);
    const auto sar = av_guess_sample_aspect_ratio(format, stream, picture);
    addRatio(out, "sampleAspectRatio", sar);
    const auto *streamMatrix = av_packet_side_data_get(p.coded_side_data, p.nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
    const auto *frameMatrix = picture ? av_frame_get_side_data(picture, AV_FRAME_DATA_DISPLAYMATRIX) : nullptr;
    const auto *matrix = frameMatrix ? frameMatrix->data : streamMatrix ? streamMatrix->data : nullptr;
    const auto bytes = frameMatrix ? frameMatrix->size : streamMatrix ? streamMatrix->size : 0;
    double degrees = 0.;
    if (matrix && bytes >= 9 * sizeof(int32_t)) {
        degrees = -av_display_rotation_get(reinterpret_cast<const int32_t *>(matrix));
        if (std::isfinite(degrees)) {
            degrees = std::fmod(degrees + 360., 360.);
            out.insert("rotationDegrees", degrees);
        }
    }
    // Square-pixel display bounds for orthogonal orientation, matching the viewport.
    if (width > 0 && height > 0 && std::isfinite(degrees) &&
        std::abs(std::remainder(degrees, 90.)) < 0.001) {
        const double aspect = sar.num > 0 && sar.den > 0 ? av_q2d(sar) : 1.;
        qint64 w = std::max<qint64>(1, qRound64(width * aspect)), h = height;
        if (qRound(degrees / 90.) % 2) std::swap(w, h);
        out.insert("displayWidth", w);
        out.insert("displayHeight", h);
    }
    const auto range = picture && picture->color_range != AVCOL_RANGE_UNSPECIFIED ? picture->color_range : p.color_range;
    const auto space = picture && picture->colorspace != AVCOL_SPC_UNSPECIFIED ? picture->colorspace : p.color_space;
    const auto prim = picture && picture->color_primaries != AVCOL_PRI_UNSPECIFIED ? picture->color_primaries : p.color_primaries;
    const auto trc = picture && picture->color_trc != AVCOL_TRC_UNSPECIFIED ? picture->color_trc : p.color_trc;
    const auto chroma = picture && picture->chroma_location != AVCHROMA_LOC_UNSPECIFIED ? picture->chroma_location : p.chroma_location;
    if (range != AVCOL_RANGE_UNSPECIFIED) addName(out, "colorRange", av_color_range_name(range));
    if (space != AVCOL_SPC_UNSPECIFIED) addName(out, "colorSpace", av_color_space_name(space));
    if (prim != AVCOL_PRI_UNSPECIFIED) addName(out, "colorPrimaries", av_color_primaries_name(prim));
    if (trc != AVCOL_TRC_UNSPECIFIED) addName(out, "colorTransfer", av_color_transfer_name(trc));
    if (chroma != AVCHROMA_LOC_UNSPECIFIED) addName(out, "chromaLocation", av_chroma_location_name(chroma));
}

void addAudioDetails(QJsonObject &out, const AVCodecParameters &p)
{
    addPositive(out, "sampleRateHz", p.sample_rate);
    addPositive(out, "channels", p.ch_layout.nb_channels);
    addName(out, "sampleFormat", av_get_sample_fmt_name(AVSampleFormat(p.format)));
    if (p.ch_layout.order == AV_CHANNEL_ORDER_UNSPEC || !av_channel_layout_check(&p.ch_layout))
        return;
    QByteArray label(128, '\0');
    int n = av_channel_layout_describe(&p.ch_layout, label.data(), size_t(label.size()));
    if (n > label.size()) {
        label.resize(n);
        n = av_channel_layout_describe(&p.ch_layout, label.data(), size_t(label.size()));
    }
    if (n >= 0)
        addName(out, "channelLayout", label.constData());
}

class Reader {
public:
    Reader(const QString &path, std::atomic_bool &stopFlag)
        : file(QFileInfo(path).absoluteFilePath().toUtf8()), stop(stopFlag) {}
    ~Reader() { close(); }

    void open()
    {
        close();
        format = avformat_alloc_context();
        if (!format)
            throw std::bad_alloc();
        format->interrupt_callback = {[](void *opaque) {
            return static_cast<std::atomic_bool *>(opaque)->load() ? 1 : 0;
        }, &stop};
        const int openResult = avformat_open_input(&format, file.constData(), nullptr, nullptr);
        if (openResult == AVERROR(ENOENT))
            throw MissingMedia{};
        check(openResult, "打开视频失败");
        headerBitRate = format->bit_rate;
        check(avformat_find_stream_info(format, nullptr), "读取视频信息失败");
        const AVCodec *codec = nullptr;
        video = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
        check(video, "找不到可解码的视频轨");
        stream = format->streams[video];
        if (stream->disposition & AV_DISPOSITION_ATTACHED_PIC) {
            video = -1;
            throw std::runtime_error("文件仅包含封面图片");
        }
        for (unsigned i = 0; i < format->nb_streams; ++i)
            if (int(i) != video)
                format->streams[i]->discard = AVDISCARD_ALL;
        context = avcodec_alloc_context3(codec);
        if (!context)
            throw std::bad_alloc();
        check(avcodec_parameters_to_context(context, stream->codecpar), "读取编码参数失败");
        context->pkt_timebase = stream->time_base;
        context->thread_count = std::clamp(int(std::thread::hardware_concurrency()) / 3, 1, 6);
        check(avcodec_open2(context, codec, nullptr), "初始化解码器失败");
        packet = av_packet_alloc();
        frame = av_frame_alloc();
        if (!packet || !frame)
            throw std::bad_alloc();
        const auto *side = av_packet_side_data_get(stream->codecpar->coded_side_data,
            stream->codecpar->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
        rotation = side ? rotationOf(side->data, side->size) : 0;
    }

    VideoInfo metadata() const
    {
        VideoInfo info;
        info.width = context->width;
        info.height = context->height;
        info.codec = QString::fromLatin1(avcodec_get_name(context->codec_id));
        auto rate = stream->avg_frame_rate;
        if (rate.num <= 0 || rate.den <= 0)
            rate = av_guess_frame_rate(format, stream, nullptr);
        info.fps = rate.num > 0 && rate.den > 0 ? av_q2d(rate) : 24.0;
        for (unsigned i = 0; i < format->nb_streams; ++i)
            info.hasAudio |= format->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO;
        return info;
    }

    QJsonObject mediaDetails(bool havePicture) const
    {
        QJsonObject result;
        if (!format || !format->iformat)
            return result;
        addName(result, "formatName", format->iformat->name);
        addName(result, "formatLongName", format->iformat->long_name);
        // Other demuxers can carry copies of a previous MP4's metadata tags.
        if (isMovDemuxer(format)) {
            if (auto *brand = av_dict_get(format->metadata, "major_brand", nullptr, 0))
                result.insert("majorBrand", QString::fromLatin1(brand->value));
            if (auto *brands = av_dict_get(format->metadata, "compatible_brands", nullptr, 0)) {
                const QByteArrayView raw(brands->value);
                QJsonArray compatible;
                for (qsizetype pos = 0; pos + 4 <= raw.size(); pos += 4)
                    compatible.append(QString::fromLatin1(raw.sliced(pos, 4)));
                if (!compatible.isEmpty()) result.insert("compatibleBrands", compatible);
            }
        }
        const qint64 size = format->pb ? avio_size(format->pb) : -1;
        if (size >= 0) result.insert("fileSizeBytes", size);
        if (format->duration > 0)
            result.insert("durationSeconds", double(format->duration) / AV_TIME_BASE);
        // find_stream_info() may fill bit_rate from file size / duration. Keep
        // that file-wide average distinct from a bitrate reported by the demuxer.
        qint64 bitrate = headerBitRate;
        QString origin = "ffmpeg";
        if (bitrate <= 0 && size > 0 && format->duration > 0 &&
            format->duration_estimation_method != AVFMT_DURATION_FROM_BITRATE) {
            bitrate = av_rescale_rnd(size, 8 * AV_TIME_BASE, format->duration, AV_ROUND_DOWN);
            origin = "file_size/duration";
        }
        if (bitrate <= 0) {
            bitrate = format->bit_rate;
            origin = "ffmpeg";
        }
        if (bitrate > 0) {
            result.insert("bitRateBps", bitrate);
            result.insert("bitRateSource", origin);
        }
        if (video >= 0) result.insert("videoStreamIndex", video);
        QJsonArray tracks;
        for (unsigned i = 0; i < format->nb_streams; ++i) {
            auto *s = format->streams[i];
            const auto &p = *s->codecpar;
            QJsonObject track{{"index", s->index}, {"default", bool(s->disposition & AV_DISPOSITION_DEFAULT)}};
            if (format->iformat->flags & AVFMT_SHOW_IDS) track.insert("id", s->id);
            addName(track, "type", av_get_media_type_string(p.codec_type));
            if (p.codec_id != AV_CODEC_ID_NONE) addName(track, "codec", avcodec_get_name(p.codec_id));
            if (const auto *desc = avcodec_descriptor_get(p.codec_id)) addName(track, "codecLongName", desc->long_name);
            addName(track, "profile", avcodec_profile_name(p.codec_id, p.profile));
            addPositive(track, "bitRateBps", p.bit_rate);
            addRatio(track, "timeBase", s->time_base);
            if (s->duration > 0 && s->time_base.num > 0 && s->time_base.den > 0)
                track.insert("durationSeconds", double(s->duration) * av_q2d(s->time_base));
            for (const char *tag : {"language", "title"}) {
                if (auto *entry = av_dict_get(s->metadata, tag, nullptr, 0))
                    addName(track, tag, entry->value);
            }
            if (p.codec_type == AVMEDIA_TYPE_VIDEO)
                addVideoDetails(track, format, s, havePicture && s->index == video ? frame : nullptr, context);
            if (p.codec_type == AVMEDIA_TYPE_AUDIO)
                addAudioDetails(track, p);
            tracks.append(track);
        }
        result.insert("streams", tracks);
        return result;
    }

    bool nextPacket()
    {
        do {
            if (stop)
                throw std::runtime_error("已取消");
            av_packet_unref(packet);
            int read = av_read_frame(format, packet);
            if (read == AVERROR_EOF)
                return false;
            check(read, "读取视频数据失败");
        } while (packet->stream_index != video);
        return true;
    }

    bool nextFrame()
    {
        while (!stop) {
            int receive = avcodec_receive_frame(context, frame);
            if (receive == AVERROR_EOF)
                return false;
            if (receive != AVERROR(EAGAIN)) {
                check(receive, "解码视频帧失败");
                return true;
            }
            if (!nextPacket()) {
                check(avcodec_send_packet(context, nullptr), "读取末尾视频帧失败");
            } else {
                check(avcodec_send_packet(context, packet), "提交视频数据失败");
                av_packet_unref(packet);
            }
        }
        throw std::runtime_error("已取消");
    }

    bool seek(int64_t pts)
    {
        if (av_seek_frame(format, video, pts, AVSEEK_FLAG_BACKWARD) < 0)
            return false;
        avcodec_flush_buffers(context);
        av_packet_unref(packet);
        return true;
    }

    std::shared_ptr<const VideoFrame> displayFrame(int ordinal)
    {
        auto image = std::make_shared<VideoFrame>();
        image->ordinal = ordinal;
        image->pts = frame->best_effort_timestamp;
        image->width = frame->width;
        image->height = frame->height;
        auto sar = av_guess_sample_aspect_ratio(format, stream, frame);
        image->pixelAspect = sar.num > 0 && sar.den > 0 ? av_q2d(sar) : 1.0;
        const auto *side = av_frame_get_side_data(frame, AV_FRAME_DATA_DISPLAYMATRIX);
        image->rotation = side ? rotationOf(side->data, side->size) : rotation;
        auto colorSpace = frame->colorspace == AVCOL_SPC_UNSPECIFIED
                    ? stream->codecpar->color_space : frame->colorspace;
        image->matrix = matrixOf(colorSpace, frame->height);
        auto range = frame->color_range == AVCOL_RANGE_UNSPECIFIED
                    ? stream->codecpar->color_range : frame->color_range;
        image->fullRange = range == AVCOL_RANGE_JPEG || frame->format == AV_PIX_FMT_YUVJ420P;

        int planes = 0;
        switch (frame->format) {
        case AV_PIX_FMT_YUVJ420P:
        case AV_PIX_FMT_YUV420P: image->layout = PixelLayout::Yuv420p; planes = 3; break;
        case AV_PIX_FMT_NV12: image->layout = PixelLayout::Nv12; planes = 2; break;
        case AV_PIX_FMT_RGBA: image->layout = PixelLayout::Rgba; planes = 1; break;
        }
        if (planes && std::all_of(frame->linesize, frame->linesize + planes, [](int s) { return s > 0; })) {
            AVFrame *held = av_frame_clone(frame);
            if (!held)
                throw std::bad_alloc();
            image->storage = std::shared_ptr<AVFrame>(held, [](AVFrame *p) { av_frame_free(&p); });
            for (int i = 0; i < planes; ++i) {
                image->data[i] = held->data[i];
                image->stride[i] = held->linesize[i];
            }
            for (const auto *buffer : held->buf)
                if (buffer)
                    image->bytes += qint64(buffer->size);
            return image;
        }

        const int w = frame->width, h = frame->height;
        scaler = sws_getCachedContext(scaler, w, h, AVPixelFormat(frame->format),
                                      w, h, AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!scaler)
            throw std::runtime_error("不能转换视频像素格式");
        int coefficients = image->matrix == YuvMatrix::Bt601 ? SWS_CS_ITU601
                         : image->matrix == YuvMatrix::Bt2020 ? SWS_CS_BT2020 : SWS_CS_ITU709;
        const int *table = sws_getCoefficients(coefficients);
        sws_setColorspaceDetails(scaler, table, image->fullRange, table, 1, 0, 1 << 16, 1 << 16);
        // swscale SIMD writers may access aligned padding at the end of a row.
        image->layout = PixelLayout::Rgba;
        image->stride[0] = (w * 4 + 63) & ~63;
        image->bytes = qint64(image->stride[0]) * h + 64;
        auto buffer = std::make_shared<std::vector<uint8_t>>(size_t(image->bytes));
        uint8_t *out[4] = {buffer->data()};
        int pitch[4] = {image->stride[0]};
        int rows = sws_scale(scaler, frame->data, frame->linesize, 0, h, out, pitch);
        if (rows != h)
            throw std::runtime_error("像素转换未完成");
        image->data[0] = out[0];
        image->storage = std::move(buffer);
        image->fullRange = true;
        return image;
    }

    AVFormatContext *format = nullptr;
    AVStream *stream = nullptr;
    AVPacket *packet = nullptr;
    AVFrame *frame = nullptr;

private:
    void close()
    {
        av_frame_free(&frame);
        av_packet_free(&packet);
        avcodec_free_context(&context);
        avformat_close_input(&format);
        sws_freeContext(scaler);
        scaler = nullptr;
        stream = nullptr;
    }

    QByteArray file;
    std::atomic_bool &stop;
    AVCodecContext *context = nullptr;
    SwsContext *scaler = nullptr;
    int video = -1;
    int rotation = 0;
    qint64 headerBitRate = 0;
};

struct Stamp {
    int64_t pts;
    int64_t duration;
    bool key;
};

struct Index {
    std::vector<Stamp> stamps;
    std::vector<double> seconds;
    std::vector<int> keys;
    bool uniquePts = true;
    bool fromPackets = false;
    double duration = 0;
    int measuredIntervals = 0;
    double minInterval = 0., maxInterval = 0.;

    void finish(double tick, double fps)
    {
        seconds.reserve(stamps.size());
        double next = 0;
        int64_t originPts = AV_NOPTS_VALUE;
        double originTime = 0;
        uint64_t minDelta = UINT64_MAX, maxDelta = 0;
        for (size_t i = 0; i < stamps.size(); ++i) {
            const auto &s = stamps[i];
            if (s.key || !i)
                keys.push_back(int(i));
            if (i && stamps[i - 1].pts != AV_NOPTS_VALUE && s.pts > stamps[i - 1].pts) {
                const auto delta = uint64_t(s.pts) - uint64_t(stamps[i - 1].pts);
                minDelta = std::min(minDelta, delta);
                maxDelta = std::max(maxDelta, delta);
                ++measuredIntervals;
            }
            double t = next;
            if (s.pts == AV_NOPTS_VALUE) {
                uniquePts = false;
            } else {
                if (originPts == AV_NOPTS_VALUE) {
                    originPts = s.pts;
                    originTime = next;
                }
                // Subtract in stream ticks before converting to seconds. Files
                // can carry a large absolute start PTS (e.g. a recorder clock).
                if (s.pts >= originPts) {
                    const uint64_t elapsed = uint64_t(s.pts) - uint64_t(originPts);
                    const double actual = originTime + double(elapsed) * tick;
                    if (!i || actual > seconds.back())
                        t = actual;
                    else
                        uniquePts = false;
                } else {
                    uniquePts = false;
                }
            }
            seconds.push_back(t);
            next = t + (s.duration > 0 ? double(s.duration) * tick : 1.0 / fps);
        }
        duration = next;
        if (measuredIntervals && tick > 0. && std::isfinite(tick)) {
            minInterval = double(minDelta) * tick;
            maxInterval = double(maxDelta) * tick;
        } else {
            measuredIntervals = 0;
        }
    }

    void addTimingDetails(QJsonObject &report) const
    {
        auto tracks = report["streams"].toArray();
        const int selected = report["videoStreamIndex"].toInt(-1);
        if (selected < 0 || selected >= tracks.size()) return;
        auto track = tracks[selected].toObject();
        track["ptsIntervalSamples"] = measuredIntervals;
        if (measuredIntervals) {
            track["minPtsIntervalSeconds"] = minInterval;
            track["maxPtsIntervalSeconds"] = maxInterval;
        } else {
            track.remove("minPtsIntervalSeconds");
            track.remove("maxPtsIntervalSeconds");
        }
        tracks[selected] = track;
        report["streams"] = tracks;
    }

    int findPts(int64_t pts) const
    {
        auto it = std::lower_bound(stamps.begin(), stamps.end(), pts,
                                   [](const Stamp &s, int64_t value) { return s.pts < value; });
        return it != stamps.end() && it->pts == pts ? int(it - stamps.begin()) : -1;
    }

    int precedingKey(int ordinal) const
    {
        return *std::prev(std::upper_bound(keys.begin(), keys.end(), ordinal));
    }
};

bool sampleIndexedMovie(Reader &reader, Index &index)
{
    // MOV/MP4 AVC, HEVC and these intraframe tracks have one access unit per
    // sample. Use presentation order, never the decode-order sample number.
    if (!isMovDemuxer(reader.format)
        || reader.stream->nb_frames <= 0 || reader.stream->nb_frames > INT_MAX)
        return false;
    switch (reader.stream->codecpar->codec_id) {
    case AV_CODEC_ID_H264:
    case AV_CODEC_ID_HEVC:
    case AV_CODEC_ID_PRORES:
    case AV_CODEC_ID_DNXHD:
    case AV_CODEC_ID_MJPEG: break;
    default: return false;
    }
    std::vector<Stamp> samples;
    while (reader.nextPacket()) {
        auto *p = reader.packet;
        if (p->pts == AV_NOPTS_VALUE || (p->flags & (AV_PKT_FLAG_DISCARD | AV_PKT_FLAG_CORRUPT)))
            return false;
        samples.push_back({p->pts, p->duration, bool(p->flags & AV_PKT_FLAG_KEY)});
    }
    if (int64_t(samples.size()) != reader.stream->nb_frames)
        return false;
    std::sort(samples.begin(), samples.end(), [](const Stamp &a, const Stamp &b) { return a.pts < b.pts; });
    if (std::adjacent_find(samples.begin(), samples.end(),
            [](const Stamp &a, const Stamp &b) { return a.pts == b.pts; }) != samples.end())
        return false;
    index.stamps = std::move(samples);
    index.fromPackets = true;
    return true;
}

struct IndexMismatch {};

} // namespace

struct VideoSource::Impl {
    Impl(const QString &file, qint64 cap)
        : path(file), budget(std::max(qint64(1), cap)), worker([this] { run(); }) {}

    ~Impl()
    {
        {
            std::lock_guard lock(mutex);
            stopped = true;
        }
        changed.notify_one();
        worker.join();
    }

    // All window/cache methods run with mutex held. The directional window
    // keeps frames on both sides even when transport is moving steadily.
    std::pair<int, int> window() const
    {
        int count = info.frameCount;
        int capacity = int(std::clamp<qint64>(budget / maxFrameBytes, 1, std::min(4096, count)));
        const int behind = direction == 0 ? capacity / 2
                         : direction > 0 ? capacity / 4 : (capacity * 3) / 4;
        int lo = std::clamp(target - behind, 0, count - capacity);
        return {lo, lo + capacity - 1};
    }

    void trim()
    {
        while (used > budget && cache.size() > 1) {
            auto first = cache.begin();
            auto last = std::prev(cache.end());
            auto victim = first;
            if (info.ready) {
                auto [lo, hi] = window();
                if (first->first >= lo || last->first - hi > lo - first->first)
                    victim = last;
            } else {
                victim = last;
            }
            if (victim->first == target)
                victim = victim == last ? first : last;
            used -= victim->second->bytes;
            cache.erase(victim);
        }
    }

    void put(int ordinal, std::shared_ptr<const VideoFrame> image)
    {
        maxFrameBytes = std::max(maxFrameBytes, image->bytes);
        auto [it, inserted] = cache.emplace(ordinal, std::move(image));
        if (inserted)
            used += it->second->bytes;
        trim();
    }

    int firstMissing(int lo, int hi) const
    {
        auto it = cache.lower_bound(lo);
        while (lo <= hi && it != cache.end() && it->first == lo) {
            ++lo;
            ++it;
        }
        return lo <= hi ? lo : -1;
    }

    int nextJob() const
    {
        if (!cache.count(target))
            return target;
        auto [lo, hi] = window();
        int first = direction < 0 ? firstMissing(lo, target) : firstMissing(target, hi);
        return first >= 0 ? first : direction < 0 ? firstMissing(target, hi) : firstMissing(lo, target);
    }

    void publishDetails(const Reader &reader, bool havePicture)
    {
        auto report = reader.mediaDetails(havePicture);
        if (index) index->addTimingDetails(report);
        std::lock_guard lock(mutex);
        details.swap(report);
        havePictureDetails = havePicture;
    }

    void buildIndex(Reader &reader, bool fast)
    {
        auto idx = std::make_shared<Index>();
        auto meta = reader.metadata();
        if (!fast || !sampleIndexedMovie(reader, *idx)) {
            reader.open();
            while (reader.nextFrame()) {
                if (!havePictureDetails) publishDetails(reader, true);
                if (idx->stamps.size() >= size_t(INT_MAX))
                    throw std::runtime_error("视频帧数超出范围");
                idx->stamps.push_back({reader.frame->best_effort_timestamp, reader.frame->duration,
                                      bool(reader.frame->flags & AV_FRAME_FLAG_KEY)});
                bool retain;
                {
                    std::lock_guard lock(mutex);
                    retain = cache.empty() || used <= budget - maxFrameBytes;
                }
                if (retain) {
                    auto picture = reader.displayFrame(int(idx->stamps.size()) - 1);
                    std::lock_guard lock(mutex);
                    put(int(idx->stamps.size() - 1), std::move(picture));
                }
            }
        }
        if (idx->stamps.empty())
            throw std::runtime_error("文件中没有可显示的视频帧");
        double tick = av_q2d(reader.stream->time_base);
        idx->finish(tick, meta.fps);
        int64_t firstPts = idx->stamps.front().pts;
        if (firstPts == AV_NOPTS_VALUE)
            firstPts = reader.stream->start_time;
        if (firstPts != AV_NOPTS_VALUE && reader.format->start_time != AV_NOPTS_VALUE)
            meta.mediaStartSeconds = std::max(0.0, firstPts * tick - double(reader.format->start_time) / AV_TIME_BASE);
        meta.frameCount = int(idx->stamps.size());
        meta.durationSeconds = idx->duration;
        meta.ready = true;
        QJsonObject indexedDetails;
        {
            std::lock_guard lock(mutex);
            indexedDetails = details;
        }
        idx->addTimingDetails(indexedDetails);
        reader.open();
        std::lock_guard lock(mutex);
        target = std::clamp(target, 0, meta.frameCount - 1);
        meta.indexRevision = info.indexRevision + 1;
        index = std::move(idx);
        details.swap(indexedDetails);
        info = std::move(meta);
        trim();
    }

    void serve(Reader &reader)
    {
        int nextOrdinal = 0;
        while (!stopped) {
            int job;
            uint64_t requestId;
            {
                std::unique_lock lock(mutex);
                changed.wait(lock, [&] { return stopped || nextJob() >= 0; });
                if (stopped)
                    return;
                job = nextJob();
                requestId = generation;
            }
            // A short forward walk is cheaper than resetting a threaded decoder.
            const int key = index->precedingKey(job);
            bool needSeek = job < nextOrdinal || key - nextOrdinal > 12;
            if (needSeek) {
                // Let the demuxer find the preceding key from the presentation
                // target. Supplying the key PTS itself can land one whole GOP
                // earlier on MOV/MP4 tracks with composition time offsets.
                if (index->uniquePts && reader.seek(index->stamps[size_t(job)].pts)) {
                    nextOrdinal = -1; // Identify the demuxer's actual landing frame by PTS.
                } else if (job < nextOrdinal) {
                    reader.open();
                    nextOrdinal = 0;
                }
            }
            bool restarted = false;
            bool triedEarlierKey = false;
            while (!stopped) {
                if (!reader.nextFrame()) {
                    if (index->fromPackets)
                        throw IndexMismatch{};
                    if (restarted)
                        throw std::runtime_error("找不到请求的视频帧");
                    reader.open();
                    nextOrdinal = 0;
                    restarted = true;
                    continue;
                }
                if (!havePictureDetails) publishDetails(reader, true);
                int ordinal = nextOrdinal;
                const int64_t pts = reader.frame->best_effort_timestamp;
                if (ordinal < 0) {
                    ordinal = index->findPts(pts);
                    if (ordinal < 0 || ordinal > job) {
                        if (!triedEarlierKey && key < job && reader.seek(index->stamps[size_t(key)].pts)) {
                            triedEarlierKey = true;
                            continue;
                        }
                        reader.open();
                        nextOrdinal = 0;
                        restarted = true;
                        continue;
                    }
                } else if (index->uniquePts &&
                           (ordinal >= info.frameCount || pts != index->stamps[size_t(ordinal)].pts)) {
                    if (index->fromPackets)
                        throw IndexMismatch{};
                    // Open-GOP seeks can skip undecodable leading pictures.
                    // Use their indexed PTS or replay from the true stream start.
                    ordinal = index->findPts(pts);
                    if (ordinal < 0 || ordinal > job) {
                        if (restarted)
                            throw std::runtime_error("视频内容与已读取的帧索引不一致");
                        reader.open();
                        nextOrdinal = 0;
                        restarted = true;
                        continue;
                    }
                }
                nextOrdinal = ordinal + 1;
                bool retain;
                {
                    std::lock_guard lock(mutex);
                    auto [lo, hi] = window();
                    retain = ordinal >= lo && ordinal <= hi && !cache.count(ordinal);
                    if (requestId != generation && !retain)
                        break;
                }
                if (retain) {
                    auto picture = reader.displayFrame(ordinal);
                    std::lock_guard lock(mutex);
                    put(ordinal, std::move(picture));
                }
                std::lock_guard lock(mutex);
                if (requestId != generation || ordinal >= job)
                    break;
            }
        }
    }

    void run() noexcept
    {
        try {
            Reader reader(path, stopped);
            try {
                reader.open();
            } catch (...) {
                // The container and audio tracks may still be readable when
                // the requested file has no playable video stream.
                if (!stopped) publishDetails(reader, false);
                throw;
            }
            publishDetails(reader, false);
            buildIndex(reader, true);
            try {
                serve(reader);
            } catch (IndexMismatch &) {
                qCWarning(decodeLog) << "Container index mismatch, rebuilding from decoded frames:" << path;
                // Field-coded streams or nonstandard edit lists may diverge from
                // the container sample count. Index the actual decoded output.
                {
                    std::lock_guard lock(mutex);
                    info.ready = false;
                    index.reset();
                    cache.clear();
                    used = 0;
                    maxFrameBytes = 1;
                }
                reader.open();
                buildIndex(reader, false);
                serve(reader);
            }
        } catch (const std::exception &error) {
            if (!stopped) {
                const auto message = QString::fromUtf8(error.what());
                qCCritical(decodeLog) << "Video open/index/decode failed:" << path << message;
                std::lock_guard lock(mutex);
                info.ready = false;
                info.error = message;
                info.fileMissing = dynamic_cast<const MissingMedia *>(&error) != nullptr;
            }
        }
    }

    QString path;
    mutable std::mutex mutex;
    std::condition_variable changed;
    std::atomic_bool stopped{false};
    VideoInfo info;
    QJsonObject details;
    bool havePictureDetails = false; // Worker-only.
    std::shared_ptr<const Index> index;
    std::map<int, std::shared_ptr<const VideoFrame>> cache;
    int target = 0;
    int direction = 0;
    uint64_t generation = 0;
    qint64 used = 0;
    qint64 maxFrameBytes = 1;
    qint64 budget;
    std::thread worker;
};

VideoSource::VideoSource(const QString &path, qint64 cacheBytes)
    : impl(std::make_unique<Impl>(path, cacheBytes)) {}
VideoSource::~VideoSource() = default;

VideoInfo VideoSource::info() const
{
    std::lock_guard lock(impl->mutex);
    return impl->info;
}

QJsonObject VideoSource::mediaDetails() const
{
    std::lock_guard lock(impl->mutex);
    return impl->details;
}

bool VideoSource::hasIndex(quint64 revision) const
{
    std::lock_guard lock(impl->mutex);
    return impl->info.ready && impl->info.indexRevision == revision;
}

void VideoSource::request(int frame, int direction)
{
    {
        std::lock_guard lock(impl->mutex);
        if (impl->info.ready)
            frame = std::clamp(frame, 0, impl->info.frameCount - 1);
        direction = std::clamp(direction, -1, 1);
        if (frame == impl->target && direction == impl->direction)
            return;
        impl->target = frame;
        impl->direction = direction;
        ++impl->generation;
    }
    impl->changed.notify_one();
}

std::shared_ptr<const VideoFrame> VideoSource::image(int frame) const
{
    std::lock_guard lock(impl->mutex);
    auto it = impl->cache.find(frame);
    return it == impl->cache.end() ? nullptr : it->second;
}

int VideoSource::frameAtTime(double seconds) const
{
    std::lock_guard lock(impl->mutex);
    if (!impl->index || !(seconds > 0.0))
        return 0;
    const auto &ts = impl->index->seconds;
    // Equivalent rational timestamps can differ by a few floating-point units
    // when calculated independently from the project rate and the stream clock.
    const double rounding = 4 * std::numeric_limits<double>::epsilon() * std::abs(seconds);
    auto i = std::upper_bound(ts.begin(), ts.end(), seconds + rounding);
    return std::max(0, int(i - ts.begin()) - 1);
}

double VideoSource::timeAtFrame(int frame) const
{
    std::lock_guard lock(impl->mutex);
    if (!impl->index)
        return 0.0;
    const auto &ts = impl->index->seconds;
    return ts[size_t(std::clamp(frame, 0, int(ts.size()) - 1))];
}

qint64 VideoSource::cachedBytes() const
{
    std::lock_guard lock(impl->mutex);
    return impl->used;
}

int VideoSource::cachedFrames() const
{
    std::lock_guard lock(impl->mutex);
    return int(impl->cache.size());
}

void VideoSource::setCacheBudget(qint64 bytes)
{
    {
        std::lock_guard lock(impl->mutex);
        bytes = std::max(qint64(1), bytes);
        if (bytes == impl->budget)
            return;
        impl->budget = bytes;
        impl->trim();
        ++impl->generation;
    }
    impl->changed.notify_one();
}

} // namespace fv
