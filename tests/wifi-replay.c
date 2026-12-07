/* SPDX-License-Identifier: ISC
 * User-mode replay of the production BCDC/OID code. The stubbed EP0
 * represents a BCM43143, and all mock kernel calls execute on one thread.
 * Build flags and the XP DDK overlay come from the normal amd64 Makefile.
 */
#include "wifi.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

/* The amd64 DDK normally reads the kernel shared-data virtual address. */
#undef KeQueryInterruptTime
static ULONGLONG test_time = 1000000000ULL;
#define KeQueryInterruptTime() test_time
#include "wifi.c"

void *NTAPI ExAllocatePoolWithTag(POOL_TYPE pool, SIZE_T length, ULONG tag)
{
    (void)pool;
    (void)tag;
    return malloc(length);
}
void NTAPI ExFreePoolWithTag(void *p, ULONG tag)
{
    (void)tag;
    free(p);
}
ULONG DbgPrint(const char *format, ...)
{
    (void)format;
    return 0;
}
SIZE_T NTAPI RtlCompareMemory(const void *p, const void *q, SIZE_T length)
{
    const UCHAR *a = p, *b = q;
    SIZE_T i = 0;
    while (i < length && a[i] == b[i])
        ++i;
    return i;
}
void NTAPI KeInitializeMutex(PRKMUTEX m, ULONG level)
{
    (void)m;
    (void)level;
}
LONG NTAPI KeReleaseMutex(PRKMUTEX m, BOOLEAN wait)
{
    (void)m;
    (void)wait;
    return 0;
}
NTSTATUS NTAPI KeWaitForSingleObject(PVOID obj, KWAIT_REASON why, KPROCESSOR_MODE mode, BOOLEAN alertable,
                                     PLARGE_INTEGER time)
{
    (void)obj;
    (void)why;
    (void)mode;
    (void)alertable;
    (void)time;
    return STATUS_SUCCESS;
}
NTSTATUS NTAPI KeDelayExecutionThread(KPROCESSOR_MODE mode, BOOLEAN alertable, PLARGE_INTEGER time)
{
    (void)mode;
    (void)alertable;
    (void)time;
    return STATUS_SUCCESS;
}

struct brcm_usb {
    struct brcm_bcdc sent;
    USHORT scan_id;
    struct brcm_wsec_key key;
    ULONG wpa_auth, rsn_len;
    UCHAR rsn[40];
    struct brcm_pmk_list pmkids;
    BOOLEAN stale_once, deny_next, fixed_assoc_fields;
    ULONG radio_mask, up_count, radio_queries, radio_writes;
    ULONG mpc, mpc_reads, mpc_writes;
    BOOLEAN reject_up, reject_disassoc, reject_radio;
};

