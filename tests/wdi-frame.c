/* SPDX-License-Identifier: ISC */
#include "../wdi/frame.h"
#include <assert.h>
#include <string.h>

int main(void)
{
    const unsigned char ap[] = {2, 1, 2, 3, 4, 5};
    const unsigned char eth[] = {0x01,0x80,0xc2,0,0,3, 2,8,7,6,5,4, 0x88,0x8e, 2,0,0,0};
    unsigned char frame[40], bcdc[32];
    unsigned char status[] = {0x20,0,0,2,4,4,0xab,0x04,0,0x21,0xff,0xff};
    unsigned char beacon[] = {0,0,0,0,0,0,0,0,100,0,0x11,0,48,20,1,0,0,15,172,4,
                              1,0,0,15,172,4,1,0,0,15,172,2,0,0};
    size_t len = brcm_frame_from_ethernet(frame, sizeof(frame), eth, sizeof(eth), ap);
    assert(len == 36 && frame[1] == 2);
    assert(!memcmp(frame + 4, eth, 6) && !memcmp(frame + 10, ap, 6) && !memcmp(frame + 16, eth + 6, 6));
    assert(!memcmp(frame + 30, eth + 12, 6));
    assert(!brcm_frame_to_bcdc(bcdc, sizeof(bcdc), frame, len, 4));
    frame[1] = 1;
    memcpy(frame + 4, ap, 6);
    memcpy(frame + 10, eth + 6, 6);
    memcpy(frame + 16, eth, 6);
    assert(brcm_frame_to_bcdc(bcdc, sizeof(bcdc), frame, len, 4) == sizeof(eth) + 4);
    assert(bcdc[0] == 0x20 && bcdc[1] == 4 && !memcmp(bcdc + 4, eth, sizeof(eth)));
    memmove(frame + 26, frame + 24, len - 24);
    frame[0] = 0x88;
    frame[24] = 6;
    frame[25] = 0;
    assert(brcm_frame_to_bcdc(bcdc, sizeof(bcdc), frame, len + 2, 0) == sizeof(eth) + 4 && bcdc[1] == 6);
    assert(!brcm_frame_to_bcdc(bcdc, sizeof(eth) + 3, frame, len + 2, 0));
    assert(!brcm_frame_to_bcdc(bcdc, sizeof(bcdc), frame, 33, 0));
    frame[24] |= 0x80;
    assert(!brcm_frame_to_bcdc(bcdc, sizeof(bcdc), frame, len + 2, 0));
    assert(!brcm_frame_from_ethernet(frame, len - 1, eth, sizeof(eth), ap));
    assert(brcm_frame_tx_status(status, sizeof(status), 0x090004abUL) == 4);
    {
        const unsigned char radio_ack[] = {0x20,0,0,2,4,4,1,0,0,0,255,255};
        assert(brcm_frame_tx_status(radio_ack, sizeof(radio_ack), 0x09000001UL) == 0);
        assert(brcm_frame_tx_status(radio_ack, sizeof(radio_ack), 0x09000002UL) == -1);
    }
    assert(brcm_frame_tx_status(status, sizeof(status), 0x090005abUL) == -1);
    assert(brcm_frame_tx_status(status, sizeof(status) - 1, 0x090004abUL) == -1);
    status[4] = 19; status[5] = 5; status[10] = 2;
    assert(brcm_frame_tx_status(status, sizeof(status), 0x090005acUL) == 4);
    assert(brcm_frame_candidate(beacon, sizeof(beacon), 1));
    assert(!brcm_frame_candidate(beacon, sizeof(beacon), 0));
    assert(!brcm_frame_candidate(beacon, sizeof(beacon) - 1, 1));
    beacon[19] = 2;
    assert(!brcm_frame_candidate(beacon, sizeof(beacon), 1));
    return 0;
}
