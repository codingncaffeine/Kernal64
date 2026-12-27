#include "region.h"

#include <algorithm>
#include <iterator>

namespace k64 {

namespace {

// imageHash of the first disk of each such program, in ascending order.
constexpr uint64_t kNeedsNtsc[] = {
#include "region_ntsc.inc"
};

constexpr bool ascending() {
    for (size_t i = 1; i < std::size(kNeedsNtsc); ++i)
        if (kNeedsNtsc[i - 1] >= kNeedsNtsc[i]) return false;
    return true;
}
static_assert(ascending(), "the search needs the list in ascending order");

} // namespace

uint64_t imageHash(const uint8_t* data, size_t size) {
    uint64_t h = 0xCBF29CE484222325u;
    for (size_t i = 0; i < size; ++i) h = (h ^ data[i]) * 0x100000001B3u;
    return h;
}

bool imageNeedsNtsc(const uint8_t* data, size_t size) {
    return std::binary_search(std::begin(kNeedsNtsc), std::end(kNeedsNtsc), imageHash(data, size));
}

} // namespace k64