NTSTATUS brcm_usb_control(struct brcm_usb *usb, BOOLEAN read, PVOID buffer, ULONG length, PULONG actual)
{
    struct brcm_bcdc *msg = buffer;
    static const UCHAR mac[6] = {2, 1, 2, 3, 4, 5};
    *actual = length;
    if (!read) {
        assert(length >= BCDC_HEADER_SIZE && length <= BCDC_TX_LIMIT);
        memcpy(&usb->sent, msg, length);
        if (msg->cmd == BRCMF_C_SET_VAR) {
            if (!strcmp((char *)msg->payload, "wpa_auth"))
                usb->wpa_auth = get_le32(msg->payload + sizeof("wpa_auth"));
            if (!strcmp((char *)msg->payload, "wpaie")) {
                usb->rsn_len = msg->length - sizeof("wpaie");
                assert(usb->rsn_len <= sizeof(usb->rsn));
                memcpy(usb->rsn, msg->payload + sizeof("wpaie"), usb->rsn_len);
            }
            if (!strcmp((char *)msg->payload, "pmkid_info")) {
                assert(msg->length == sizeof("pmkid_info") + sizeof(usb->pmkids));
                memcpy(&usb->pmkids, msg->payload + sizeof("pmkid_info"), sizeof(usb->pmkids));
            }
            if (!strcmp((char *)msg->payload, "escan")) {
                struct brcm_escan_request scan;
                memcpy(&scan, msg->payload + sizeof("escan"), sizeof(scan));
                assert(scan.version == 1 && scan.action == 1 && scan.probes == -1);
                usb->scan_id = scan.sync_id;
            }
            if (!strcmp((char *)msg->payload, "wsec_key"))
                memcpy(&usb->key, msg->payload + sizeof("wsec_key"), sizeof(usb->key));
        }
    } else {
        memcpy(msg, &usb->sent, BCDC_HEADER_SIZE);
        if (usb->stale_once) {
            msg->flags -= 1U << 16;
            usb->stale_once = FALSE;
            *actual = BCDC_HEADER_SIZE;
            return STATUS_SUCCESS;
        }
        if (usb->deny_next) {
            msg->flags |= 1;
            msg->status = (ULONG)-1;
            usb->deny_next = FALSE;
        }
        memset(msg->payload, 0, length - BCDC_HEADER_SIZE);
        if (msg->cmd == BRCMF_C_UP) {
            ++usb->up_count;
            if (usb->radio_mask || usb->reject_up) {
                msg->flags |= 1;
                msg->status = usb->radio_mask ? (ULONG)BRCMF_BCME_RADIOOFF : (ULONG)-1;
            }
        } else if (msg->cmd == BRCMF_C_DISASSOC && usb->reject_disassoc) {
            msg->flags |= 1;
            msg->status = (ULONG)-1;
        } else if (msg->cmd == BRCMF_C_GET_RADIO) {
            ++usb->radio_queries;
            memcpy(msg->payload, &usb->radio_mask, sizeof(usb->radio_mask));
        } else if (msg->cmd == BRCMF_C_SET_RADIO) {
            ULONG value = get_le32(usb->sent.payload);
            ULONG mask = value >> 16;
            ++usb->radio_writes;
            assert(mask == BRCMF_RADIO_SW_DISABLE);
            if (usb->reject_radio) {
                msg->flags |= 1;
                msg->status = (ULONG)-1;
            } else {
                usb->radio_mask = (usb->radio_mask & ~mask) | (value & mask);
            }
        } else if (msg->cmd == BRCMF_C_GET_VAR && !strcmp((char *)usb->sent.payload, "mpc")) {
            ++usb->mpc_reads;
            memcpy(msg->payload, &usb->mpc, sizeof(usb->mpc));
        } else if (msg->cmd == BRCMF_C_SET_VAR && !strcmp((char *)usb->sent.payload, "mpc")) {
            ++usb->mpc_writes;
            usb->mpc = get_le32(usb->sent.payload + sizeof("mpc"));
            if (!usb->mpc)
                usb->radio_mask &= ~BRCMF_RADIO_MPC_DISABLE;
        } else if (msg->cmd == BRCMF_C_GET_VAR && !strcmp((char *)usb->sent.payload, "cur_etheraddr")) {
            memcpy(msg->payload, mac, 6);
            *actual = BCDC_HEADER_SIZE + 6;
        } else if (msg->cmd == BRCMF_C_GET_VAR && !strcmp((char *)usb->sent.payload, "assoc_info")) {
            ULONG sizes[] = {4, 3};
            assert(length >= BCDC_HEADER_SIZE + 512);
            if (usb->fixed_assoc_fields) {
                sizes[0] += 4;
                sizes[1] += 6;
                msg->payload[12] = msg->payload[22] = 0x11;
                msg->payload[14] = 10;
                msg->payload[26] = 7;
                msg->payload[27] = 0xc0;
            } else {
                *actual = BCDC_HEADER_SIZE + sizeof(sizes);
            }
            memcpy(msg->payload, sizes, sizeof(sizes));
        } else if (msg->cmd == BRCMF_C_GET_VAR && !strcmp((char *)usb->sent.payload, "assoc_req_ies")) {
            memcpy(msg->payload, "\x01\x02\x82\x84", 4);
            *actual = BCDC_HEADER_SIZE + 4;
        } else if (msg->cmd == BRCMF_C_GET_VAR && !strcmp((char *)usb->sent.payload, "assoc_resp_ies")) {
            memcpy(msg->payload, "\x01\x01\x82", 3);
            *actual = BCDC_HEADER_SIZE + 3;
        }
    }
    return STATUS_SUCCESS;
}

