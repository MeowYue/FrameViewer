#include "VideoSource.h"
#include "FrameCache.h"
#include "FrameCacheBuffer.h"
#include "TimedFrameCache.h"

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
#include <chrono>
#include <optional>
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
        // A selected path is always literal, even when the artist named it
        // "render_%04d.tga" or neighboring numbered images exist on disk.
        AVDictionary *options = nullptr;
        av_dict_set(&options, "pattern_type", "none", 0);
        const int openResult = avformat_open_input(&format, file.constData(), nullptr, &options);
        av_dict_free(&options);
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

    bool imageContainer() const
    {
        const QByteArrayView name(format->iformat->name);
        return name == "image2" || name == "image2pipe" || name.endsWith("_pipe") ||
               name == "gif" || name == "apng" || name == "webp";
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

    std::shared_ptr<const VideoFrame> displayFrame(int ordinal, AVFrame *picture = nullptr)
    {
        AVFrame *frame = picture ? picture : this->frame;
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
        case AV_PIX_FMT_RGBA: image->layout = PixelLayout::Rgba; image->hasAlpha = true; planes = 1; break;
        }
        if (planes && std::all_of(frame->linesize, frame->linesize + planes, [](int s) { return s > 0; })) {
            copyFrameCachePlanes(*frame, planes, *image);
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
        if (const auto *desc = av_pix_fmt_desc_get(AVPixelFormat(frame->format)))
            image->hasAlpha = (desc->flags & AV_PIX_FMT_FLAG_ALPHA) != 0;
        image->stride[0] = (w * 4 + 63) & ~63;
        image->bytes = qint64(frameCacheBufferSize(size_t(image->stride[0]) * h + 64));
        auto buffer = allocateFrameCacheBuffer(size_t(image->bytes));
        uint8_t *out[4] = {buffer.get()};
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

private:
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

    int64_t originPts = AV_NOPTS_VALUE;
    double originTime = 0;

    void indexStamp(size_t i, double tick, double fps)
    {
        const auto &s = stamps[i];
        if (s.key || !i)
            keys.push_back(int(i));
        if (i && stamps[i - 1].pts != AV_NOPTS_VALUE && s.pts > stamps[i - 1].pts) {
            const auto delta = double(uint64_t(s.pts) - uint64_t(stamps[i - 1].pts)) * tick;
            minInterval = measuredIntervals ? std::min(minInterval, delta) : delta;
            maxInterval = std::max(maxInterval, delta);
            ++measuredIntervals;
        }
        double t = duration;
        if (s.pts == AV_NOPTS_VALUE) {
            uniquePts = false;
        } else {
            if (originPts == AV_NOPTS_VALUE) {
                originPts = s.pts;
                originTime = duration;
            }
            // Subtract integer stream ticks first, including for recorder clocks far from zero.
            if (s.pts >= originPts) {
                const double actual = originTime + double(uint64_t(s.pts) - uint64_t(originPts)) * tick;
                if (!i || actual > seconds.back())
                    t = actual;
                else
                    uniquePts = false;
            } else {
                uniquePts = false;
            }
        }
        seconds.push_back(t);
        duration = t + (s.duration > 0 ? double(s.duration) * tick : 1. / fps);
    }

    void finish(double tick, double fps)
    {
        seconds.reserve(stamps.size());
        for (size_t i = 0; i < stamps.size(); ++i)
            indexStamp(i, tick, fps);
    }

    int ordinalAt(double t, bool complete) const
    {
        if (seconds.empty() || !std::isfinite(t)) return -1;
        const double tolerance = 4 * std::numeric_limits<double>::epsilon() * std::abs(t);
        if (!complete && t > seconds.back() + tolerance) return -1;
        const auto it = std::upper_bound(seconds.begin(), seconds.end(), t + tolerance);
        return std::max(0, int(it - seconds.begin()) - 1);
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

bool packetIndexCandidate(const Reader &reader)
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
    case AV_CODEC_ID_MJPEG: return true;
    default: return false;
    }
}

bool sampleIndexedMovie(Reader &reader, Index &index)
{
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
    Impl(const QString &file, std::shared_ptr<FrameCacheStream> stream)
        : path(file), cache(std::move(stream)), worker([this] { run(); }) {}

    ~Impl()
    {
        {
            std::lock_guard lock(mutex);
            stopped = true;
        }
        changed.notify_all();
        worker.join();
    }

    const Index &timing() const { return index ? *index : *prefix; } // mutex held
    int ordinalAt(double t) const {
        return info.ready ? timing().ordinalAt(t, info.indexComplete) : -1;
    }
    int nextJob() const {
        return cache->nextMissing(target, info.frameCount, maxFrameBytes);
    }
    void put(int ordinal, std::shared_ptr<const VideoFrame> image) {
        maxFrameBytes = std::max(maxFrameBytes, image->bytes);
        cache->put(ordinal, std::move(image));
    }
    static Stamp stamp(const Reader &r) {
        return {r.frame->best_effort_timestamp, r.frame->duration, bool(r.frame->flags & AV_FRAME_FLAG_KEY)};
    }
    void appendKnown(int ordinal, const Stamp &s) // mutex held
    {
        if (!prefix || ordinal != int(prefix->stamps.size())) return;
        prefix->stamps.push_back(s);
        prefix->indexStamp(size_t(ordinal), tick, info.fps);
        info.indexedFrames = ordinal + 1;
        info.frameCount = std::max(info.frameCount, info.indexedFrames);
        info.durationSeconds = std::max(info.durationSeconds, prefix->duration);
        ++timingRevision;
    }

    void begin(Reader &reader)
    {
        auto meta = reader.metadata();
        if (!reader.nextFrame()) throw std::runtime_error("文件中没有可显示的视频帧");
        auto picture = reader.displayFrame(0);
        auto report = reader.mediaDetails(true);
        const double timeBase = av_q2d(reader.stream->time_base);
        const auto first = stamp(reader);
        const auto firstPts = first.pts != AV_NOPTS_VALUE ? first.pts : reader.stream->start_time;
        if (firstPts != AV_NOPTS_VALUE && reader.format->start_time != AV_NOPTS_VALUE)
            meta.mediaStartSeconds = std::max(0., firstPts * timeBase - double(reader.format->start_time) / AV_TIME_BASE);
        if (reader.stream->duration > 0)
            meta.durationSeconds = reader.stream->duration * timeBase;
        else if (reader.format->duration > 0)
            meta.durationSeconds = std::max(0., reader.format->duration / double(AV_TIME_BASE) - meta.mediaStartSeconds);
        if (reader.stream->nb_frames > 0 && reader.stream->nb_frames <= INT_MAX)
            meta.frameCount = int(reader.stream->nb_frames);
        else
            meta.frameCount = int(std::clamp(std::ceil(meta.durationSeconds * meta.fps), 1., double(INT_MAX)));
        if (reader.imageContainer()) {
            // Test the decoded content. Animated images keep normal timing, and
            // a one-frame movie remains a movie with a real duration.
            meta.stillImage = !reader.nextFrame();
            if (!meta.stillImage) {
                reader.open();
                if (!reader.nextFrame()) throw std::runtime_error("无法重新定位图片首帧");
            }
        }
        meta.ready = true;
        std::lock_guard lock(mutex);
        meta.indexRevision = info.indexRevision + 1;
        info = std::move(meta);
        tick = timeBase;
        details = std::move(report);
        index.reset();
        prefix = std::make_shared<Index>();
        sparse.reset();
        appendKnown(0, first);
        put(0, std::move(picture));
        if (info.stillImage) {
            index = std::move(prefix);
            info.frameCount = info.indexedFrames = 1;
            info.indexComplete = true;
            info.fps = info.durationSeconds = 0.;
            details.insert("stillImage", true);
        }
    }

    // This reader only indexes. The independent foreground reader can seek to a different
    // GOP without interrupting prefix discovery or repositioning the scanner.
    void scan(bool fast)
    {
        Reader scanner(path, stopped);
        scanner.open();
        auto result = std::make_shared<Index>();
        const bool tryPackets = fast && packetIndexCandidate(scanner);
        bool packets = tryPackets && sampleIndexedMovie(scanner, *result);
        if (packets) {
            result->finish(tick, scanner.metadata().fps);
            std::lock_guard lock(mutex);
            const auto &known = prefix->stamps;
            packets = known.size() <= result->stamps.size() &&
                std::equal(known.begin(), known.end(), result->stamps.begin(),
                           [](const Stamp &a, const Stamp &b) { return a.pts == b.pts; });
        }
        if (!packets) {
            {
                std::lock_guard lock(mutex);
                scanningPackets = false;
            }
            result.reset();
            if (tryPackets) scanner.open();
            int ordinal = 0;
            while (scanner.nextFrame()) {
                if (ordinal == INT_MAX) throw std::runtime_error("视频帧数超出范围");
                bool retain;
                {
                    std::lock_guard lock(mutex);
                    appendKnown(ordinal, stamp(scanner));
                    retain = !cache->contains(ordinal) && cache->wants(ordinal, target, info.frameCount, maxFrameBytes);
                }
                if (retain) {
                    auto image = scanner.displayFrame(ordinal);
                    std::lock_guard lock(mutex);
                    put(ordinal, std::move(image));
                }
                ++ordinal;
            }
            std::lock_guard lock(mutex);
            result = prefix;
            if (ordinal != int(result->stamps.size())) throw std::runtime_error("视频索引长度不一致");
        }
        std::unique_ptr<TimedFrameCache> staging;
        {
            std::lock_guard lock(mutex);
            if (result->stamps.empty()) throw std::runtime_error("文件中没有可显示的视频帧");
            info.frameCount = info.indexedFrames = int(result->stamps.size());
            info.durationSeconds = result->duration;
            info.indexComplete = true;
            ++info.indexRevision;
            ++timingRevision;
            index = result;
            prefix.reset();
            result->addTimingDetails(details);
            if (requestedTime) target = index->ordinalAt(*requestedTime, true);
            target = std::clamp(target, 0, info.frameCount - 1);
            cache->prefer();
            cache->setTarget(target);
            if (sparse) {
                timingRevision += sparse->revision();
                staging = std::move(sparse);
            }
        }
        changed.notify_all();
        // Preserve the resident window when its authoritative ordinals become available.
        // All transfer and release work happens outside the decoder/GUI coordination lock.
        if (staging && result->uniquePts) {
            staging->promote(*cache, [&](const VideoFrame &image) {
                const int ordinal = result->findPts(image.pts);
                std::lock_guard lock(mutex);
                if (stopped || ordinal < 0 || !cache->wants(ordinal, target, info.frameCount, image.bytes))
                    return -1;
                return ordinal;
            });
        }
    }

    struct Cursor {
        int ordinal = 0; // -1 after a seek until an indexed PTS identifies it
        bool hasPicture = true;
        bool fromStart = true;
        double time = 0;
    };

    // Resolve a time using two adjacent pictures in presentation order, never a nominal
    // frame number. Only a sequential walk from the origin can extend the ordinal index.
    void decodeTime(Reader &reader, Cursor &cursor, double wanted, double until, uint64_t requestId)
    {
        int64_t origin;
        double fps;
        {
            std::lock_guard lock(mutex);
            if (!prefix) return;
            origin = prefix->stamps.front().pts;
            fps = info.fps;
        }
        const bool jump = !cursor.hasPicture || wanted < cursor.time || wanted - cursor.time > 1.;
        if (jump) {
            const long double offset = static_cast<long double>(wanted) / tick;
            const auto pts = static_cast<int64_t>(std::clamp(static_cast<long double>(origin) + std::floor(offset),
                static_cast<long double>(INT64_MIN + 1), static_cast<long double>(INT64_MAX - 2048)));
            if (origin != AV_NOPTS_VALUE && reader.seek(pts)) {
                cursor.ordinal = -1;
                cursor.fromStart = false;
            } else {
                reader.open();
                cursor.fromStart = true;
                cursor.ordinal = 0;
            }
            cursor.hasPicture = reader.nextFrame();
        }
        // Keep a single native lookbehind until the *next* PTS confirms its end.
        // Replaying a long GOP must not allocate and copy cache planes for discarded pictures.
        const auto release = [](AVFrame *p) { av_frame_free(&p); };
        std::unique_ptr<AVFrame, decltype(release)> previous(av_frame_alloc(), release);
        if (!previous) throw std::bad_alloc();
        int previousOrdinal = -1;
        double previousTime = 0, previousDuration = 0;
        const double tolerance = 4 * std::numeric_limits<double>::epsilon() * std::abs(wanted);
        auto keep = [&](double end) {
            if (!previous->data[0] || !(end > previousTime)) return;
            std::unique_lock lock(mutex);
            if (!prefix || generation != requestId) return;
            if (previousOrdinal >= 0) {
                if (cache->contains(previousOrdinal) ||
                    !cache->wants(previousOrdinal, target, info.frameCount, maxFrameBytes)) return;
            } else {
                if (!requestedTime) return;
                if (!sparse) sparse = std::make_unique<TimedFrameCache>(cache->sibling());
                if (sparse->image(previousTime, false)) return;
                const auto [lo, hi] = sparse->timeWindow(*requestedTime, fps, info.frameCount, maxFrameBytes);
                if (previousTime > hi || end <= lo) return;
            }
            lock.unlock();
            auto image = reader.displayFrame(previousOrdinal, previous.get());
            lock.lock();
            if (!prefix || generation != requestId) return;
            if (previousOrdinal >= 0) put(previousOrdinal, std::move(image));
            else {
                maxFrameBytes = std::max(maxFrameBytes, image->bytes);
                sparse->store(previousTime, end, std::move(image), *requestedTime, fps, info.frameCount);
            }
        };
        bool retryFromStart = jump;
        while (cursor.hasPicture && !stopped) {
            const auto s = stamp(reader);
            double t;
            {
                std::lock_guard lock(mutex);
                if (requestId != generation || !prefix || info.indexComplete) return;
                if (cursor.fromStart)
                    appendKnown(cursor.ordinal, s);
                else
                    cursor.ordinal = prefix->uniquePts && s.pts != AV_NOPTS_VALUE ? prefix->findPts(s.pts) : -1;
                if (cursor.ordinal >= 0 && cursor.ordinal < int(prefix->seconds.size()))
                    t = prefix->seconds[size_t(cursor.ordinal)];
                else if (s.pts != AV_NOPTS_VALUE && s.pts >= origin && prefix->uniquePts)
                    t = double(uint64_t(s.pts) - uint64_t(origin)) * tick;
                else
                    return;
            }
            cursor.time = t;
            if (previous->data[0]) {
                keep(t);
                if (t > wanted + tolerance && t >= until) return;
            } else if (t > wanted + tolerance) {
                if (!retryFromStart) return;
                reader.open(); // Some demuxers land on a key beyond the requested PTS.
                cursor.fromStart = true;
                cursor.ordinal = 0;
                cursor.hasPicture = reader.nextFrame();
                retryFromStart = false;
                continue;
            }
            previousOrdinal = cursor.ordinal;
            previousTime = t;
            previousDuration = s.duration > 0 ? s.duration * tick : 1. / fps;
            av_frame_unref(previous.get());
            av_frame_move_ref(previous.get(), reader.frame);
            if (cursor.ordinal >= 0 && cursor.ordinal < INT_MAX) ++cursor.ordinal;
            cursor.hasPicture = reader.nextFrame();
        }
        if (!cursor.hasPicture) keep(previousTime + previousDuration);
    }

    void serveDuringScan(Reader &reader)
    {
        Cursor cursor;
        std::unique_lock lock(mutex);
        while (!stopped && !info.indexComplete && scanError.isEmpty()) {
            const int known = int(prefix->seconds.size());
            const int mapped = requestedTime ? ordinalAt(*requestedTime) : target;
            if (mapped >= 0) cache->prefer();
            const bool haveTarget = mapped >= 0 && mapped < known && cache->contains(mapped);
            std::optional<double> wanted;
            double until = 0.;
            if (requestedTime && !haveTarget && (mapped >= 0 || prefix->uniquePts)) {
                if (!sparse || !sparse->image(*requestedTime, false)) {
                    wanted = requestedTime;
                } else if (mapped < 0) {
                    if (auto batch = sparse->nextBatch(*requestedTime, info.fps, info.durationSeconds,
                                                       info.frameCount, maxFrameBytes)) {
                        wanted = batch->seek;
                        until = batch->until;
                    }
                }
            } else if (!requestedTime && !haveTarget && target >= 0 && target < known) {
                wanted = prefix->seconds[size_t(target)];
            }
            if (!wanted && haveTarget) {
                const int next = cache->nextMissing(target, info.frameCount, maxFrameBytes);
                if (next >= 0 && next < known)
                    wanted = prefix->seconds[size_t(next)];
                else if (next == known && scanningPackets && cursor.fromStart)
                    wanted = prefix->duration; // Learn the next true PTS while the packet scanner runs.
            }
            if (!wanted) {
                changed.wait_for(lock, std::chrono::milliseconds(25));
                continue;
            }
            const auto id = generation;
            const auto before = timingRevision + cache->revision() + (sparse ? sparse->revision() : 0);
            lock.unlock();
            decodeTime(reader, cursor, *wanted, until, id);
            lock.lock();
            if (before == timingRevision + cache->revision() + (sparse ? sparse->revision() : 0) && id == generation)
                changed.wait_for(lock, std::chrono::milliseconds(20));
        }
    }

    void serve(Reader &reader)
    {
        int nextOrdinal = 0;
        while (!stopped) {
            int job;
            uint64_t requestId;
            {
                std::unique_lock lock(mutex);
                job = nextJob();
                if (job < 0) {
                    changed.wait_for(lock, std::chrono::milliseconds(180));
                    continue;
                }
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
                    retain = !cache->contains(ordinal) && cache->wants(ordinal, target, info.frameCount, maxFrameBytes);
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

    void indexAndServe(Reader &reader, bool fast)
    {
        begin(reader);
        if (info.stillImage) {
            // The project reuses ordinal zero regardless of playback time. Let
            // FFmpeg release its buffers too. Reopen only if the cache evicts it.
            reader.close();
            std::unique_lock lock(mutex);
            while (!stopped) {
                changed.wait(lock, [this] { return stopped || nextJob() >= 0; });
                if (stopped) break;
                lock.unlock();
                reader.open();
                if (!reader.nextFrame()) throw std::runtime_error("无法重新读取静态图片");
                auto image = reader.displayFrame(0);
                reader.close();
                lock.lock();
                put(0, std::move(image));
            }
            return;
        }
        scanningPackets = fast && packetIndexCandidate(reader);
        std::thread scanner([&, fast] {
            try { scan(fast); }
            catch (const std::exception &e) {
                std::lock_guard lock(mutex);
                scanError = QString::fromUtf8(e.what());
            }
            changed.notify_all();
        });
        try {
            serveDuringScan(reader);
            {
                std::lock_guard lock(mutex);
                if (!scanError.isEmpty()) throw std::runtime_error(scanError.toStdString());
            }
            if (!stopped) {
                reader.open();
                serve(reader); // The scanner can finish promoting cached islands concurrently.
            }
        } catch (IndexMismatch &) {
            scanner.join();
            throw;
        } catch (...) {
            stopped = true;
            scanner.join();
            throw;
        }
        scanner.join();
    }

    void run() noexcept
    {
        try {
            Reader reader(path, stopped);
            try { reader.open(); }
            catch (...) {
                if (!stopped) {
                    auto report = reader.mediaDetails(false);
                    std::lock_guard lock(mutex);
                    details.swap(report);
                }
                throw;
            }
            try { indexAndServe(reader, true); }
            catch (IndexMismatch &) {
                qCWarning(decodeLog) << "Container index mismatch, rebuilding from decoded frames:" << path;
                {
                    std::lock_guard lock(mutex);
                    info.ready = info.indexComplete = false;
                    ++info.indexRevision;
                    index.reset();
                    sparse.reset();
                    cache->clear();
                }
                reader.open();
                indexAndServe(reader, false);
            }
        } catch (const std::exception &error) {
            const auto message = QString::fromUtf8(error.what());
            if (!stopped) qCCritical(decodeLog) << "Video open/index/decode failed:" << path << message;
            std::lock_guard lock(mutex);
            info.ready = false;
            info.error = message;
            info.fileMissing = dynamic_cast<const MissingMedia *>(&error) != nullptr;
        }
    }

    QString path;
    std::shared_ptr<FrameCacheStream> cache;
    mutable std::mutex mutex;
    std::condition_variable changed;
    std::atomic_bool stopped{false};
    VideoInfo info;
    QJsonObject details;
    QString scanError;
    bool scanningPackets = false;
    // prefix grows under mutex; index is immutable for the entire random-access serving phase.
    std::shared_ptr<Index> prefix;
    std::shared_ptr<const Index> index;
    std::unique_ptr<TimedFrameCache> sparse;
    std::optional<double> requestedTime;
    double tick = 0;
    int target = 0, direction = 0;
    uint64_t generation = 0, timingRevision = 0;
    qint64 maxFrameBytes = 1;
    std::thread worker;
};

VideoSource::VideoSource(const QString &path, qint64 cacheBytes)
    : VideoSource(path, FrameCacheStream::standalone(path, cacheBytes)) {}
VideoSource::VideoSource(const QString &path, std::shared_ptr<FrameCacheStream> cache)
    : impl(std::make_unique<Impl>(path, std::move(cache))) {}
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
        if (impl->info.ready && impl->info.indexComplete)
            frame = std::clamp(frame, 0, impl->info.frameCount - 1);
        direction = std::clamp(direction, -1, 1);
        impl->cache->prefer();
        if (!impl->requestedTime && frame == impl->target && direction == impl->direction) {
            if (!impl->cache->contains(frame)) {
                impl->cache->setTarget(frame);
                impl->changed.notify_all();
            }
            return;
        }
        impl->requestedTime.reset();
        impl->target = std::max(0, frame);
        impl->cache->setTarget(impl->target);
        impl->direction = direction;
        ++impl->generation;
    }
    impl->changed.notify_all();
}

std::shared_ptr<const VideoFrame> VideoSource::image(int frame) const
{
    return impl->cache->image(frame);
}

std::shared_ptr<const VideoFrame> VideoSource::imageAtTime(double seconds, int direction)
{
    if (!std::isfinite(seconds)) return {};
    std::lock_guard lock(impl->mutex);
    if (!impl->info.ready) return {};
    seconds = std::max(0., seconds);
    const int ordinal = impl->ordinalAt(seconds);
    // This estimate only locates the cache budget window. It never identifies a displayed picture.
    const int target = ordinal >= 0 ? ordinal :
        int(std::clamp(seconds * impl->info.fps, 0., double(impl->info.frameCount - 1)));
    if (impl->requestedTime != seconds || impl->target != target || impl->direction != direction) {
        impl->target = target;
        impl->cache->setTarget(target);
        if (ordinal < 0) {
            if (!impl->sparse) impl->sparse = std::make_unique<TimedFrameCache>(impl->cache->sibling());
            impl->sparse->focus(seconds, impl->info.fps, impl->info.frameCount);
        } else {
            impl->cache->prefer();
        }
        impl->direction = direction;
        impl->requestedTime = seconds;
        ++impl->generation;
        impl->changed.notify_all();
    }
    if (ordinal >= 0) {
        if (auto image = impl->cache->image(ordinal)) return image;
        impl->cache->setTarget(ordinal);
        impl->changed.notify_all();
    }
    return impl->sparse ? impl->sparse->image(seconds, true) : nullptr;
}

std::shared_ptr<const VideoFrame> VideoSource::peekImageAtTime(double seconds) const
{
    std::lock_guard lock(impl->mutex);
    const int ordinal = impl->ordinalAt(seconds);
    if (ordinal >= 0)
        if (auto image = impl->cache->peek(ordinal)) return image;
    return impl->sparse ? impl->sparse->image(seconds, false) : nullptr;
}

int VideoSource::frameAtTime(double seconds) const
{
    std::lock_guard lock(impl->mutex);
    return impl->ordinalAt(seconds);
}

double VideoSource::timeAtFrame(int frame) const
{
    std::lock_guard lock(impl->mutex);
    if (!impl->info.ready) return std::numeric_limits<double>::quiet_NaN();
    const auto &ts = impl->timing().seconds;
    if (frame >= int(ts.size()) && !impl->info.indexComplete) return std::numeric_limits<double>::quiet_NaN();
    return ts[size_t(std::clamp(frame, 0, int(ts.size()) - 1))];
}

quint64 VideoSource::cacheRevision() const
{
    std::lock_guard lock(impl->mutex);
    return impl->timingRevision + impl->cache->revision() + (impl->sparse ? impl->sparse->revision() : 0);
}

QVector<std::pair<double, double>> VideoSource::cachedTimeRanges() const
{
    QVector<std::pair<double,double>> result;
    std::lock_guard lock(impl->mutex);
    if (!impl->info.ready) return result;
    const auto &timing = impl->timing();
    const int size = int(timing.seconds.size());
    for (const auto &[first,last] : impl->cache->ranges()) {
        if (first >= size || first < 0) continue;
        const double begin = timing.seconds[size_t(first)];
        const double end = last < size - 1 ? timing.seconds[size_t(last + 1)] :
            impl->info.indexComplete ? timing.duration : timing.seconds.back();
        if (end > begin) result.push_back({begin,end});
    }
    if (!impl->sparse) return result;
    for (auto range : impl->sparse->ranges()) {
        auto it = std::lower_bound(result.begin(), result.end(), range.first,
                                   [](const auto &r, double t) { return r.second < t; });
        while (it != result.end() && it->first <= range.second) {
            range.first = std::min(range.first, it->first);
            range.second = std::max(range.second, it->second);
            it = result.erase(it);
        }
        result.insert(it, range);
    }
    return result;
}

qint64 VideoSource::cachedBytes() const {
    std::lock_guard lock(impl->mutex);
    return impl->cache->bytes() + (impl->sparse ? impl->sparse->bytes() : 0);
}
int VideoSource::cachedFrames() const {
    std::lock_guard lock(impl->mutex);
    return impl->cache->count() + (impl->sparse ? impl->sparse->count() : 0);
}
void VideoSource::setCacheBudget(qint64 bytes)
{
    impl->cache->setStandaloneBudget(bytes);
    impl->changed.notify_all();
}

} // namespace fv
