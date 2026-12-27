#pragma once
// Which disk images need one video standard although their names do not say so.

#include <cstddef>
#include <cstdint>

namespace k64 {

// FNV-1a, 64 bits, of a whole image file.
uint64_t imageHash(const uint8_t* data, size_t size);

// True when the image starts on an NTSC machine and not on a PAL one.
bool imageNeedsNtsc(const uint8_t* data, size_t size);

// True when the image starts on a PAL machine and not on an NTSC one.
bool imageNeedsPal(const uint8_t* data, size_t size);

} // namespace k64
