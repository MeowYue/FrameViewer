// Re-time complete, closed GOPs of the numbered diagnostic clip without re-encoding.
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <cstdio>
#include <new>
#include <stdexcept>

extern "C" {
#include <libavformat/avformat.h>
}

namespace {
void check(int result) {
    if (result < 0) {
        char message[AV_ERROR_MAX_STRING_SIZE]{};
        av_strerror(result, message, sizeof(message));
        throw std::runtime_error(message);
    }
}

struct Media {
    AVFormatContext *input = nullptr;
    AVFormatContext *output = nullptr;
    AVPacket *packet = av_packet_alloc();
    ~Media() {
        av_packet_free(&packet);
        avformat_close_input(&input);
        if (output) {
            avio_closep(&output->pb);
            avformat_free_context(output);
        }
    }
};

void makeClip(const QString &source, const QString &dest, int first, int count, int fps) {
    Media media;
    if (!media.packet) throw std::bad_alloc();
    const auto name = dest.toUtf8();
    check(avformat_open_input(&media.input, source.toUtf8().constData(), nullptr, nullptr));
    check(avformat_find_stream_info(media.input, nullptr));
    const int index = av_find_best_stream(media.input, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    check(index);
    const auto *original = media.input->streams[index];
    check(avformat_alloc_output_context2(&media.output, nullptr, "mp4", name.constData()));
    auto *track = avformat_new_stream(media.output, nullptr);
    if (!track) throw std::bad_alloc();
    check(avcodec_parameters_copy(track->codecpar, original->codecpar));
    track->time_base = {1, fps};
    track->avg_frame_rate = {fps, 1};
    check(avio_open(&media.output->pb, name.constData(), AVIO_FLAG_WRITE));
    check(avformat_write_header(media.output, nullptr));

    auto *packet = media.packet;
    int videoPacket = 0;
    int64_t origin = 0;
    while (videoPacket < first + count) {
        check(av_read_frame(media.input, packet));
        if (packet->stream_index == index) {
            if (videoPacket == first) {
                if (!(packet->flags & AV_PKT_FLAG_KEY)) throw std::runtime_error("Expected closed GOP boundary");
                origin = packet->pts;
            }
            if (videoPacket >= first) {
                // Decode and presentation timestamps can differ for B pictures.
                // Convert both to frame numbers on the 60 fps source clock first.
                packet->pts = av_rescale_q(packet->pts - origin, original->time_base, {1, 60});
                packet->dts = av_rescale_q(packet->dts - origin, original->time_base, {1, 60});
                packet->duration = 1;
                av_packet_rescale_ts(packet, {1, fps}, track->time_base);
                packet->stream_index = track->index;
                packet->pos = -1;
                check(av_write_frame(media.output, packet));
            }
            ++videoPacket;
        }
        av_packet_unref(packet);
    }
    check(av_write_trailer(media.output));
    check(avio_closep(&media.output->pb));
}
} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() != 3) return 2;
    try {
        const QDir dir(args[2]);
        if (!dir.mkpath(".")) throw std::runtime_error("Could not create test media directory");
        QTemporaryDir stage(dir.filePath(".media-XXXXXX"));
        if (!stage.isValid()) throw std::runtime_error("Could not stage test media");
        struct Clip { const char *name; int first, count, fps; };
        const Clip clips[] = {{"frame24.mp4", 0, 240, 24}, {"frame60.mp4", 0, 600, 60},
                              {"reference24.mp4", 120, 120, 24}, {"long24.mp4", 240, 480, 24}};
        for (const auto &clip : clips)
            makeClip(args[1], stage.filePath(clip.name), clip.first, clip.count, clip.fps);
        for (const auto &clip : clips) {
            const auto dest = dir.filePath(clip.name);
            if (QFile::exists(dest) && !QFile::remove(dest)) throw std::runtime_error("Could not replace test clip");
            if (!QFile::rename(stage.filePath(clip.name), dest)) throw std::runtime_error("Could not publish test clip");
        }
    } catch (const std::exception &e) {
        std::fprintf(stderr, "Preparing review test media: %s\n", e.what());
        return 1;
    }
    return 0;
}
