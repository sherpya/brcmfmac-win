/* SPDX-License-Identifier: ISC */
#pragma once
#include <stddef.h>

/* Three-address infrastructure frames with an RFC 1042 SNAP header.
 * The transmit result includes the four-byte BCDC v2 data header. */
size_t brcm_frame_to_bcdc(unsigned char *out, size_t capacity, const unsigned char *mpdu,
                          size_t length, unsigned char priority);
size_t brcm_frame_from_ethernet(unsigned char *out, size_t capacity, const unsigned char *ethernet,
                                size_t length, const unsigned char bssid[6]);
int brcm_frame_tx_status(const unsigned char *bcdc, size_t length, unsigned long tag);
int brcm_frame_candidate(const unsigned char *beacon, size_t length, int secure);
