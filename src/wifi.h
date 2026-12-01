/* SPDX-License-Identifier: ISC */
#ifndef BRCMF_WIFI_H
#define BRCMF_WIFI_H

#include <ndis.h>

struct brcm_usb;
struct brcm_wifi;

/* The command worker serializes open, OIDs and filter updates at PASSIVE_LEVEL.
 * A separate PASSIVE_LEVEL worker owns RX. Stop both workers before close. */
NTSTATUS brcm_wifi_open(struct brcm_usb *usb, struct brcm_wifi **out, UCHAR mac[6]);
NTSTATUS brcm_wifi_reset(struct brcm_wifi *wifi);
void brcm_wifi_close(struct brcm_wifi *wifi);
NDIS_STATUS brcm_wifi_oid(struct brcm_wifi *wifi, BOOLEAN set, NDIS_OID oid, PVOID data, ULONG length, PULONG used,
                          PULONG needed);
NDIS_STATUS brcm_wifi_filter(struct brcm_wifi *wifi, ULONG filter, const UCHAR *multicast, ULONG count);
BOOLEAN brcm_wifi_rx(struct brcm_wifi *wifi, PUCHAR *frame, PULONG length, PBOOLEAN connected, PBOOLEAN link_changed);
NTSTATUS brcm_wifi_rate(struct brcm_wifi *wifi, PULONG speed_100bps);

extern const NDIS_OID brcm_wifi_oids[];
extern const UINT brcm_wifi_oid_count;

#endif
