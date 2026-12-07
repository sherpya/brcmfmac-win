/* SPDX-License-Identifier: ISC */
#ifndef BRCMF_WIFI_H
#define BRCMF_WIFI_H

#include <ndis.h>

struct brcm_usb;
struct brcm_wifi;

#ifdef BRCMF_WDI
void brcm_trace_up_rejected(LONG firmware_status, NTSTATUS query_status, ULONG radio_mask);
#endif

/* The command worker serializes open, OIDs and filter updates at PASSIVE_LEVEL.
 * A separate PASSIVE_LEVEL worker owns RX. Stop both workers before close. */
NTSTATUS brcm_wifi_open(struct brcm_usb *usb, struct brcm_wifi **out, UCHAR mac[6]);
NTSTATUS brcm_wifi_reset(struct brcm_wifi *wifi);
NTSTATUS brcm_wifi_scan(struct brcm_wifi *wifi, BOOLEAN passive, const UCHAR *ssid, UCHAR length);
NTSTATUS brcm_wifi_scan_status(struct brcm_wifi *wifi);
NTSTATUS brcm_wifi_radio(struct brcm_wifi *wifi, BOOLEAN off);
NTSTATUS brcm_wifi_channels(struct brcm_wifi *wifi, UCHAR channels[14], ULONG *count);
ULONG brcm_wifi_frequency_khz(ULONG channel);
/* 2.4 GHz legacy rates in units of 500 kb/s. */
extern const UCHAR brcm_wifi_legacy_rates[12];
struct brcm_tx_signal_probe {
    NTSTATUS get_status, enable_status, readback_status, restore_status;
    LONG get_bcme, enable_bcme;
    ULONG original, enabled, mode;
    NTSTATUS mode_status;
};
NTSTATUS brcm_wifi_probe_tx_signals(struct brcm_wifi *wifi, struct brcm_tx_signal_probe *result);
NTSTATUS brcm_wifi_tx_signals(struct brcm_wifi *wifi, ULONG flags);
NTSTATUS brcm_wifi_associate(struct brcm_wifi *wifi, const UCHAR *ssid, ULONG length,
                             const UCHAR bssid[6], BOOLEAN secure, BOOLEAN exclude_unencrypted, const UCHAR *pmkid);
NTSTATUS brcm_wifi_leave(struct brcm_wifi *wifi);
NTSTATUS brcm_wifi_association_status(struct brcm_wifi *wifi, UCHAR bssid[6]);
struct brcm_assoc_frames {
    ULONG info_bytes, declared_req, declared_resp, req_bytes, resp_bytes;
    USHORT response_aid;
    BOOLEAN reassoc, wmm;
    UCHAR request[2304], response[2304];
};
NTSTATUS brcm_wifi_assoc_frames(struct brcm_wifi *wifi, struct brcm_assoc_frames *frames);
#define BRCMF_CCMP_KEY_SIZE 16
NDIS_STATUS brcm_wifi_station_key(struct brcm_wifi *wifi, BOOLEAN add, BOOLEAN pairwise, ULONG id,
                                  const UCHAR peer[6], const UCHAR *material, ULONG length, const UCHAR *rsc);
void brcm_wifi_end_scan(struct brcm_wifi *wifi, NTSTATUS reason);
/* Called at PASSIVE_LEVEL with a stable view of the completed scan cache.
 * The callback must not re-enter the station or retain the pointers. */
typedef NTSTATUS brcm_bss_visitor(void *context, const UCHAR bssid[6], ULONG frequency_khz, LONG rssi,
                                  const UCHAR *beacon_body, ULONG length);
NTSTATUS brcm_wifi_visit_bss(struct brcm_wifi *wifi, brcm_bss_visitor *visit, void *context);
void brcm_wifi_close(struct brcm_wifi *wifi);
NDIS_STATUS brcm_wifi_oid(struct brcm_wifi *wifi, BOOLEAN set, NDIS_OID oid, PVOID data, ULONG length, PULONG used,
                          PULONG needed);
NDIS_STATUS brcm_wifi_filter(struct brcm_wifi *wifi, ULONG filter, const UCHAR *multicast, ULONG count);
BOOLEAN brcm_wifi_rx(struct brcm_wifi *wifi, PUCHAR *frame, PULONG length, PBOOLEAN connected, PBOOLEAN link_changed);
NTSTATUS brcm_wifi_rate(struct brcm_wifi *wifi, PULONG speed_100bps);

extern const NDIS_OID brcm_wifi_oids[];
extern const UINT brcm_wifi_oid_count;

#endif
