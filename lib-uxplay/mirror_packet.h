#ifndef FIREPLAY_MIRROR_PACKET_H
#define FIREPLAY_MIRROR_PACKET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Bound the allocation per video packet, with room for large 4K access units. */
#define MIRROR_MAX_PAYLOAD (16u * 1024u * 1024u)

typedef struct {
    size_t offset;
    size_t length;
} mirror_span_t;

static inline bool mirror_payload_size_valid(uint32_t length) {
    return length <= MIRROR_MAX_PAYLOAD;
}

static inline bool mirror_read_parameter(const unsigned char *data, size_t size,
                                         size_t offset, size_t min_length, mirror_span_t *span) {
    if (offset > size || size - offset < 2) return false;
    size_t length = ((size_t)data[offset] << 8) | data[offset + 1];
    offset += 2;
    if (length < min_length || length > size - offset) return false;
    *span = (mirror_span_t){offset, length};
    return true;
}

static inline bool mirror_read_avc_parameters(const unsigned char *data, size_t size,
                                              mirror_span_t *sps, mirror_span_t *pps) {
    return mirror_read_parameter(data, size, 6, 1, sps) &&
           mirror_read_parameter(data, size, sps->offset + sps->length + 1, 1, pps);
}

static inline bool mirror_read_hevc_parameters(const unsigned char *data, size_t size,
                                               mirror_span_t parameters[3]) {
    size_t offset = 0x75;
    for (unsigned i = 0; i < 3; ++i) {
        if (offset > size || size - offset < 5 ||
            data[offset] != 0xa0 + i || data[offset + 1] != 0 || data[offset + 2] != 1 ||
            !mirror_read_parameter(data, size, offset + 3, 2, &parameters[i])) return false;
        offset = parameters[i].offset + parameters[i].length;
    }
    return true;
}

static inline bool mirror_read_nal(const unsigned char *data, size_t size, size_t offset,
                                   bool hevc, mirror_span_t *span) {
    if (offset > size || size - offset < 4) return false;
    uint32_t length = ((uint32_t)data[offset] << 24) | ((uint32_t)data[offset + 1] << 16) |
                      ((uint32_t)data[offset + 2] << 8) | data[offset + 3];
    offset += 4;
    if (length < (hevc ? 2u : 1u) || length > size - offset || (data[offset] & 0x80)) return false;
    *span = (mirror_span_t){offset, length};
    return true;
}

#endif
