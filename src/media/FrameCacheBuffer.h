#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

struct AVFrame;

namespace fv {
struct VideoFrame;

// Large frame buffers should give committed pages back to the OS at eviction
// time, while the codec stays open and can immediately seek somewhere else.
std::size_t frameCacheBufferSize(std::size_t bytes);
std::shared_ptr<std::uint8_t> allocateFrameCacheBuffer(std::size_t bytes);
void copyFrameCachePlanes(const AVFrame &decoded, int planeCount, VideoFrame &image);
} // namespace fv