static ULONG make_event(UCHAR *packet, ULONG type, ULONG status, ULONG payload)
{
    UCHAR *p = packet + 4;
    packet[0] = 0x20;
    p[12] = 0x88;
    p[13] = 0x6c;
    p[14] = 0x80;
    p[15] = 1;
    p[19] = 0;
    p[20] = 0x10;
    p[21] = 0x18;
    p[23] = 1;
    p[31] = (UCHAR)type;
    p[35] = (UCHAR)status;
    p[46] = (UCHAR)(payload >> 8);
    p[47] = (UCHAR)payload;
    return 4 + EVENT_HEADER_SIZE + payload;
}

static void check_wzc_capabilities(struct brcm_wifi *w, struct brcm_usb *usb)
{
    ULONG cap[10], used, needed, mode;
    ULONG pmkid_header = FIELD_OFFSET(NDIS_802_11_PMKID, BSSIDInfo);
    struct {
        ULONG length, count;
        BSSID_INFO entries[BRCMF_MAX_PMKIDS];
    } list = {0}, reply;
    NDIS_802_11_SSID ssid = {4, "test"};
    UCHAR wildcard[6] = {255, 255, 255, 255, 255, 255};
    NDIS_802_11_RATES_EX rates;

    memset(rates, 0xff, sizeof(rates));
    assert(!brcm_wifi_oid(w, FALSE, OID_802_11_SUPPORTED_RATES, rates, sizeof(rates), &used, &needed));
    assert(used == 16 && !memcmp(rates, brcm_wifi_legacy_rates, 12) && !get_le32(rates + 12));
    assert(brcm_wifi_frequency_khz(1) == 2412000 && brcm_wifi_frequency_khz(13) == 2472000);
    assert(brcm_wifi_frequency_khz(14) == 2484000 && !brcm_wifi_frequency_khz(15));
    assert(brcm_wifi_oid(w, FALSE, OID_802_11_CAPABILITY, cap, 24, &used, &needed) == NDIS_STATUS_BUFFER_TOO_SHORT &&
           needed == sizeof(cap));
    assert(!brcm_wifi_oid(w, FALSE, OID_802_11_CAPABILITY, cap, sizeof(cap), &used, &needed));
    assert(cap[0] == used && used == sizeof(cap) && cap[1] == 2);
    assert(cap[2] >= 3 && cap[2] <= 16 && cap[3] == 3);
    assert(cap[4] == 0 && cap[5] == 1 && cap[6] == 6 && cap[7] == 6 && cap[8] == 7 && cap[9] == 6);
    mode = Ndis802_11AuthModeWPAPSK;
    assert(brcm_wifi_oid(w, TRUE, OID_802_11_AUTHENTICATION_MODE, &mode, 4, &used, &needed) ==
           NDIS_STATUS_NOT_SUPPORTED);
    assert(brcm_wifi_oid(w, FALSE, OID_802_11_PMKID, &reply, sizeof(reply), &used, &needed) ==
           NDIS_STATUS_INVALID_DATA);
    mode = Ndis802_11AuthModeWPA2;
    assert(!brcm_wifi_oid(w, TRUE, OID_802_11_AUTHENTICATION_MODE, &mode, 4, &used, &needed));
    mode = Ndis802_11Encryption3Enabled;
    assert(!brcm_wifi_oid(w, TRUE, OID_802_11_ENCRYPTION_STATUS, &mode, 4, &used, &needed));
    list.length = sizeof(list);
    list.count = BRCMF_MAX_PMKIDS + 1;
    assert(brcm_wifi_oid(w, TRUE, OID_802_11_PMKID, &list, sizeof(list), &used, &needed) == NDIS_STATUS_INVALID_DATA);
    --list.count;
    list.entries[0].BSSID[0] = 2;
    list.entries[0].PMKID[15] = 42;
    assert(brcm_wifi_oid(w, TRUE, OID_802_11_PMKID, &list, sizeof(list) - 1, &used, &needed) ==
               NDIS_STATUS_INVALID_LENGTH &&
           needed == sizeof(list));
    assert(!brcm_wifi_oid(w, TRUE, OID_802_11_PMKID, &list, sizeof(list), &used, &needed));
    assert(used == sizeof(list) && usb->pmkids.count == BRCMF_MAX_PMKIDS);
    assert(brcm_wifi_oid(w, FALSE, OID_802_11_PMKID, &reply, pmkid_header, &used, &needed) ==
               NDIS_STATUS_BUFFER_TOO_SHORT &&
           needed == sizeof(list));
    list.count = 0;
    list.length = pmkid_header;
    usb->deny_next = TRUE;
    assert(brcm_wifi_oid(w, TRUE, OID_802_11_PMKID, &list, list.length, &used, &needed) == NDIS_STATUS_FAILURE);
    assert(!brcm_wifi_oid(w, FALSE, OID_802_11_PMKID, &reply, sizeof(reply), &used, &needed));
    assert(used == sizeof(list) && reply.count == BRCMF_MAX_PMKIDS &&
           !memcmp(reply.entries, list.entries, sizeof(list.entries)));
    assert(!brcm_wifi_oid(w, TRUE, OID_802_11_BSSID, list.entries[0].BSSID, 6, &used, &needed));
    assert(!brcm_wifi_oid(w, TRUE, OID_802_11_SSID, &ssid, sizeof(ssid), &used, &needed));
    assert(usb->wpa_auth == 0x40 && usb->rsn_len == 40 && usb->rsn[1] == 38 && usb->rsn[19] == 1 && usb->rsn[22] == 1 &&
           usb->rsn[39] == 42);
    assert(!brcm_wifi_oid(w, TRUE, OID_802_11_PMKID, &list, list.length, &used, &needed));
    assert(usb->pmkids.count == 0);
    assert(!brcm_wifi_oid(w, FALSE, OID_802_11_PMKID, &reply, sizeof(reply), &used, &needed));
    assert(reply.length == pmkid_header && used == pmkid_header && !reply.count);
    assert(!brcm_wifi_oid(w, TRUE, OID_802_11_BSSID, wildcard, 6, &used, &needed));
}

