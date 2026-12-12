#include "mirror_packet.h"

#include <assert.h>
#include <stdio.h>

int main(void) {
    assert(mirror_payload_size_valid(MIRROR_MAX_PAYLOAD));
    assert(!mirror_payload_size_valid(MIRROR_MAX_PAYLOAD + 1));
    assert(!mirror_payload_size_valid(UINT32_MAX));
    puts("Mirroring payload size: boundary accepted, out-of-range lengths rejected");

    mirror_span_t sps, pps;
    const unsigned char avc[] = {0, 0, 0, 0, 0, 1, 0, 2, 0x67, 1, 1, 0, 2, 0x68, 2};
    assert(mirror_read_avc_parameters(avc, sizeof(avc), &sps, &pps));
    assert(sps.offset == 8 && sps.length == 2 && pps.offset == 13 && pps.length == 2);
    for (size_t size = 0; size < sizeof(avc); ++size) {
        assert(!mirror_read_avc_parameters(avc, size, &sps, &pps));
    }
    puts("AVC parameters: complete record accepted, all shorter prefixes rejected");

    mirror_span_t hevc_spans[3];
    const unsigned char hevc[0x75 + 21] = {
        [0x75] = 0xa0, 0, 1, 0, 2, 64, 1,
        0xa1, 0, 1, 0, 2, 66, 1,
        0xa2, 0, 1, 0, 2, 68, 1
    };
    assert(mirror_read_hevc_parameters(hevc, sizeof(hevc), hevc_spans));
    assert(hevc_spans[0].length == 2 && hevc_spans[1].length == 2 && hevc_spans[2].length == 2);
    for (size_t size = 0; size < sizeof(hevc); ++size) {
        assert(!mirror_read_hevc_parameters(hevc, size, hevc_spans));
    }
    puts("HEVC parameters: VPS/SPS/PPS accepted, all shorter prefixes rejected");

    mirror_span_t unit;
    const unsigned char nal[] = {0, 0, 0, 2, 0x65, 1};
    const unsigned char excessive[] = {0xff, 0xff, 0xff, 0xff, 0x65, 1};
    assert(mirror_read_nal(nal, sizeof(nal), 0, false, &unit));
    assert(unit.offset == 4 && unit.length == 2);
    assert(!mirror_read_nal(excessive, sizeof(excessive), 0, false, &unit));
    for (size_t size = 0; size < sizeof(nal); ++size) {
        assert(!mirror_read_nal(nal, size, 0, false, &unit));
    }
    puts("NAL lengths: valid span accepted, truncated and out-of-range spans rejected");
}
