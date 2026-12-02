/* SPDX-License-Identifier: ISC */
#include "frame.h"
#include <string.h>

static const unsigned char snap[] = {0xaa, 0xaa, 0x03, 0, 0, 0};

static int rsn_suite(const unsigned char **list, size_t *remaining, unsigned char selector)
{
    unsigned int count, i;
    int found = 0;
    if (*remaining < 2) return 0;
    count = (*list)[0] + 256U * (*list)[1];
    if (count > (*remaining - 2) / 4) return 0;
    *list += 2;
    *remaining -= 2 + count * 4U;
    for (i = 0; i < count; ++i, *list += 4)
        if (!memcmp(*list, "\x00\x0f\xac", 3) && (*list)[3] == selector)
            found = 1;
    return found;
}

int brcm_frame_candidate(const unsigned char *beacon, size_t length, int secure)
{
    size_t i = 12;
    if (length < i || !!(beacon[10] & 0x10) != !!secure) return 0;
    while (i < length) {
        const unsigned char *body;
        size_t n;
        unsigned int id;
        if (length - i < 2) return 0;
        id = beacon[i++];
        n = beacon[i++];
        if (n > length - i) return 0;
        body = beacon + i;
        i += n;
        if (id != 48) continue;
        if (!secure || n < 6 || memcmp(body, "\x01\x00\x00\x0f\xac\x04", 6)) return 0;
        body += 6;
        n -= 6;
        if (!rsn_suite(&body, &n, 4) || !rsn_suite(&body, &n, 2)) return 0;
        return n == 0 || (n >= 2 && !(body[0] & 0x40));
    }
    return !secure;
}

int brcm_frame_tx_status(const unsigned char *bcdc, size_t length, unsigned long tag)
{
    size_t i = 4, end;
    if (length < 4 || (bcdc[0] >> 4) != 2 || (bcdc[2] & 15))
        return -1;
    end = i + bcdc[3] * 4U;
    if (end > length) return -1;
    while (i < end) {
        unsigned int type = bcdc[i++], n;
        if (type == 255) continue;
        if (i == end) return -1;
        n = bcdc[i++];
        if (n > end - i) return -1;
        if ((type == 4 && n >= 4) || (type == 19 && n == 5)) {
            unsigned long status = bcdc[i] | ((unsigned long)bcdc[i + 1] << 8) |
                                   ((unsigned long)bcdc[i + 2] << 16) | ((unsigned long)bcdc[i + 3] << 24);
            unsigned int count = type == 4 ? 1 : bcdc[i + 4];
            unsigned int distance = ((tag >> 8) - (status >> 8)) & 0xffff;
            /* The BCM43143 echoes the 16-bit host slot and 8-bit sequence.
             * Its TXSTATUS does not echo the host's FIFO selection. */
            if (distance < count && ((status + distance) & 255) == (tag & 255))
                return (status >> 27) & 15;
        }
        i += n;
    }
    return -1;
}

size_t brcm_frame_to_bcdc(unsigned char *out, size_t capacity, const unsigned char *mpdu,
                          size_t length, unsigned char priority)
{
    size_t header, result;
    if (length < 32 || (mpdu[0] != 0x08 && mpdu[0] != 0x88) ||
        (mpdu[1] & 0x87) != 0x01 || (mpdu[22] & 15))
        return 0;
    header = mpdu[0] == 0x88 ? 26 : 24;
    if (length < header + 8 || memcmp(mpdu + header, snap, sizeof(snap)) ||
        (header == 26 && (mpdu[24] & 0x80)))
        return 0;
    result = length - header + 10;
    if (capacity < result)
        return 0;
    out[0] = 0x20;
    out[1] = (header == 26 ? mpdu[24] : priority) & 7;
    out[2] = out[3] = 0;
    memcpy(out + 4, mpdu + 16, 6);
    memcpy(out + 10, mpdu + 10, 6);
    memcpy(out + 16, mpdu + header + 6, result - 16);
    return result;
}

size_t brcm_frame_from_ethernet(unsigned char *out, size_t capacity, const unsigned char *ethernet,
                                size_t length, const unsigned char bssid[6])
{
    if (length < 14 || capacity < 18 || length > capacity - 18 ||
        (ethernet[12] < 6))
        return 0;
    memset(out, 0, 24);
    out[0] = 0x08;
    out[1] = 0x02;
    memcpy(out + 4, ethernet, 6);
    memcpy(out + 10, bssid, 6);
    memcpy(out + 16, ethernet + 6, 6);
    memcpy(out + 24, snap, sizeof(snap));
    memcpy(out + 30, ethernet + 12, length - 12);
    return length + 18;
}
