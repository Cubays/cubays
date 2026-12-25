#pragma once
#include "service_image_logic.h"

namespace cucu::image {

// WebpFn (service_image_logic.h) on the WebP decoder of Windows (WIC): an optional component on Windows 10, part of
// Windows 11. It gives every frame of an animation complete (measured: blending and disposal done). Any thread.
bool webpFrames(const uint8_t* data, size_t size, uint32_t w, uint32_t h, uint32_t frames,
                const std::function<uint32_t*(uint32_t)>& target, const std::atomic<bool>* cancel, Failure& why);
// JpegFn on the JPEG decoder of Windows, which every Windows has. It answers a file cut off in the middle with success and
// grey rows (measured): the reader has looked for the end mark. Any thread.
bool jpegRows(const uint8_t* data, size_t size, uint32_t w, uint32_t h, uint32_t* strip, uint32_t rows,
              const std::function<void(uint32_t, uint32_t)>& got, const std::atomic<bool>* cancel, Failure& why);

} // namespace cucu::image