static NTSTATUS check_bss(void *context, const UCHAR bssid[6], ULONG khz, LONG rssi, const UCHAR *body, ULONG length)
{
    ++*(ULONG *)context;
    assert(bssid[0] == 2 && khz == 2462000 && rssi == -47);
    assert(length == 18 && !memcmp(body + 12, "\0\4test", 6));
    return STATUS_SUCCESS;
}

static void check_station_up(ULONG mask, BOOLEAN reject_up, NTSTATUS expected, ULONG ups, ULONG writes)
{
    struct brcm_usb usb = {0};
    struct brcm_wifi *w = NULL;
    UCHAR mac[6];
    usb.radio_mask = mask;
    usb.mpc = 1;
    usb.reject_up = reject_up;
    assert(brcm_wifi_open(&usb, &w, mac) == expected);
    assert(usb.up_count == ups && usb.radio_writes == writes);
    assert(usb.radio_queries == (ULONG)!!(mask || reject_up));
    if (mask == 4 || mask == 5) {
        assert(usb.mpc_reads == 1 && usb.mpc_writes == 2);
        assert(usb.radio_mask == 0);
    } else {
        assert(!usb.mpc_reads && !usb.mpc_writes);
        assert(usb.radio_mask == (writes ? (mask & ~BRCMF_RADIO_SW_DISABLE) : mask));
    }
    assert(usb.mpc == 1);
    assert((w != NULL) == NT_SUCCESS(expected));
    brcm_wifi_close(w);
}

/* Run the production WDI scan loop over the same firmware model. The adapter
 * and command stand in for WDK objects; no WDI TLVs are generated here. */
#define BRCM_WDI_ADAPTER_H
struct adapter {
    struct brcm_wifi *wifi;
};
struct command {
    struct adapter *adapter;
    volatile LONG cancelled;
};
enum scan_case { SCAN_COMPLETE, SCAN_QUIET, SCAN_CANCEL, SCAN_INPUT_ERROR, SCAN_LATE_COMPLETE };
static enum scan_case scenario;
static unsigned polls;
static struct command *test_command;
static void brcm_trace_scan(struct command *c, const char *stage, NTSTATUS status)
{
    (void)c;
    (void)stage;
    (void)status;
}
static NTSTATUS brcm_poll(struct adapter *a, ULONG timeout, ULONG tag, int *outcome)
{
    (void)outcome;
    assert(timeout == 250 && !tag && ++polls <= 60);
    test_time += timeout * 10000ULL;
    switch (scenario) {
    case SCAN_LATE_COMPLETE:
        test_time += ESCAN_TIMEOUT_100NS;
        /* fall through */
    case SCAN_COMPLETE:
        escan_event(a->wifi, 0, NULL, 0);
        return STATUS_SUCCESS;
    case SCAN_CANCEL:
        test_command->cancelled = TRUE;
        return STATUS_IO_TIMEOUT;
    case SCAN_INPUT_ERROR:
        return STATUS_DEVICE_NOT_CONNECTED;
    default:
        return STATUS_IO_TIMEOUT;
    }
}
#include "../wdi/scan.c"

