#include "FrameCacheBuffer.h"
#include "VideoSource.h"

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
}

#include <limits>
#include <stdexcept>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace fv {
std::size_t frameCacheBufferSize(std::size_t bytes) {
    static const auto page = []() -> std::size_t {
#ifdef Q_OS_WIN
        SYSTEM_INFO info{};
        GetSystemInfo(&info);
        return info.dwPageSize;
#else
        return std::size_t(getpagesize());
#endif
    }();
    if (!bytes || bytes > std::numeric_limits<std::size_t>::max() - (page - 1))
        throw std::bad_alloc();
    return (bytes + page - 1) / page * page;
}

std::shared_ptr<std::uint8_t> allocateFrameCacheBuffer(std::size_t bytes) {
    const auto size = frameCacheBufferSize(bytes);
#ifdef Q_OS_WIN
    auto *data = static_cast<std::uint8_t *>(VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!data) throw std::bad_alloc();
    return {data, [](std::uint8_t *p) { VirtualFree(p, 0, MEM_RELEASE); }};
#else
    void *data = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (data == MAP_FAILED) throw std::bad_alloc();
    return {static_cast<std::uint8_t *>(data), [size](std::uint8_t *p) { munmap(p, size); }};
#endif
}

void copyFrameCachePlanes(const AVFrame &decoded, int planeCount, VideoFrame &image) {
    constexpr int alignment = 64;
    const auto format = AVPixelFormat(decoded.format);
    const int bytes = av_image_get_buffer_size(format, image.width, image.height, alignment);
    if (bytes <= 0 || planeCount < 1 || planeCount > 3) throw std::runtime_error("无效的缓存画面尺寸");
    const auto size = frameCacheBufferSize(std::size_t(bytes) + alignment);
    auto storage = allocateFrameCacheBuffer(size);
    std::uint8_t *planes[4]{};
    int strides[4]{};
    if (av_image_fill_arrays(planes, strides, storage.get(), format, image.width, image.height, alignment) != bytes)
        throw std::runtime_error("无法设置缓存图像平面");
    av_image_copy(planes, strides, decoded.data, decoded.linesize, format, image.width, image.height);
    for (int i = 0; i < planeCount; ++i) {
        image.data[i] = planes[i];
        image.stride[i] = strides[i];
    }
    image.bytes = qint64(size);
    image.storage = std::move(storage);
}
} // namespace fv
