#include "video_parameter_sets.h"

#include <cassert>
#include <cstdio>

int main() {
    fireplay::VideoParameterSets sets;
    const uint8_t avc[] = {0, 0, 0, 1, 0x67, 1, 0, 0, 1, 0x68, 2, 0, 0, 1, 0x65, 3};
    assert(sets.observe(avc, sizeof(avc), false));
    assert((sets.csd() == std::vector<uint8_t>{0, 0, 0, 1, 0x67, 1, 0, 0, 0, 1, 0x68, 2}));
    std::puts("AVC: mixed start codes, CSD excludes IDR");

    const uint8_t new_sps[] = {0, 0, 1, 0x67, 4};
    assert(!sets.observe(new_sps, sizeof(new_sps), false));
    assert(sets.csd()[5] == 4 && sets.csd().back() == 2);
    const auto previous = sets.csd();
    const uint8_t short_pps[] = {0, 0, 1, 0x68};
    assert(!sets.observe(short_pps, sizeof(short_pps), false));
    assert(!sets.observe(avc, -1, false));
    std::vector<uint8_t> oversized(65540, 0xff);
    oversized[0] = oversized[1] = 0;
    oversized[2] = 1;
    oversized[3] = 0x68;
    assert(!sets.observe(oversized.data(), static_cast<int>(oversized.size()), false));
    assert(sets.csd() == previous);
    std::puts("AVC: parameter change, truncated, negative and oversized input");

    sets.clear();
    const uint8_t hevc[] = {0, 0, 1, 64, 1, 5, 0, 0, 1, 66, 1, 6, 0, 0, 1, 68, 1, 7,
                            0, 0, 1, 38, 1, 8};
    assert(sets.observe(hevc, sizeof(hevc), true));
    assert((sets.csd() == std::vector<uint8_t>{0, 0, 0, 1, 64, 1, 5, 0, 0, 0, 1, 66, 1, 6,
                                               0, 0, 0, 1, 68, 1, 7}));
    std::puts("HEVC: VPS, SPS and PPS retained in order, IDR excluded");
}
