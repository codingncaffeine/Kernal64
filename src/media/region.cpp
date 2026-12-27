#include "region.h"

#include <algorithm>
#include <iterator>

namespace k64 {

namespace {

// imageHash of the first disk of each such program, in ascending order.
constexpr uint64_t kNeedsNtsc[] = {
#include "region_ntsc.inc"
};
constexpr uint64_t kNeedsPal[] = {
#include "region_pal.inc"
};

template <size_t N> constexpr bool ascending(const uint64_t (&list)[N]) {
    for (size_t i = 1; i < N; ++i)
        if (list[i - 1] >= list[i]) return false;
    return true;
}
static_assert(ascending(kNeedsNtsc) && ascending(kNeedsPal), "the search needs the lists in ascending order");

} // namespace

uint64_t imageHash(const uint8_t* data, size_t size) {
    uint64_t h = 0xCBF29CE484222325u;
    for (size_t i = 0; i < size; ++i) h = (h ^ data[i]) * 0x100000001B3u;
    return h;
}

bool imageNeedsNtsc(const uint8_t* data, size_t size) {
    return std::binary_search(std::begin(kNeedsNtsc), std::end(kNeedsNtsc), imageHash(data, size));
}

bool imageNeedsPal(const uint8_t* data, size_t size) {
    return std::binary_search(std::begin(kNeedsPal), std::end(kNeedsPal), imageHash(data, size));
}

} // namespace k64