static void test_wdi_scan(struct brcm_wifi *w)
{
    const NTSTATUS expected[] = {STATUS_SUCCESS, STATUS_IO_TIMEOUT, STATUS_CANCELLED, STATUS_DEVICE_NOT_CONNECTED,
                                 STATUS_IO_TIMEOUT};
    struct adapter a = {w};
    struct command c = {&a, FALSE};
    test_command = &c;
    for (unsigned i = 0; i < RTL_NUMBER_OF(expected); ++i) {
        scenario = (enum scan_case)i;
        c.cancelled = FALSE;
        polls = 0;
        assert(brcm_scan_run(&c, FALSE, NULL, 0, check_bss) == expected[i]);
        assert(brcm_wifi_scan_status(w) == expected[i]);
        assert(polls == (scenario == SCAN_QUIET ? 60u : 1u));
    }
    test_command = NULL;
}

int main(void)
{
    struct brcm_usb usb = {0};
    struct brcm_wifi *w = NULL;
    UCHAR mac[6], packet[512] = {0}, out[1024] = {0};
    ULONG n, length, used, needed, value;
    UCHAR *frame, *escan = packet + 4 + EVENT_HEADER_SIZE;
    BOOLEAN link = FALSE, changed;
    struct brcm_bss b = {0};
    NDIS_WLAN_BSSID_EX *result;
    NDIS_802_11_SSID ssid = {4, "test"};
    NDIS_802_11_KEY *key = (NDIS_802_11_KEY *)out;

    check_station_up(0, FALSE, STATUS_SUCCESS, 1, 1);
    check_station_up(1, FALSE, STATUS_SUCCESS, 2, 1);
    check_station_up(2, FALSE, STATUS_UNSUCCESSFUL, 1, 0);
    check_station_up(3, FALSE, STATUS_UNSUCCESSFUL, 1, 0);
    check_station_up(4, FALSE, STATUS_SUCCESS, 2, 0);
    check_station_up(5, FALSE, STATUS_SUCCESS, 2, 1);
    check_station_up(5, TRUE, STATUS_UNSUCCESSFUL, 2, 1);
    check_station_up(7, FALSE, STATUS_UNSUCCESSFUL, 1, 0);
    check_station_up(13, FALSE, STATUS_UNSUCCESSFUL, 1, 0);
    check_station_up(0, TRUE, STATUS_UNSUCCESSFUL, 1, 0);
    check_station_up(1, TRUE, STATUS_UNSUCCESSFUL, 2, 1);
    usb.stale_once = TRUE;
    assert(NT_SUCCESS(brcm_wifi_open(&usb, &w, mac)) && mac[0] == 2 && mac[5] == 5);
    assert(brcm_wifi_oid(w, TRUE, OID_802_11_BSSID_LIST_SCAN, NULL, 0, &used, &needed) == 0);
    assert(usb.scan_id != 0);

    b.version = 109;
    b.ie_offset = sizeof(b);
    b.ie_length = 6;
    b.length = sizeof(b) + b.ie_length;
    b.bssid[0] = 2;
    b.ssid_len = 4;
    memcpy(b.ssid, "test", 4);
    b.beacon_period = 100;
    b.capability = 0x11;
    b.rssi = -47;
    b.ctl_ch = 11;
    b.rate_count = 1;
    b.rates[0] = 108;
    n = 12 + b.length;
    length = make_event(packet, BRCMF_E_ESCAN_RESULT, 8, n);
    memcpy(escan, &n, 4);
    memcpy(escan + 8, &usb.scan_id, 2);
    escan[10] = 1;
    memcpy(escan + 12, &b, sizeof(b));
    memcpy(escan + 12 + sizeof(b), "\x00\x04test", 6);
    /* Every truncated envelope must be dropped; none may populate the list. */
    for (n = 0; n < length; ++n) {
        ULONG truncated = n;
        frame = packet;
        assert(!brcm_wifi_rx(w, &frame, &truncated, &link, &changed));
        assert(!changed && !w->scan_count);
    }
    frame = packet;
    assert(!brcm_wifi_rx(w, &frame, &length, &link, &changed));
    assert(w->scan_count == 1);
    assert(brcm_wifi_oid(w, FALSE, OID_802_11_BSSID_LIST, NULL, 0, &used, &needed) == NDIS_STATUS_BUFFER_TOO_SHORT);
    assert(needed <= sizeof(out));
    assert(brcm_wifi_oid(w, FALSE, OID_802_11_BSSID_LIST, out, needed, &used, &n) == 0);
    assert(used == needed && get_le32(out) == 1);
    result = (NDIS_WLAN_BSSID_EX *)(out + sizeof(ULONG));
    assert(result->Configuration.DSConfig == 2462000 && result->Rssi == -47);
    assert(result->IELength == 18 && !memcmp(result->IEs + 12, "\0\4test", 6));
    {
        ULONG visited = 0;
        assert(NT_SUCCESS(brcm_wifi_visit_bss(w, check_bss, &visited)) && visited == 1);
        assert(brcm_wifi_scan(w, TRUE, NULL, 1) == STATUS_INVALID_PARAMETER);
        brcm_wifi_end_scan(w, STATUS_CANCELLED);
        assert(brcm_wifi_scan_status(w) == STATUS_CANCELLED);
        assert(NT_SUCCESS(brcm_wifi_scan(w, TRUE, (const UCHAR *)"test", 4)));
        assert(brcm_wifi_scan_status(w) == STATUS_PENDING);
        struct brcm_escan_request probe;
        memcpy(&probe, usb.sent.payload + sizeof("escan"), sizeof(probe));
        assert(probe.scan_type == 1 && probe.ssid.length == 4 && !memcmp(probe.ssid.bytes, "test", 4));
        brcm_wifi_end_scan(w, STATUS_CANCELLED);
        assert(brcm_wifi_scan_status(w) == STATUS_CANCELLED);
        assert(NT_SUCCESS(brcm_wifi_scan(w, FALSE, NULL, 0)));
        assert(usb.scan_id != probe.sync_id);
        /* A delayed completion from the cancelled firmware scan can arrive
         * after Windows starts its replacement. Only the new ID completes it. */
        length = make_event(packet, BRCMF_E_ESCAN_RESULT, 0, 12);
        escan = packet + 4 + EVENT_HEADER_SIZE;
        memcpy(escan + 8, &probe.sync_id, 2);
        frame = packet;
        assert(!brcm_wifi_rx(w, &frame, &length, &link, &changed));
        assert(brcm_wifi_scan_status(w) == STATUS_PENDING);
        memcpy(escan + 8, &usb.scan_id, 2);
        assert(!brcm_wifi_rx(w, &frame, &length, &link, &changed));
        assert(brcm_wifi_scan_status(w) == STATUS_SUCCESS);
    }

    /* Lose an association while escan is outstanding. Forget must power down
     * even if DISASSOC fails, and the next scan must send a fresh request. */
    assert(NT_SUCCESS(brcm_wifi_scan(w, FALSE, NULL, 0)));
    USHORT interrupted = usb.scan_id;
    w->linked = w->pairwise_key = TRUE;
    usb.reject_disassoc = usb.reject_radio = TRUE;
    assert(brcm_wifi_oid(w, TRUE, OID_802_11_DISASSOCIATE, NULL, 0, &used, &needed) != NDIS_STATUS_SUCCESS);
    assert(w->linked && !w->radio_off);
    usb.reject_radio = FALSE;
    assert(brcm_wifi_oid(w, TRUE, OID_802_11_DISASSOCIATE, NULL, 0, &used, &needed) == NDIS_STATUS_SUCCESS);
    assert(!w->linked && !w->pairwise_key && !w->scan_count && w->radio_off && usb.radio_mask);
    assert(brcm_wifi_scan_status(w) == STATUS_CANCELLED);
    assert(brcm_wifi_oid(w, TRUE, OID_802_11_BSSID_LIST_SCAN, NULL, 0, &used, &needed) == NDIS_STATUS_SUCCESS);
    assert(!usb.radio_mask && usb.scan_id != interrupted && brcm_wifi_scan_status(w) == STATUS_PENDING);
    brcm_wifi_end_scan(w, STATUS_CANCELLED);
    usb.reject_disassoc = FALSE;
    check_wzc_capabilities(w, &usb);
    value = Ndis802_11AuthModeWPA2PSK;
    assert(brcm_wifi_oid(w, TRUE, OID_802_11_AUTHENTICATION_MODE, &value, 4, &used, &needed) == 0);
    value = Ndis802_11Encryption3Enabled;
    assert(brcm_wifi_oid(w, TRUE, OID_802_11_ENCRYPTION_STATUS, &value, 4, &used, &needed) == 0);
    assert(brcm_wifi_oid(w, TRUE, OID_802_11_SSID, &ssid, sizeof(ssid), &used, &needed) == 0);
    assert(usb.sent.cmd == BRCMF_C_SET_SSID);
    assert(usb.wpa_auth == 0x80 && usb.rsn_len == 22 && usb.rsn[19] == 2);
    assert(usb.sent.length == 48 && !memcmp(usb.sent.payload, &ssid, sizeof(ssid)));
    length = make_event(packet, BRCMF_E_SET_SSID, 0, 0);
    packet[4 + 48] = 2;
    packet[4 + 53] = 42;
    frame = packet;
    assert(!brcm_wifi_rx(w, &frame, &length, &link, &changed));
    assert(changed && link);
    assert(brcm_wifi_oid(w, FALSE, OID_802_11_ASSOCIATION_INFORMATION, NULL, 0, &used, &needed) ==
           NDIS_STATUS_BUFFER_TOO_SHORT);
    assert(needed == sizeof(NDIS_802_11_ASSOCIATION_INFORMATION) + 7);
    assert(brcm_wifi_oid(w, FALSE, OID_802_11_ASSOCIATION_INFORMATION, out, needed, &used, &n) == 0);
    {
        NDIS_802_11_ASSOCIATION_INFORMATION *info = (void *)out;
        assert(info->RequestIELength == 4 && info->ResponseIELength == 3 && used == needed);
        assert(out[info->OffsetRequestIEs + 3] == 0x84 && out[info->OffsetResponseIEs + 2] == 0x82);
    }
    {
        struct brcm_assoc_frames assoc = {0};
        assert(brcm_wifi_assoc_frames(w, &assoc) == STATUS_NOT_SUPPORTED);
        usb.fixed_assoc_fields = TRUE;
        assert(brcm_wifi_oid(w, FALSE, OID_802_11_ASSOCIATION_INFORMATION, out, needed, &used, &n) == 0);
        assert(((NDIS_802_11_ASSOCIATION_INFORMATION *)out)->RequestIELength == 4);
        assert(((NDIS_802_11_ASSOCIATION_INFORMATION *)out)->ResponseIELength == 3);
        assert(brcm_wifi_assoc_frames(w, &assoc) == STATUS_SUCCESS);
        assert(assoc.req_bytes == 8 && assoc.resp_bytes == 9 && assoc.response_aid == 7);
        assert(assoc.request[2] == 10 && assoc.request[7] == 0x84 && assoc.response[8] == 0x82);
        usb.fixed_assoc_fields = FALSE;
    }

    memset(out, 0, sizeof(out));
    key->Length = FIELD_OFFSET(NDIS_802_11_KEY, KeyMaterial) + 16;
    key->KeyIndex = 0xe0000000U;
    key->KeyLength = 16;
    key->BSSID[0] = 2;
    key->BSSID[5] = 42;
    key->KeyRSC = 0x112233445566ULL;
    memset(key->KeyMaterial, 0xab, 16);
    assert(brcm_wifi_oid(w, TRUE, OID_802_11_ADD_KEY, key, key->Length - 1, &used, &needed) ==
           NDIS_STATUS_INVALID_LENGTH);
    assert(!used && needed == key->Length);
    key->KeyLength = 15;
    assert(brcm_wifi_oid(w, TRUE, OID_802_11_ADD_KEY, key, key->Length, &used, &needed) == NDIS_STATUS_INVALID_DATA);
    key->KeyLength = 16;
    assert(brcm_wifi_oid(w, TRUE, OID_802_11_ADD_KEY, key, key->Length, &used, &needed) == 0);
    assert(used == key->Length && !needed);
    assert(usb.key.index == 0 && usb.key.algorithm == 4 && usb.key.length == 16);
    assert(usb.key.peer[5] == 42 && usb.key.rx_iv_high == 0x11223344 && usb.key.rx_iv_low == 0x5566);
    assert(usb.key.iv_initialized && !usb.key.flags && usb.key.data[15] == 0xab);
    assert(w->pairwise_key);
    {
        struct brcm_wsec_key xp_key = usb.key;
        const UCHAR rsc[6] = {0x66, 0x55, 0x44, 0x33, 0x22, 0x11};
        NDIS_802_11_REMOVE_KEY remove = {0};
        memset(&usb.key, 0xcc, sizeof(usb.key));
        assert(!brcm_wifi_station_key(w, TRUE, TRUE, 0, key->BSSID, key->KeyMaterial, 16, rsc));
        assert(!memcmp(&usb.key, &xp_key, sizeof(xp_key)));
        remove.Length = sizeof(remove);
        remove.KeyIndex = 0x40000000U;
        memcpy(remove.BSSID, key->BSSID, sizeof(remove.BSSID));
        assert(!brcm_wifi_oid(w, TRUE, OID_802_11_REMOVE_KEY, &remove, sizeof(remove), &used, &needed));
        assert(used == sizeof(remove) && !needed && !w->pairwise_key);
        assert(!usb.key.length && !usb.key.algorithm && !memcmp(usb.key.peer, key->BSSID, 6));
        xp_key = usb.key;
        memset(&usb.key, 0xcc, sizeof(usb.key));
        assert(!brcm_wifi_station_key(w, FALSE, TRUE, 0, key->BSSID, NULL, 0, NULL));
        assert(!memcmp(&usb.key, &xp_key, sizeof(xp_key)));
        assert(!brcm_wifi_station_key(w, TRUE, TRUE, 0, key->BSSID, key->KeyMaterial, 16, NULL));
        assert(!usb.key.iv_initialized && w->pairwise_key);
    }
    key->BSSID[5] = 77;
    assert(brcm_wifi_oid(w, TRUE, OID_802_11_ADD_KEY, key, key->Length, &used, &needed) ==
           NDIS_STATUS_ADAPTER_NOT_READY);
    memset(key->BSSID, 0xff, 6);
    key->KeyIndex = 0x20000002U;
    assert(brcm_wifi_oid(w, TRUE, OID_802_11_ADD_KEY, key, key->Length, &used, &needed) == 0);
    assert(usb.key.index == 2 && usb.key.flags == 2 && !usb.key.peer[0] && usb.key.algorithm == 4);
    assert(usb.key.iv_initialized && w->pairwise_key);
    usb.deny_next = TRUE;
    assert(brcm_wifi_scan(w, FALSE, NULL, 0) == STATUS_UNSUCCESSFUL);
    assert(brcm_wifi_scan_status(w) == STATUS_UNSUCCESSFUL);
    assert(NT_SUCCESS(brcm_wifi_scan(w, FALSE, NULL, 0)));
    test_time += ESCAN_TIMEOUT_100NS;
    assert(brcm_wifi_scan_status(w) == STATUS_IO_TIMEOUT);
    assert(NT_SUCCESS(brcm_wifi_scan(w, FALSE, NULL, 0)));
    assert(brcm_wifi_scan_status(w) == STATUS_PENDING);
    assert(NT_SUCCESS(brcm_wifi_reset(w)) && !w->linked && !w->pairwise_key && !w->scan_count);
    assert(brcm_wifi_scan_status(w) == STATUS_CANCELLED);
    frame = packet;
    assert(!brcm_wifi_rx(w, &frame, &length, &link, &changed) && !changed);
    usb.deny_next = TRUE;
    assert(!NT_SUCCESS(brcm_wifi_reset(w)));

    memset(packet, 0, sizeof(packet));
    packet[0] = 0x20;
    packet[3] = 2;
    packet[12 + 12] = 0x88;
    packet[12 + 13] = 0x8e;
    frame = packet;
    length = 26;
    assert(brcm_wifi_rx(w, &frame, &length, &link, &changed) && frame == packet + 12 && length == 14);
    test_wdi_scan(w);
    brcm_wifi_close(w);
    puts("BCDC, escan, OIDs, CCMP key mapping, reset, RX framing and WDI scan completion passed.");
    return 0;
}
