#ifndef FIREPLAY_MIRROR_PACKET_LIMITS_H
#define FIREPLAY_MIRROR_PACKET_LIMITS_H

/* Bound the allocation per video packet, with room for large 4K access units. */
#define MIRROR_MAX_PAYLOAD (16u * 1024u * 1024u)
#define MIRROR_MAX_ACCESS_UNIT (MIRROR_MAX_PAYLOAD + 3u * (65535u + 4u))

#endif
