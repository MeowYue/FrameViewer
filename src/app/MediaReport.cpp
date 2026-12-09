#include "MediaReport.h"
#include "ReviewWindow.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>

namespace fv {
namespace {
const QString unavailable = QStringLiteral("未提供");

QString field(const QJsonObject &object, const QString &key, const QString &unit = {}) {
    const auto value = object.value(key);
    if (value.isString()) return value.toString() + unit;
    if (value.isDouble()) return value.toVariant().toString() + unit;
    return unavailable;
}

QString dimensions(const QJsonObject &track, const QString &x, const QString &y) {
    if (!track.contains(x) || !track.contains(y)) return unavailable;
    return field(track, x) + " × " + field(track, y) + " px";
}

QString bitRate(const QJsonObject &object) {
    if (!object.contains("bitRateBps")) return unavailable;
    const qint64 bps = object.value("bitRateBps").toInteger();
    const QString speed = bps >= 1000000 ? QString::number(bps / 1.e6, 'f', 2) + " Mb/s" :
                                         QString::number(bps / 1000., 'f', 2) + " kb/s";
    return speed + "（" + QString::number(bps) + " bit/s）";
}

QString fps(const QJsonObject &track, const char *key) {
    const QString fraction = track[key].toString();
    const auto parts = fraction.split('/');
    if (parts.size() != 2 || parts.last().toDouble() <= 0) return unavailable;
    return fraction + "（" + QString::number(parts.first().toDouble() / parts.last().toDouble(), 'g', 9) + " fps）";
}

QString duration(const QJsonObject &object) {
    if (!object.contains("durationSeconds")) return unavailable;
    return QString::number(object.value("durationSeconds").toDouble(), 'g', 12) + " s";
}

QString containerFamily(const QJsonObject &metadata) {
    if (!metadata["formatName"].toString().split(',').contains("mp4")) return {};
    const QString brand = metadata["majorBrand"].toString();
    if (brand == "qt  ") return QStringLiteral("QuickTime（MOV）");
    if (brand == "isom" || (brand.size() == 4 && brand.startsWith("iso") && brand[3].isDigit()) ||
        brand == "mp41" || brand == "mp42" || brand == "avc1" || brand == "M4A " ||
        brand == "M4V " || brand == "dash")
        return QStringLiteral("ISO 基础媒体（MP4 家族）");
    return {};
}

void appendStream(QStringList &lines, const QJsonObject &track, int selected) {
    const QString type = track["type"].toString();
    const QString kind = type == "video" ? "视频" : type == "audio" ? "音频" :
                         type == "subtitle" ? "字幕" : type == "data" ? "数据" :
                         type == "attachment" ? "附件" : type;
    const int index = track["index"].toInt();
    QStringList flags;
    if (index == selected) flags << "当前视频";
    if (track["default"].toBool()) flags << "默认";
    const QString suffix = flags.isEmpty() ? QString{} : "（" + flags.join("，") + "）";
    lines << "" << (kind.isEmpty() ? QStringLiteral("媒体") : kind) + "流 #" + QString::number(index) + suffix;
    if (track.contains("id")) lines << "流 ID  " + field(track, "id");
    if (track.contains("title")) lines << "标题  " + field(track, "title");
    if (track.contains("language")) lines << "语言  " + field(track, "language");
    QString codec = field(track, "codec");
    if (track.contains("codecLongName")) codec += "（" + field(track, "codecLongName") + "）";
    lines << "编码  " + codec;
    if (type == "video" || type == "audio") lines << "编码档次（Profile）  " + field(track, "profile");
    lines << "流码率  " + bitRate(track)
          << "时间基  " + field(track, "timeBase") + "    流时长  " + duration(track);
    if (type == "video") {
        lines << "编码尺寸  " + dimensions(track, "codedWidth", "codedHeight")
              << "原始分辨率（解码可见尺寸）  " + dimensions(track, "width", "height")
              << "显示分辨率（校正像素宽高比和方向）  " + dimensions(track, "displayWidth", "displayHeight")
              << "像素宽高比  " + field(track, "sampleAspectRatio") + "    顺时针旋转  " + field(track, "rotationDegrees", "°")
              << "平均帧率  " + fps(track, "averageFrameRate")
              << "标称帧率  " + fps(track, "nominalFrameRate")
              << "像素格式  " + field(track, "pixelFormat") + "    位深  " + field(track, "bitDepth", " bit")
              << "色彩范围  " + field(track, "colorRange") + "    色彩矩阵  " + field(track, "colorSpace")
              << "色彩原色  " + field(track, "colorPrimaries") + "    传递函数  " + field(track, "colorTransfer")
              << "色度位置  " + field(track, "chromaLocation");
        if (index == selected) {
            lines << "解码重排深度  " + field(track, "reorderDepthFrames", " 帧");
            if (track.contains("minPtsIntervalSeconds") && track.contains("maxPtsIntervalSeconds")) {
                const double shortestMs = track["minPtsIntervalSeconds"].toDouble() * 1000.;
                const double longestMs = track["maxPtsIntervalSeconds"].toDouble() * 1000.;
                lines << QString("实测相邻 PTS 间隔  %1 至 %2 ms（%3 个正间隔）")
                         .arg(shortestMs, 0, 'g', 9).arg(longestMs, 0, 'g', 9)
                         .arg(field(track, "ptsIntervalSamples"));
            } else {
                lines << "实测相邻 PTS 间隔  " + unavailable;
            }
        }
    } else if (type == "audio") {
        lines << "采样率  " + field(track, "sampleRateHz", " Hz")
              << "声道数  " + field(track, "channels") + "    声道布局  " + field(track, "channelLayout")
              << "采样格式  " + field(track, "sampleFormat");
    }
}
} // namespace

QStringList mediaReport(const ReviewWindow &window, const QString &projectPath, int firstFrame) {
    const auto &scene = window.scene();
    QStringList lines{"工程", "工程文件  " + (projectPath.isEmpty() ? QStringLiteral("尚未保存") : QFileInfo(projectPath).fileName()),
                      "工程帧率  " + QString::number(scene.fps, 'g', 12) + " fps",
                      "当前工程帧  " + QString::number(scene.frame) + "    时间线起点  " + QString::number(firstFrame),
                      "素材数量  " + QString::number(scene.clips.size())};
    for (int i = 0; i < scene.clips.size(); ++i) {
        const auto &clip = scene.clips[i];
        const auto *source = window.source(i);
        const auto info = source ? source->info() : VideoInfo{};
        const auto metadata = source ? source->mediaDetails() : QJsonObject{};
        const QString status = info.fileMissing ? "文件缺失" : !info.error.isEmpty() ? "读取失败" :
                               info.indexComplete ? "就绪" : info.ready ? "可播放，后台索引中" :
                               metadata.isEmpty() ? "正在读取" : "正在建立帧索引";
        const QString out = clip.out >= 0 ? QString::number(clip.out) :
                            info.indexComplete ? QString::number(info.frameCount - 1) + "（自动）" : "跟随素材末帧";
        lines << "" << "素材 " + sourceTag(i) + " · " + QFileInfo(clip.path).fileName() << "读取状态  " + status;
        if (!info.error.isEmpty()) lines << "错误详情  " + info.error;
        if (info.stillImage) lines << "素材类型  静态图片（覆盖整个工程时间线）";
        else lines << "源帧入点  " + QString::number(clip.in) + "    源帧出点  " + out
                   << "工程起播帧  " + QString::number(clip.offset) + "    相对时间线偏移  " + QString::number(clip.offset - firstFrame);
        if (metadata.isEmpty()) {
            lines << "媒体参数  " + (info.error.isEmpty() ? QStringLiteral("等待读取") : unavailable);
            continue;
        }
        QString container = field(metadata, "formatName");
        if (metadata.contains("formatLongName")) container += "（" + field(metadata, "formatLongName") + "）";
        QString rate = bitRate(metadata);
        if (metadata.contains("bitRateBps")) rate += metadata["bitRateSource"].toString() == "file_size/duration" ?
                " · 由文件大小和容器时长估算" : " · FFmpeg 报告";
        const QString family = containerFamily(metadata);
        lines << "容器格式  " + (family.isEmpty() ? container : family);
        if (!family.isEmpty()) lines << "FFmpeg 解封装器  " + container;
        if (metadata.contains("majorBrand")) lines << "容器主品牌  '" + field(metadata, "majorBrand") + "'";
        QStringList brands;
        for (const auto &brand : metadata["compatibleBrands"].toArray()) brands << "'" + brand.toString() + "'";
        if (!brands.isEmpty()) lines << "兼容品牌  " + brands.join(", ");
        lines << "文件大小  " + field(metadata, "fileSizeBytes", " B")
              << "容器时长  " + duration(metadata) << "文件总码率  " + rate;
        if (info.stillImage) lines << "索引帧数  1";
        else if (info.indexComplete) lines << "索引帧数  " + QString::number(info.frameCount) +
                                 "    视频索引时长  " + QString::number(info.durationSeconds, 'g', 12) + " s";
        else if (info.ready) lines << QString("已确认源帧数  %1    暂估总帧数  %2").arg(info.indexedFrames).arg(info.frameCount);
        const auto tracks = metadata["streams"].toArray();
        lines << "媒体流数量  " + QString::number(tracks.size());
        qsizetype audioTracks = 0;
        for (const auto &entry : tracks)
            if (entry.toObject()["type"].toString() == "audio") ++audioTracks;
        lines << "音轨数量  " + (tracks.isEmpty() ? unavailable : audioTracks == 0 ?
                                  QStringLiteral("0（无音轨）") : QString::number(audioTracks));
        for (const auto &entry : tracks)
            appendStream(lines, entry.toObject(), metadata["videoStreamIndex"].toInt(-1));
    }
    return lines;
}
} // namespace fv
