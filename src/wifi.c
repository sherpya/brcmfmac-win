/* SPDX-License-Identifier: ISC
 * Copyright (c) 2010 Broadcom Corporation
 * Copyright (c) 2012 Broadcom Corporation
 *
 * Windows station-mode adaptation of the Linux v6.12 brcmfmac BCDC,
 * firmware event, multicast, escan, join and key management paths.
 */
#include "wifi.h"
#include "usb.h"
#include "fwproto.h"

#define WIFI_POOL_TAG 0x57465242U
#define BCDC_HEADER_SIZE ((ULONG)FIELD_OFFSET(struct brcm_bcdc, payload))
#define BCDC_TX_LIMIT 1518U
#define ESCAN_CACHE_SIZE 49152U
#define ESCAN_TIMEOUT_100NS (15ULL * 10000000)
#define EVENT_HEADER_SIZE 72U
#define BROADCOM_ETHERTYPE 0x886c
#define MAX_MULTICAST 32U

struct brcm_wifi {
    struct brcm_usb *usb;
    struct brcm_bcdc ctl;
    ULONG reply_size;
    USHORT reqid;
    ULONG auth, encryption, power, privacy;
    struct brcm_pmk_list pmkids;
    UCHAR target_bssid[6];
    BOOLEAN promisc, radio_off;

    /* RX and OID workers share association state and the escan cache. */
    KMUTEX state_lock;
    UCHAR associated_bssid[6];
    ULONG association_generation;
    USHORT scan_id;
    ULONGLONG scan_until;
    NTSTATUS scan_status;
    BOOLEAN first_bss;
    ULONG scan_count, scan_bytes;
    UCHAR scan[ESCAN_CACHE_SIZE];
    volatile LONG linked, joining, pairwise_key;
};

const NDIS_OID brcm_wifi_oids[] = {OID_802_11_BSSID,
                                   OID_802_11_SSID,
                                   OID_802_11_INFRASTRUCTURE_MODE,
                                   OID_802_11_DISASSOCIATE,
                                   OID_802_11_AUTHENTICATION_MODE,
                                   OID_802_11_PRIVACY_FILTER,
                                   OID_802_11_BSSID_LIST_SCAN,
                                   OID_802_11_ENCRYPTION_STATUS,
                                   OID_802_11_ADD_KEY,
                                   OID_802_11_REMOVE_KEY,
                                   OID_802_11_ASSOCIATION_INFORMATION,
                                   OID_802_11_CAPABILITY,
                                   OID_802_11_PMKID,
                                   OID_802_11_NETWORK_TYPES_SUPPORTED,
                                   OID_802_11_NETWORK_TYPE_IN_USE,
                                   OID_802_11_RSSI,
                                   OID_802_11_SUPPORTED_RATES,
                                   OID_802_11_CONFIGURATION,
                                   OID_802_11_POWER_MODE,
                                   OID_802_11_BSSID_LIST};
const UINT brcm_wifi_oid_count = RTL_NUMBER_OF(brcm_wifi_oids);
const UCHAR brcm_wifi_legacy_rates[12] = {2, 4, 11, 22, 12, 18, 24, 36, 48, 72, 96, 108};

static ULONG get_le32(const UCHAR *p)
{
    return (ULONG)p[0] | ((ULONG)p[1] << 8) | ((ULONG)p[2] << 16) | ((ULONG)p[3] << 24);
}

static USHORT get_le16(const UCHAR *p)
{
    return (USHORT)(p[0] | ((USHORT)p[1] << 8));
}

static ULONG get_be32(const UCHAR *p)
{
    return ((ULONG)p[0] << 24) | ((ULONG)p[1] << 16) | ((ULONG)p[2] << 8) | p[3];
}

static USHORT get_be16(const UCHAR *p)
{
    return (USHORT)(((USHORT)p[0] << 8) | p[1]);
}

/* The caller prepares ctl.payload. Only this nonpaged buffer reaches USB. */
static NTSTATUS exchange(struct brcm_wifi *w, ULONG cmd, BOOLEAN set, ULONG size, ULONG min_reply)
{
    struct brcm_bcdc *msg = &w->ctl;
    ULONG actual, i, tx_len, total = BCDC_HEADER_SIZE + size;
    LARGE_INTEGER delay;
    NTSTATUS status;

    if (size > sizeof(msg->payload) || (set && total > BCDC_TX_LIMIT))
        return STATUS_INVALID_BUFFER_SIZE;
    msg->cmd = cmd;
    msg->length = size;
    msg->flags = ((ULONG)++w->reqid << 16) | (set ? 2 : 0);
    msg->status = 0;
    tx_len = min(total, BCDC_TX_LIMIT);
    status = brcm_usb_control(w->usb, FALSE, msg, tx_len, &actual);
    if (!NT_SUCCESS(status))
        return status;
    if (actual != tx_len)
        return STATUS_DEVICE_DATA_ERROR;
    delay.QuadPart = -25000; /* Give an empty CDC response time to arrive. */
    for (i = 0; i < 20; ++i) {
        status = brcm_usb_control(w->usb, TRUE, msg, total, &actual);
        if (!NT_SUCCESS(status))
            return status;
        if (actual == 0) {
            KeDelayExecutionThread(KernelMode, FALSE, &delay);
            continue;
        }
        if (actual < BCDC_HEADER_SIZE || actual > total)
            return STATUS_DEVICE_DATA_ERROR;
        if ((msg->flags >> 16) != w->reqid)
            continue;
        if (msg->cmd != cmd || (msg->flags & 0xf000))
            return STATUS_DEVICE_DATA_ERROR;
        if (msg->flags & 1) {
            DbgPrint("brcmfmac: firmware command %lu failed (%ld)\n", cmd, (LONG)msg->status);
            return STATUS_UNSUCCESSFUL;
        }
        if (actual - BCDC_HEADER_SIZE < min_reply)
            return STATUS_DEVICE_DATA_ERROR;
        w->reply_size = actual - BCDC_HEADER_SIZE;
        return STATUS_SUCCESS;
    }
    return STATUS_IO_TIMEOUT;
}

static NTSTATUS set_cmd(struct brcm_wifi *w, ULONG cmd, const void *value, ULONG size)
{
    if (size > sizeof(w->ctl.payload))
        return STATUS_INVALID_BUFFER_SIZE;
    if (size)
        RtlCopyMemory(w->ctl.payload, value, size);
    return exchange(w, cmd, TRUE, size, 0);
}

static NTSTATUS get_cmd(struct brcm_wifi *w, ULONG cmd, void *value, ULONG size)
{
    NTSTATUS status;
    if (size > sizeof(w->ctl.payload))
        return STATUS_INVALID_BUFFER_SIZE;
    RtlZeroMemory(w->ctl.payload, size);
    status = exchange(w, cmd, FALSE, size, size);
    if (NT_SUCCESS(status))
        RtlCopyMemory(value, w->ctl.payload, size);
    return status;
}

static NTSTATUS set_u32(struct brcm_wifi *w, ULONG cmd, ULONG value)
{
    return set_cmd(w, cmd, &value, sizeof(value));
}

static NTSTATUS iovar_buffer(struct brcm_wifi *w, BOOLEAN set, const char *name, void *data, ULONG size, ULONG capacity)
{
    ULONG n = (ULONG)strlen(name) + 1;
    NTSTATUS status;
    if (capacity > sizeof(w->ctl.payload) - n || size > capacity)
        return STATUS_INVALID_BUFFER_SIZE;
    RtlCopyMemory(w->ctl.payload, name, n);
    if (set && size)
        RtlCopyMemory(w->ctl.payload + n, data, size);
    else
        RtlZeroMemory(w->ctl.payload + n, capacity);
    status = exchange(w, set ? BRCMF_C_SET_VAR : BRCMF_C_GET_VAR, set, n + capacity, set ? 0 : size);
    if (!NT_SUCCESS(status)) {
        DbgPrint("brcmfmac: %s iovar %s failed (0x%08lx)\n", set ? "set" : "get", name, status);
        return status;
    }
    if (!set && size)
        RtlCopyMemory(data, w->ctl.payload, size);
    return status;
}

static NTSTATUS iovar(struct brcm_wifi *w, BOOLEAN set, const char *name, void *data, ULONG size)
{
    return iovar_buffer(w, set, name, data, size, size);
}

static NTSTATUS var_u32(struct brcm_wifi *w, const char *name, ULONG value)
{
    return iovar(w, TRUE, name, &value, sizeof(value));
}

/* Probe the firmware-signalling interface before a WDI port can issue TX.
 * The USB bulk OUT completion alone cannot report a frame's radio outcome. */
NTSTATUS brcm_wifi_probe_tx_signals(struct brcm_wifi *w, struct brcm_tx_signal_probe *p)
{
    const ULONG proptx = 0x0e; /* XONXOFF, CREDIT_STATUS and HOST_PROPTXSTATUS */
    RtlZeroMemory(p, sizeof(*p));
    p->enable_status = p->readback_status = p->restore_status = STATUS_NOT_SUPPORTED;
    p->mode_status = iovar(w, FALSE, "wlfc_mode", &p->mode, sizeof(p->mode));
    p->get_status = iovar(w, FALSE, "tlv", &p->original, sizeof(p->original));
    p->get_bcme = (w->ctl.flags & 1) ? (LONG)w->ctl.status : 0;
    /* Only change flags when we can restore the firmware's original state. */
    if (!NT_SUCCESS(p->get_status))
        return STATUS_SUCCESS;
    p->enable_status = var_u32(w, "tlv", p->original | proptx);
    p->enable_bcme = (w->ctl.flags & 1) ? (LONG)w->ctl.status : 0;
    if (NT_SUCCESS(p->enable_status)) {
        p->readback_status = iovar(w, FALSE, "tlv", &p->enabled, sizeof(p->enabled));
        p->restore_status = var_u32(w, "tlv", p->original);
        return p->restore_status;
    }
    return STATUS_SUCCESS;
}

NTSTATUS brcm_wifi_tx_signals(struct brcm_wifi *w, ULONG flags)
{
    return var_u32(w, "tlv", flags);
}

static NTSTATUS enable_station(struct brcm_wifi *w)
{
    ULONG radio = 0, mpc = 0;
    NTSTATUS query, status;
    LONG firmware_status;

    status = set_u32(w, BRCMF_C_UP, 0);
    if (NT_SUCCESS(status))
        return set_u32(w, BRCMF_C_SET_RADIO, BRCMF_RADIO_SW_DISABLE << 16);
    if (status != STATUS_UNSUCCESSFUL || !(w->ctl.flags & 1))
        return status;

    /* A powered dongle can retain both software RF-off and MPC across opens. */
    firmware_status = (LONG)w->ctl.status;
    query = get_cmd(w, BRCMF_C_GET_RADIO, &radio, sizeof(radio));
#ifdef BRCMF_WDI
    brcm_trace_up_rejected(firmware_status, query, radio);
#else
    DbgPrint("brcmfmac: UP rejected (%ld), GET_RADIO 0x%08lx mask 0x%lx\n", firmware_status, (ULONG)query, radio);
#endif
    if (!NT_SUCCESS(query))
        return query;
    if (firmware_status != BRCMF_BCME_RADIOOFF || !radio ||
        (radio & ~(BRCMF_RADIO_SW_DISABLE | BRCMF_RADIO_MPC_DISABLE)))
        return status;

    /* MPC is firmware policy. Temporarily wake it through its iovar, then
     * restore its previous setting even if the single UP retry fails. */
    if (radio & BRCMF_RADIO_MPC_DISABLE) {
        status = iovar(w, FALSE, "mpc", &mpc, sizeof(mpc));
        if (!NT_SUCCESS(status))
            return status;
    }
    status = mpc ? var_u32(w, "mpc", 0) : STATUS_SUCCESS;
    if (NT_SUCCESS(status) && (radio & BRCMF_RADIO_SW_DISABLE))
        status = set_u32(w, BRCMF_C_SET_RADIO, BRCMF_RADIO_SW_DISABLE << 16);
    if (NT_SUCCESS(status))
        status = set_u32(w, BRCMF_C_UP, 0);
    if (mpc) {
        NTSTATUS restore = var_u32(w, "mpc", mpc);
        if (NT_SUCCESS(status))
            status = restore;
    }
    return status;
}

static NTSTATUS configure_station(struct brcm_wifi *w)
{
    static const UCHAR events[] = {BRCMF_E_SET_SSID,     BRCMF_E_DEAUTH, BRCMF_E_DEAUTH_IND,
                                   BRCMF_E_DISASSOC_IND, BRCMF_E_LINK,   BRCMF_E_ESCAN_RESULT};
    UCHAR mask[16];
    NTSTATUS status;
    ULONG i;

    status = iovar(w, FALSE, "event_msgs", mask, sizeof(mask));
    if (!NT_SUCCESS(status))
        return status;
    for (i = 0; i < RTL_NUMBER_OF(events); ++i)
        mask[events[i] / 8] |= (UCHAR)(1U << (events[i] % 8));
    status = iovar(w, TRUE, "event_msgs", mask, sizeof(mask));
    if (!NT_SUCCESS(status))
        return status;
    status = enable_station(w);
    if (!NT_SUCCESS(status))
        return status;
    w->radio_off = FALSE;
    status = set_u32(w, BRCMF_C_SET_INFRA, 1);
    if (!NT_SUCCESS(status))
        return status;
    return set_u32(w, BRCMF_C_SET_PM, 0);
}

NTSTATUS brcm_wifi_open(struct brcm_usb *usb, struct brcm_wifi **out, UCHAR mac[6])
{
    static const UCHAR zeros[6] = {0};
    struct brcm_wifi *w;
    NTSTATUS status;

    *out = NULL;
#ifdef BRCMF_WDI
    w = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*w), WIFI_POOL_TAG);
#else
    w = ExAllocatePoolWithTag(NonPagedPool, sizeof(*w), WIFI_POOL_TAG);
#endif
    if (!w)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(w, sizeof(*w));
    w->usb = usb;
    w->auth = Ndis802_11AuthModeOpen;
    w->encryption = Ndis802_11EncryptionDisabled;
    RtlFillMemory(w->target_bssid, 6, 0xff);
    KeInitializeMutex(&w->state_lock, 0);
    status = iovar(w, FALSE, "cur_etheraddr", mac, 6);
    if (NT_SUCCESS(status) && ((mac[0] & 1) || RtlCompareMemory(mac, zeros, 6) == 6))
        status = STATUS_DEVICE_DATA_ERROR;
    if (NT_SUCCESS(status))
        status = configure_station(w);
    if (!NT_SUCCESS(status)) {
        brcm_wifi_close(w);
        return status;
    }
    *out = w;
    return STATUS_SUCCESS;
}

void brcm_wifi_close(struct brcm_wifi *w)
{
    if (w) {
        RtlSecureZeroMemory(&w->pmkids, sizeof(w->pmkids));
        RtlSecureZeroMemory(&w->ctl, sizeof(w->ctl));
        ExFreePoolWithTag(w, WIFI_POOL_TAG);
    }
}

NTSTATUS brcm_wifi_rate(struct brcm_wifi *w, PULONG speed_100bps)
{
    ULONG rate;
    NTSTATUS status = get_cmd(w, BRCMF_C_GET_RATE, &rate, sizeof(rate));
    if (NT_SUCCESS(status)) {
        if (rate > MAXULONG / 5000U)
            return STATUS_DEVICE_DATA_ERROR;
        *speed_100bps = rate * 5000U;
    }
    return status;
}

NDIS_STATUS brcm_wifi_filter(struct brcm_wifi *w, ULONG filter, const UCHAR *multicast, ULONG count)
{
    struct {
        ULONG count;
        UCHAR addresses[6 * MAX_MULTICAST];
    } list;
    BOOLEAN promisc = !!(filter & NDIS_PACKET_TYPE_PROMISCUOUS);
    if (count > MAX_MULTICAST)
        return NDIS_STATUS_MULTICAST_FULL;
    list.count = (filter & NDIS_PACKET_TYPE_MULTICAST) ? count : 0;
    if (list.count)
        RtlCopyMemory(list.addresses, multicast, 6 * count);
    if (!NT_SUCCESS(iovar(w, TRUE, "mcast_list", &list, 4 + 6 * list.count)) ||
        !NT_SUCCESS(var_u32(w, "allmulti", !!(filter & NDIS_PACKET_TYPE_ALL_MULTICAST))))
        return NDIS_STATUS_FAILURE;
    if (w->promisc != promisc) {
        if (!NT_SUCCESS(set_u32(w, BRCMF_C_SET_PROMISC, promisc)))
            return NDIS_STATUS_FAILURE;
        w->promisc = promisc;
    }
    return NDIS_STATUS_SUCCESS;
}

ULONG brcm_wifi_frequency_khz(ULONG channel)
{
    if (channel == 14)
        return 2484000;
    if (channel >= 1 && channel <= 13)
        return 2407000 + channel * 5000;
    return 0;
}

static void lock_state(struct brcm_wifi *w)
{
    KeWaitForSingleObject(&w->state_lock, Executive, KernelMode, FALSE, NULL);
}

NTSTATUS brcm_wifi_channels(struct brcm_wifi *w, UCHAR channels[14], ULONG *count)
{
    ULONG i, n, channel, used = 0;
    BOOLEAN seen[15] = {0};
    /* WLC_GET_VALID_CHANNELS accepts the capacity followed by uint32 channels. */
    ULONG capacity = 64;
    ULONG length = (capacity + 1) * sizeof(ULONG);
    NTSTATUS status;
    *count = 0;
    RtlZeroMemory(w->ctl.payload, length);
    RtlCopyMemory(w->ctl.payload, &capacity, sizeof(capacity));
    status = exchange(w, BRCMF_C_GET_VALID_CHANNELS, FALSE, length, sizeof(ULONG));
    if (!NT_SUCCESS(status))
        return status;
    n = get_le32(w->ctl.payload);
    if (n > capacity || n > w->reply_size / sizeof(ULONG) - 1)
        return STATUS_DEVICE_DATA_ERROR;
    for (i = 0; i < n; ++i) {
        channel = get_le32(w->ctl.payload + (i + 1) * sizeof(ULONG));
        if (brcm_wifi_frequency_khz(channel) && !seen[channel]) {
            seen[channel] = TRUE;
            channels[used++] = (UCHAR)channel;
        }
    }
    *count = used;
    return used ? STATUS_SUCCESS : STATUS_DEVICE_DATA_ERROR;
}

NTSTATUS brcm_wifi_reset(struct brcm_wifi *w)
{
    NTSTATUS status;

    lock_state(w);
    ++w->association_generation;
    InterlockedExchange(&w->joining, 0);
    InterlockedExchange(&w->linked, 0);
    InterlockedExchange(&w->pairwise_key, 0);
    ++w->scan_id;
    w->scan_status = STATUS_CANCELLED;
    w->scan_until = 0;
    w->scan_bytes = w->scan_count = 0;
    KeReleaseMutex(&w->state_lock, FALSE);

    status = set_u32(w, BRCMF_C_DOWN, 0);
    if (!NT_SUCCESS(status))
        return status;
    status = configure_station(w);
    if (!NT_SUCCESS(status))
        return status;
    status = var_u32(w, "wpa_auth", 0);
    if (!NT_SUCCESS(status))
        return status;
    status = var_u32(w, "wsec", 0);
    if (!NT_SUCCESS(status))
        return status;
    status = set_u32(w, BRCMF_C_SET_WEP_RESTRICT, 0);
    if (!NT_SUCCESS(status))
        return status;
    status = iovar(w, TRUE, "wpaie", NULL, 0);
    if (!NT_SUCCESS(status))
        return status;
    if (w->promisc) {
        status = set_u32(w, BRCMF_C_SET_PROMISC, 0);
        if (!NT_SUCCESS(status))
            return status;
    }
    w->promisc = FALSE;
    w->privacy = Ndis802_11PrivFilterAcceptAll;
    w->auth = Ndis802_11AuthModeOpen;
    w->encryption = Ndis802_11EncryptionDisabled;
    w->power = Ndis802_11PowerModeCAM;
    RtlFillMemory(w->target_bssid, 6, 0xff);
    return STATUS_SUCCESS;
}

NTSTATUS brcm_wifi_radio(struct brcm_wifi *w, BOOLEAN off)
{
    NTSTATUS status;
    if (w->radio_off == off)
        return STATUS_SUCCESS;
    status = set_u32(w, BRCMF_C_SET_RADIO, (BRCMF_RADIO_SW_DISABLE << 16) | off);
    if (NT_SUCCESS(status)) {
        w->radio_off = off;
        if (off) {
            /* The firmware may never complete an escan interrupted by radio-off. */
            lock_state(w);
            w->scan_until = 0;
            w->scan_status = STATUS_CANCELLED;
            w->scan_bytes = w->scan_count = 0;
            KeReleaseMutex(&w->state_lock, FALSE);
        }
    }
    return status;
}

NTSTATUS brcm_wifi_scan(struct brcm_wifi *w, BOOLEAN passive, const UCHAR *ssid, UCHAR ssid_length)
{
    struct brcm_escan_request req = {0};
    ULONGLONG now = KeQueryInterruptTime();
    NTSTATUS status;

    if (ssid_length > sizeof(req.ssid.bytes) || (ssid_length && !ssid))
        return STATUS_INVALID_PARAMETER;
    status = brcm_wifi_radio(w, FALSE);
    if (!NT_SUCCESS(status))
        return status;
    lock_state(w);
    if (w->scan_until > now) {
        KeReleaseMutex(&w->state_lock, FALSE);
        return STATUS_SUCCESS;
    }
    w->scan_until = now + ESCAN_TIMEOUT_100NS;
    w->first_bss = TRUE;
    req.sync_id = ++w->scan_id;
    KeReleaseMutex(&w->state_lock, FALSE);
    req.version = 1;
    req.action = 1;
    req.scan_type = passive ? 1 : 0;
    req.ssid.length = ssid_length;
    if (ssid_length)
        RtlCopyMemory(req.ssid.bytes, ssid, ssid_length);
    req.bss_type = 2; /* DOT11_BSSTYPE_ANY */
    RtlFillMemory(req.bssid, 6, 0xff);
    req.probes = req.active_time = req.passive_time = req.home_time = -1;
    status = iovar(w, TRUE, "escan", &req, sizeof(req));
    if (!NT_SUCCESS(status)) {
        lock_state(w);
        if (w->scan_id == req.sync_id && w->scan_until) {
            w->scan_status = status;
            w->scan_until = 0;
        }
        KeReleaseMutex(&w->state_lock, FALSE);
    }
    return status;
}

/* Data from one validated v1 escan event. The BSS header is naturally
 * aligned in the firmware ABI, but the enclosing Ethernet frame is not. */
static void add_bss(struct brcm_wifi *w, const UCHAR *data, ULONG length)
{
    struct brcm_bss b;
    NDIS_WLAN_BSSID_EX *entry;
    ULONG offset, entry_length, frequency;
    const ULONG fixed_size = sizeof(NDIS_802_11_FIXED_IEs);
    const ULONG min_bss = FIELD_OFFSET(struct brcm_bss, snr);

    if (length < min_bss)
        return;
    RtlZeroMemory(&b, sizeof(b));
    RtlCopyMemory(&b, data, min(length, sizeof(b)));
    if (b.version != 109 || b.length != length || b.ssid_len > sizeof(b.ssid) || b.rate_count > sizeof(b.rates) ||
        b.ie_offset < min_bss || b.ie_offset > length || b.ie_length > length - b.ie_offset ||
        b.ie_length > sizeof(w->scan) || !(b.capability & 1))
        return;
    frequency = brcm_wifi_frequency_khz(b.ctl_ch ? b.ctl_ch : (b.chanspec & 0xff));
    if (!frequency)
        return;
    /* A beacon/probe response must contain only complete variable IEs. */
    for (offset = 0; offset < b.ie_length;) {
        ULONG remaining = b.ie_length - offset;
        if (remaining < 2 || data[b.ie_offset + offset + 1] > remaining - 2)
            return;
        offset += 2U + data[b.ie_offset + offset + 1];
    }
    if (w->first_bss) {
        w->scan_count = w->scan_bytes = 0;
        w->first_bss = FALSE;
    }
    for (offset = 0; offset < w->scan_bytes; offset += entry->Length) {
        entry = (NDIS_WLAN_BSSID_EX *)(w->scan + offset);
        if (RtlCompareMemory(entry->MacAddress, b.bssid, 6) == 6)
            return;
    }
    entry_length = (FIELD_OFFSET(NDIS_WLAN_BSSID_EX, IEs) + fixed_size + b.ie_length + 3) & ~3UL;
    if (entry_length > sizeof(w->scan) - w->scan_bytes)
        return;
    entry = (NDIS_WLAN_BSSID_EX *)(w->scan + w->scan_bytes);
    RtlZeroMemory(entry, entry_length);
    entry->Length = entry_length;
    RtlCopyMemory(entry->MacAddress, b.bssid, 6);
    entry->Ssid.SsidLength = b.ssid_len;
    RtlCopyMemory(entry->Ssid.Ssid, b.ssid, b.ssid_len);
    entry->Privacy = !!(b.capability & 0x10);
    entry->Rssi = b.rssi;
    entry->NetworkTypeInUse = Ndis802_11DS;
    for (offset = 0; offset < b.rate_count; ++offset)
        if ((b.rates[offset] & 0x7f) > 22)
            entry->NetworkTypeInUse = Ndis802_11OFDM24;
    entry->InfrastructureMode = Ndis802_11Infrastructure;
    entry->Configuration.Length = sizeof(entry->Configuration);
    entry->Configuration.FHConfig.Length = sizeof(entry->Configuration.FHConfig);
    entry->Configuration.DSConfig = frequency;
    entry->Configuration.BeaconPeriod = b.beacon_period;
    entry->Configuration.ATIMWindow = b.atim_window;
    RtlCopyMemory(entry->SupportedRates, b.rates, b.rate_count);
    entry->IELength = fixed_size + b.ie_length;
    RtlCopyMemory(entry->IEs + 8, &b.beacon_period, 2);
    RtlCopyMemory(entry->IEs + 10, &b.capability, 2);
    RtlCopyMemory(entry->IEs + fixed_size, data + b.ie_offset, b.ie_length);
    w->scan_bytes += entry_length;
    ++w->scan_count;
}

static NTSTATUS scan_state_locked(struct brcm_wifi *w)
{
    if (w->scan_until && KeQueryInterruptTime() >= w->scan_until) {
        w->scan_until = 0;
        w->scan_status = STATUS_IO_TIMEOUT;
    }
    return w->scan_until ? STATUS_PENDING : w->scan_status;
}

static void escan_event(struct brcm_wifi *w, ULONG status, const UCHAR *data, ULONG length)
{
    lock_state(w);
    if (scan_state_locked(w) != STATUS_PENDING || (length >= 12 && get_le16(data + 8) != w->scan_id))
        goto done;
    if (status == 8) { /* BRCMF_E_STATUS_PARTIAL */
        if (length >= 12 && get_le32(data) <= length && get_le32(data) >= 12 && get_le16(data + 10) == 1)
            add_bss(w, data + 12, get_le32(data) - 12);
    } else {
        w->scan_status = status ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS;
        if (status == 0 && w->first_bss)
            w->scan_bytes = w->scan_count = 0;
        w->scan_until = 0;
    }
done:
    KeReleaseMutex(&w->state_lock, FALSE);
}

NTSTATUS brcm_wifi_scan_status(struct brcm_wifi *w)
{
    NTSTATUS status;
    lock_state(w);
    status = scan_state_locked(w);
    KeReleaseMutex(&w->state_lock, FALSE);
    return status;
}

void brcm_wifi_end_scan(struct brcm_wifi *w, NTSTATUS reason)
{
    lock_state(w);
    if (w->scan_until) {
        w->scan_until = 0;
        w->scan_status = reason;
    }
    KeReleaseMutex(&w->state_lock, FALSE);
}

NTSTATUS brcm_wifi_visit_bss(struct brcm_wifi *w, brcm_bss_visitor *visit, void *context)
{
    ULONG offset = 0;
    NTSTATUS status = STATUS_SUCCESS;
    lock_state(w);
    while (offset < w->scan_bytes) {
        const NDIS_WLAN_BSSID_EX *entry = (const NDIS_WLAN_BSSID_EX *)(w->scan + offset);
        status = visit(context, entry->MacAddress, entry->Configuration.DSConfig, entry->Rssi,
                       entry->IEs, entry->IELength);
        if (!NT_SUCCESS(status))
            break;
        offset += entry->Length;
    }
    KeReleaseMutex(&w->state_lock, FALSE);
    return status;
}

BOOLEAN brcm_wifi_rx(struct brcm_wifi *w, PUCHAR *frame, PULONG length, PBOOLEAN connected, PBOOLEAN link_changed)
{
    UCHAR *p = *frame;
    ULONG len = *length, header, type, status, data_len;
    BOOLEAN link;
    *link_changed = FALSE;
    if (len < 4 || (p[0] >> 4) != 2 || (p[2] & 15) != 0)
        return FALSE;
    header = 4U + 4U * p[3];
    if (len < header + 14)
        return FALSE;
    p += header;
    len -= header;
    if (get_be16(p + 12) != BROADCOM_ETHERTYPE) {
        *frame = p;
        *length = len;
        return TRUE;
    }
    if (len < EVENT_HEADER_SIZE || get_be16(p + 14) != 0x8001 || p[19] != 0 || p[20] != 0x10 || p[21] != 0x18 ||
        get_be16(p + 22) != 1 || p[70] != 0 || p[71] != 0)
        return FALSE;
    type = get_be32(p + 28);
    status = get_be32(p + 32);
    data_len = get_be32(p + 44);
    if (data_len > len - EVENT_HEADER_SIZE)
        return FALSE;
    switch (type) {
    case BRCMF_E_ESCAN_RESULT:
        escan_event(w, status, p + EVENT_HEADER_SIZE, data_len);
        return FALSE;
    case BRCMF_E_SET_SSID:
        link = status == 0;
        break;
    case BRCMF_E_LINK:
        if (get_be16(p + 26) & 1)
            return FALSE; /* Wait for SET_SSID success before indicating. */
        /* fall through */
    case BRCMF_E_DEAUTH:
    case BRCMF_E_DEAUTH_IND:
    case BRCMF_E_DISASSOC_IND:
        link = FALSE;
        break;
    default:
        return FALSE;
    }
    DbgPrint("brcmfmac: link event %lu status %lu reason %lu\n", type, status, get_be32(p + 36));
    lock_state(w);
    if (type != BRCMF_E_SET_SSID || InterlockedExchange(&w->joining, 0)) {
        ++w->association_generation;
        InterlockedExchange(&w->pairwise_key, 0);
        if (link)
            RtlCopyMemory(w->associated_bssid, p + 48, 6);
        *connected = link;
        *link_changed = InterlockedExchange(&w->linked, link) != link;
    }
    KeReleaseMutex(&w->state_lock, FALSE);
    return FALSE;
}

static BOOLEAN valid_assoc_ies(const UCHAR *ies, ULONG n, BOOLEAN *wmm)
{
    ULONG pos = 0;
    while (pos < n) {
        ULONG len;
        if (n - pos < 2 || (len = ies[pos + 1]) > n - pos - 2)
            return FALSE;
        if (ies[pos] == 221 && len >= 6 && RtlCompareMemory(ies + pos + 2, "\x00\x50\xf2\x02", 4) == 4)
            *wmm = TRUE;
        pos += len + 2;
    }
    return TRUE;
}

static NTSTATUS assoc_body(struct brcm_wifi *w, const char *name, ULONG declared, const UCHAR *fixed,
                           ULONG fixed_len, UCHAR out[2304], ULONG *out_len, BOOLEAN *wmm)
{
    NTSTATUS rc;
    ULONG actual, n;
    if (declared < fixed_len || declared > 2304)
        return STATUS_DEVICE_DATA_ERROR;
    rc = iovar_buffer(w, FALSE, name, out, 0, declared);
    if (!NT_SUCCESS(rc)) return rc;
    actual = w->reply_size;
    n = declared - fixed_len;
    /* wl_assoc_info_t includes the fixed fields in req_len/resp_len. Some
     * firmware reports the IE-only length and returns exactly that many bytes. */
    if (actual == declared && declared <= 2304 - fixed_len)
        n = declared;
    if (n > actual || !valid_assoc_ies(w->ctl.payload, n, wmm))
        return STATUS_DEVICE_DATA_ERROR;
    RtlCopyMemory(out, fixed, fixed_len);
    RtlCopyMemory(out + fixed_len, w->ctl.payload, n);
    *out_len = fixed_len + n;
    return STATUS_SUCCESS;
}

NTSTATUS brcm_wifi_assoc_frames(struct brcm_wifi *w, struct brcm_assoc_frames *f)
{
    /* Broadcom wl_assoc_info_t packs dot11_assoc_req, the previous AP's
     * address for reassociation, and dot11_assoc_resp after three u32s. */
    UCHAR info[28] = {0};
    NTSTATUS rc = iovar_buffer(w, FALSE, "assoc_info", info, 8, 512);
    BOOLEAN tx_wmm = FALSE, rx_wmm = FALSE;
    if (!NT_SUCCESS(rc)) return rc;
    f->info_bytes = w->reply_size;
    f->declared_req = get_le32(info);
    f->declared_resp = get_le32(info + 4);
    if (w->reply_size < sizeof(info)) return STATUS_NOT_SUPPORTED;
    RtlCopyMemory(info, w->ctl.payload, sizeof(info));
    f->reassoc = (BOOLEAN)(get_le32(info + 8) & 1);
    f->response_aid = get_le16(info + 26) & 0x3fff;
    if (!get_le16(info + 14) || get_le16(info + 24) || !f->response_aid || f->response_aid > 2007)
        return STATUS_NOT_SUPPORTED;
    rc = assoc_body(w, "assoc_req_ies", f->declared_req, info + 12, f->reassoc ? 10 : 4,
                    f->request, &f->req_bytes, &tx_wmm);
    if (NT_SUCCESS(rc))
        rc = assoc_body(w, "assoc_resp_ies", f->declared_resp, info + 22, 6, f->response, &f->resp_bytes, &rx_wmm);
    f->wmm = tx_wmm && rx_wmm;
    return rc;
}

static NDIS_STATUS write_result(PVOID buffer, ULONG length, PULONG used, PULONG needed, const void *value, ULONG size)
{
    if (length < size) {
        *needed = size;
        return NDIS_STATUS_BUFFER_TOO_SHORT;
    }
    RtlCopyMemory(buffer, value, size);
    *used = size;
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS association_info(struct brcm_wifi *w, UCHAR *out, ULONG len, PULONG used, PULONG needed)
{
    NDIS_802_11_ASSOCIATION_INFORMATION info = {0};
    ULONG sizes[2], total;
    if (!w->linked)
        return NDIS_STATUS_ADAPTER_NOT_READY;
    /* The firmware may require space for its complete assoc_info record.
     * Only the two little-endian IE lengths are needed here. */
    if (!NT_SUCCESS(iovar_buffer(w, FALSE, "assoc_info", sizes, sizeof(sizes), 512)))
        return NDIS_STATUS_FAILURE;
    if (sizes[0] > 2048 || sizes[1] > 2048)
        return NDIS_STATUS_INVALID_DATA;
    BOOLEAN has_fixed = w->reply_size >= 28;
    ULONG fixed_lengths[2] = {4, 6};
    if (has_fixed && (get_le32(w->ctl.payload + 8) & 1))
        fixed_lengths[0] = 10;
    /* wl_assoc_info_t can include the fixed fields in these lengths.
     * The two *_ies replies contain only the tagged elements. */
    ULONG copied = 0;
    for (UINT i = 0; i < 2; ++i) {
        ULONG declared = sizes[i];
        if (!declared)
            continue;
        if (!NT_SUCCESS(iovar_buffer(w, FALSE, i ? "assoc_resp_ies" : "assoc_req_ies", NULL, 0, declared)))
            return NDIS_STATUS_FAILURE;
        ULONG actual = declared;
        if (has_fixed && w->reply_size != declared) {
            if (declared < fixed_lengths[i])
                return NDIS_STATUS_INVALID_DATA;
            actual -= fixed_lengths[i];
        }
        if (actual > w->reply_size)
            return NDIS_STATUS_INVALID_DATA;
        BOOLEAN wmm = FALSE;
        if (!valid_assoc_ies(w->ctl.payload, actual, &wmm))
            return NDIS_STATUS_INVALID_DATA;
        sizes[i] = actual;
        if (len >= sizeof(info) + copied + actual)
            RtlCopyMemory(out + sizeof(info) + copied, w->ctl.payload, actual);
        copied += actual;
    }
    total = sizeof(info) + copied;
    if (len < total) {
        *needed = total;
        return NDIS_STATUS_BUFFER_TOO_SHORT;
    }
    info.Length = sizeof(info);
    info.RequestIELength = sizes[0];
    info.OffsetRequestIEs = sizeof(info);
    info.ResponseIELength = sizes[1];
    info.OffsetResponseIEs = sizeof(info) + sizes[0];
    RtlCopyMemory(out, &info, sizeof(info));
    *used = total;
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS query_oid(struct brcm_wifi *w, NDIS_OID oid, PVOID out, ULONG len, PULONG used, PULONG needed)
{
    ULONG value, total;
    NDIS_STATUS status;

    switch (oid) {
    case OID_802_11_NETWORK_TYPES_SUPPORTED: {
        static const ULONG types[] = {2, Ndis802_11DS, Ndis802_11OFDM24};
        return write_result(out, len, used, needed, types, sizeof(types));
    }
    case OID_802_11_CAPABILITY: {
        static const struct {
            ULONG length, version, pmkids, count;
            NDIS_802_11_AUTHENTICATION_ENCRYPTION pairs[3];
        } cap = {sizeof(cap),
                 2,
                 BRCMF_MAX_PMKIDS,
                 3,
                 {{Ndis802_11AuthModeOpen, Ndis802_11EncryptionDisabled},
                  {Ndis802_11AuthModeWPA2, Ndis802_11Encryption3Enabled},
                  {Ndis802_11AuthModeWPA2PSK, Ndis802_11Encryption3Enabled}}};
        return write_result(out, len, used, needed, &cap, sizeof(cap));
    }
    case OID_802_11_PMKID:
        if (w->auth != Ndis802_11AuthModeWPA2)
            return NDIS_STATUS_INVALID_DATA;
        total = FIELD_OFFSET(NDIS_802_11_PMKID, BSSIDInfo) + w->pmkids.count * sizeof(BSSID_INFO);
        if (len < total) {
            *needed = total;
            return NDIS_STATUS_BUFFER_TOO_SHORT;
        }
        RtlCopyMemory(out, &total, sizeof(total));
        RtlCopyMemory((UCHAR *)out + sizeof(total), &w->pmkids, total - sizeof(total));
        *used = total;
        return NDIS_STATUS_SUCCESS;
    case OID_802_11_ASSOCIATION_INFORMATION:
        return association_info(w, out, len, used, needed);
    case OID_802_11_BSSID_LIST:
        lock_state(w);
        total = sizeof(ULONG) + w->scan_bytes;
        if (len < total) {
            *needed = total;
            status = NDIS_STATUS_BUFFER_TOO_SHORT;
        } else {
            RtlCopyMemory(out, &w->scan_count, sizeof(ULONG));
            RtlCopyMemory((UCHAR *)out + sizeof(ULONG), w->scan, w->scan_bytes);
            *used = total;
            status = NDIS_STATUS_SUCCESS;
        }
        KeReleaseMutex(&w->state_lock, FALSE);
        return status;
    case OID_802_11_RSSI: {
        /* Firmware accepts a 12-byte scb_val and may return just its RSSI. */
        RtlZeroMemory(w->ctl.payload, 12);
        if (!w->linked || !NT_SUCCESS(exchange(w, BRCMF_C_GET_RSSI, FALSE, 12, sizeof(ULONG))))
            return NDIS_STATUS_ADAPTER_NOT_READY;
        value = get_le32(w->ctl.payload);
        break;
    }
    case OID_802_11_AUTHENTICATION_MODE:
        value = w->auth;
        break;
    case OID_802_11_ENCRYPTION_STATUS:
        value = w->encryption;
        if (value == Ndis802_11Encryption3Enabled && !w->pairwise_key)
            value = Ndis802_11Encryption3KeyAbsent;
        break;
    case OID_802_11_INFRASTRUCTURE_MODE:
        value = Ndis802_11Infrastructure;
        break;
    case OID_802_11_NETWORK_TYPE_IN_USE:
        value = Ndis802_11OFDM24;
        break;
    case OID_802_11_PRIVACY_FILTER:
        value = w->privacy;
        break;
    case OID_802_11_POWER_MODE:
        value = w->power;
        break;
    case OID_802_11_SUPPORTED_RATES: {
        NDIS_802_11_RATES_EX rates = {0};
        RtlCopyMemory(rates, brcm_wifi_legacy_rates, sizeof(brcm_wifi_legacy_rates));
        return write_result(out, len, used, needed, rates, sizeof(rates));
    }
    case OID_802_11_CONFIGURATION: {
        NDIS_802_11_CONFIGURATION config = {0};
        ULONG channels[3];
        config.Length = sizeof(config);
        config.FHConfig.Length = sizeof(config.FHConfig);
        if (!NT_SUCCESS(get_cmd(w, BRCMF_C_GET_CHANNEL, channels, sizeof(channels))) ||
            !NT_SUCCESS(get_cmd(w, BRCMF_C_GET_BCNPRD, &config.BeaconPeriod, sizeof(ULONG))))
            return NDIS_STATUS_FAILURE;
        config.DSConfig = brcm_wifi_frequency_khz(channels[0]);
        return write_result(out, len, used, needed, &config, sizeof(config));
    }
    case OID_802_11_SSID: {
        NDIS_802_11_SSID ssid = {0};
        if (w->linked) {
            if (!NT_SUCCESS(get_cmd(w, BRCMF_C_GET_SSID, &ssid, sizeof(ssid))) || ssid.SsidLength > sizeof(ssid.Ssid))
                return NDIS_STATUS_FAILURE;
        }
        return write_result(out, len, used, needed, &ssid, sizeof(ssid));
    }
    case OID_802_11_BSSID: {
        UCHAR address[6];
        if (!w->linked || !NT_SUCCESS(get_cmd(w, BRCMF_C_GET_BSSID, address, sizeof(address))))
            return NDIS_STATUS_ADAPTER_NOT_READY;
        return write_result(out, len, used, needed, address, sizeof(address));
    }
    default:
        return NDIS_STATUS_NOT_SUPPORTED;
    }
    return write_result(out, len, used, needed, &value, sizeof(value));
}

static NTSTATUS disassociate(struct brcm_wifi *w)
{
    struct {
        ULONG reason;
        UCHAR bssid[6];
    } scb = {3, {0}};
    InterlockedExchange(&w->joining, 0);
    if (w->linked)
        (void)get_cmd(w, BRCMF_C_GET_BSSID, scb.bssid, sizeof(scb.bssid));
    return set_cmd(w, BRCMF_C_DISASSOC, &scb, sizeof(scb));
}

static NTSTATUS join(struct brcm_wifi *w, const NDIS_802_11_SSID *ssid, const UCHAR *pmkid)
{
    /* RSN with CCMP, one AKM and room for one BSSID-specific PMKID. */
    UCHAR rsn[40] = {48, 20, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 2, 0, 0};
    ULONG rsn_len = 22;
    struct {
        NDIS_802_11_SSID ssid;
        UCHAR bssid[6];
        ULONG chanspec_count;
    } req = {0};
    BOOLEAN enterprise = w->auth == Ndis802_11AuthModeWPA2;
    BOOLEAN secure = enterprise || w->auth == Ndis802_11AuthModeWPA2PSK;
    NTSTATUS status;

    if (!ssid->SsidLength)
        return disassociate(w);
    DbgPrint("brcmfmac: join auth %lu encryption %lu\n", w->auth, w->encryption);
    if (secure != (w->encryption == Ndis802_11Encryption3Enabled))
        return STATUS_INVALID_PARAMETER;
    if (w->linked || w->joining) {
        status = disassociate(w);
        if (!NT_SUCCESS(status))
            return status;
    }
    status = brcm_wifi_radio(w, FALSE);
    if (!NT_SUCCESS(status))
        return status;
    InterlockedExchange(&w->pairwise_key, 0);
    if (enterprise) {
        ULONG i;
        rsn[19] = 1; /* IEEE 802.1X AKM */
        /* Restore the firmware cache on warm start or after a reset.
         * The firmware selects the BSSID on wildcard joins. */
        status = iovar(w, TRUE, "pmkid_info", &w->pmkids, sizeof(w->pmkids));
        if (!NT_SUCCESS(status))
            return status;
        for (i = 0; i < w->pmkids.count; ++i) {
            const struct brcm_pmkid *entry = &w->pmkids.entries[i];
            if (RtlCompareMemory(w->target_bssid, entry->bssid, 6) == 6) {
                pmkid = entry->pmkid;
                break;
            }
        }
    }
    if (secure && pmkid) {
        rsn[22] = 1;
        RtlCopyMemory(rsn + 24, pmkid, 16);
        rsn_len = sizeof(rsn);
        rsn[1] = (UCHAR)(rsn_len - 2);
    }
    status = iovar(w, TRUE, "wpaie", rsn, secure ? rsn_len : 0);
    if (!NT_SUCCESS(status))
        return status;
    status = var_u32(w, "wpa_auth", enterprise ? 0x40 : secure ? 0x80 : 0);
    if (!NT_SUCCESS(status))
        return status;
    status = set_u32(w, BRCMF_C_SET_AUTH, 0);
    if (!NT_SUCCESS(status))
        return status;
    status = var_u32(w, "wsec", secure ? 4 : 0);
    if (!NT_SUCCESS(status))
        return status;
    req.ssid.SsidLength = ssid->SsidLength;
    RtlCopyMemory(req.ssid.Ssid, ssid->Ssid, ssid->SsidLength);
    RtlCopyMemory(req.bssid, w->target_bssid, 6);
    InterlockedExchange(&w->joining, 1);
    status = set_cmd(w, BRCMF_C_SET_SSID, &req, sizeof(req));
    if (!NT_SUCCESS(status))
        InterlockedExchange(&w->joining, 0);
    return status;
}

NDIS_STATUS brcm_wifi_station_key(struct brcm_wifi *w, BOOLEAN add, BOOLEAN pairwise, ULONG id,
                                  const UCHAR peer[6], const UCHAR *material, ULONG length, const UCHAR *rsc)
{
    struct brcm_wsec_key key = {0};
    ULONG generation;
    static const UCHAR broadcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    NTSTATUS status;

    if (id > 3 || (add && !material))
        return NDIS_STATUS_INVALID_DATA;
    key.index = id;
    lock_state(w);
    generation = w->association_generation;
    if (add && (!w->linked || (RtlCompareMemory(peer, w->associated_bssid, 6) != 6 &&
                               (pairwise || RtlCompareMemory(peer, broadcast, 6) != 6)))) {
        KeReleaseMutex(&w->state_lock, FALSE);
        return NDIS_STATUS_ADAPTER_NOT_READY;
    }
    KeReleaseMutex(&w->state_lock, FALSE);
    if (pairwise) {
        if ((peer[0] & 1) || key.index != 0)
            return NDIS_STATUS_INVALID_DATA;
        RtlCopyMemory(key.peer, peer, 6);
    } else {
        key.flags = 2; /* BRCMF_PRIMARY_KEY, firmware default key table */
    }
    if (add) {
        if (w->encryption != Ndis802_11Encryption3Enabled || length != BRCMF_CCMP_KEY_SIZE)
            return NDIS_STATUS_INVALID_DATA;
        key.length = length;
        key.algorithm = 4; /* CRYPTO_ALGO_AES_CCM */
        RtlCopyMemory(key.data, material, length);
        if (rsc) {
            key.rx_iv_low = get_le16(rsc);
            key.rx_iv_high = get_le32(rsc + 2);
            key.iv_initialized = 1;
        }
    }
    status = iovar(w, TRUE, "wsec_key", &key, sizeof(key));
    RtlSecureZeroMemory(&key, sizeof(key));
    RtlSecureZeroMemory(w->ctl.payload, sizeof(key) + sizeof("wsec_key"));
    if (!NT_SUCCESS(status))
        return NDIS_STATUS_FAILURE;
    lock_state(w);
    if (generation != w->association_generation) {
        KeReleaseMutex(&w->state_lock, FALSE);
        return NDIS_STATUS_ADAPTER_NOT_READY;
    }
    if (pairwise)
        InterlockedExchange(&w->pairwise_key, add);
    KeReleaseMutex(&w->state_lock, FALSE);
    DbgPrint("brcmfmac: %s %s CCMP key\n", add ? "installed" : "removed", pairwise ? "pairwise" : "group");
    return NDIS_STATUS_SUCCESS;
}

NTSTATUS brcm_wifi_associate(struct brcm_wifi *w, const UCHAR *ssid, ULONG length,
                             const UCHAR bssid[6], BOOLEAN secure, BOOLEAN exclude_unencrypted, const UCHAR *pmkid)
{
    NDIS_802_11_SSID target = {0};
    NTSTATUS status;
    if (!length || length > sizeof(target.Ssid) || (bssid[0] & 1))
        return STATUS_INVALID_PARAMETER;
    status = set_u32(w, BRCMF_C_SET_WEP_RESTRICT, exclude_unencrypted);
    if (!NT_SUCCESS(status))
        return status;
    w->auth = secure ? Ndis802_11AuthModeWPA2PSK : Ndis802_11AuthModeOpen;
    w->encryption = secure ? Ndis802_11Encryption3Enabled : Ndis802_11EncryptionDisabled;
    RtlCopyMemory(w->target_bssid, bssid, 6);
    RtlCopyMemory(target.Ssid, ssid, length);
    target.SsidLength = length;
    return join(w, &target, pmkid);
}

static void clear_association(struct brcm_wifi *w)
{
    lock_state(w);
    ++w->association_generation;
    InterlockedExchange(&w->linked, 0);
    InterlockedExchange(&w->pairwise_key, 0);
    RtlZeroMemory(w->associated_bssid, 6);
    KeReleaseMutex(&w->state_lock, FALSE);
}

NTSTATUS brcm_wifi_leave(struct brcm_wifi *w)
{
    NTSTATUS status = disassociate(w);
    clear_association(w);
    return status;
}

NTSTATUS brcm_wifi_association_status(struct brcm_wifi *w, UCHAR bssid[6])
{
    NTSTATUS status;
    lock_state(w);
    status = w->joining ? STATUS_PENDING : w->linked ? STATUS_SUCCESS : STATUS_CONNECTION_REFUSED;
    if (status == STATUS_SUCCESS)
        RtlCopyMemory(bssid, w->associated_bssid, 6);
    KeReleaseMutex(&w->state_lock, FALSE);
    return status;
}

static NDIS_STATUS set_key_oid(struct brcm_wifi *w, BOOLEAN add, const UCHAR *input, ULONG len,
                               PULONG used, PULONG needed)
{
    ULONG minimum = add ? FIELD_OFFSET(NDIS_802_11_KEY, KeyMaterial) + BRCMF_CCMP_KEY_SIZE :
                          sizeof(NDIS_802_11_REMOVE_KEY);
    ULONG declared, flags, key_length = 0;
    const UCHAR *peer, *material = NULL, *rsc = NULL;
    NDIS_STATUS rc;

    if (len < minimum) {
        *needed = minimum;
        return NDIS_STATUS_INVALID_LENGTH;
    }
    declared = get_le32(input);
    flags = get_le32(input + 4);
    if (declared < minimum || declared > len || (flags & 0x1ffffffcU))
        return NDIS_STATUS_INVALID_DATA;
    if (add) {
        peer = input + FIELD_OFFSET(NDIS_802_11_KEY, BSSID);
        key_length = get_le32(input + FIELD_OFFSET(NDIS_802_11_KEY, KeyLength));
        material = input + FIELD_OFFSET(NDIS_802_11_KEY, KeyMaterial);
        if (flags & 0x20000000U)
            rsc = input + FIELD_OFFSET(NDIS_802_11_KEY, KeyRSC);
    } else {
        peer = input + FIELD_OFFSET(NDIS_802_11_REMOVE_KEY, BSSID);
    }
    rc = brcm_wifi_station_key(w, add, !!(flags & 0x40000000U), flags & 3, peer, material, key_length, rsc);
    if (rc == NDIS_STATUS_SUCCESS)
        *used = declared;
    return rc;
}

static NDIS_STATUS set_oid(struct brcm_wifi *w, NDIS_OID oid, const UCHAR *data, ULONG len, PULONG used, PULONG needed)
{
    ULONG size, value;
    NTSTATUS status = STATUS_SUCCESS;

    switch (oid) {
    case OID_802_11_PMKID: {
        struct brcm_pmk_list list = {0};
        if (w->auth != Ndis802_11AuthModeWPA2)
            return NDIS_STATUS_INVALID_DATA;
        size = FIELD_OFFSET(NDIS_802_11_PMKID, BSSIDInfo);
        if (len < size)
            goto short_input;
        list.count = get_le32(data + sizeof(ULONG));
        if (list.count > BRCMF_MAX_PMKIDS)
            return NDIS_STATUS_INVALID_DATA;
        size += list.count * sizeof(BSSID_INFO);
        if (len < size)
            goto short_input;
        if (get_le32(data) != size)
            return NDIS_STATUS_INVALID_DATA;
        RtlCopyMemory(list.entries, data + FIELD_OFFSET(NDIS_802_11_PMKID, BSSIDInfo), list.count * sizeof(BSSID_INFO));
        status = iovar(w, TRUE, "pmkid_info", &list, sizeof(list));
        if (!NT_SUCCESS(status))
            return NDIS_STATUS_FAILURE;
        w->pmkids = list;
        *used = size;
        return NDIS_STATUS_SUCCESS;
    }
    case OID_802_11_BSSID_LIST_SCAN:
        status = brcm_wifi_scan(w, FALSE, NULL, 0);
        break;
    case OID_802_11_DISASSOCIATE:
        /* Even if the AP has already gone away, the OID still requests radio-off. */
        if (w->linked || w->joining)
            (void)disassociate(w);
        status = brcm_wifi_radio(w, TRUE);
        if (NT_SUCCESS(status))
            clear_association(w);
        break;
    case OID_802_11_ADD_KEY:
    case OID_802_11_REMOVE_KEY:
        return set_key_oid(w, oid == OID_802_11_ADD_KEY, data, len, used, needed);
    case OID_802_11_SSID:
        size = sizeof(NDIS_802_11_SSID);
        if (len < size)
            goto short_input;
        if (get_le32(data) > NDIS_802_11_LENGTH_SSID)
            return NDIS_STATUS_INVALID_DATA;
        status = join(w, (const NDIS_802_11_SSID *)data, NULL);
        break;
    case OID_802_11_BSSID:
        size = 6;
        if (len < size)
            goto short_input;
        if ((data[0] & 1) && RtlCompareMemory(data, "\xff\xff\xff\xff\xff\xff", 6) != 6)
            return NDIS_STATUS_INVALID_DATA;
        RtlCopyMemory(w->target_bssid, data, 6);
        break;
    case OID_802_11_AUTHENTICATION_MODE:
    case OID_802_11_ENCRYPTION_STATUS:
    case OID_802_11_PRIVACY_FILTER:
    case OID_802_11_INFRASTRUCTURE_MODE:
    case OID_802_11_NETWORK_TYPE_IN_USE:
    case OID_802_11_POWER_MODE:
        size = sizeof(ULONG);
        if (len < size)
            goto short_input;
        value = get_le32(data);
        switch (oid) {
        case OID_802_11_AUTHENTICATION_MODE:
            DbgPrint("brcmfmac: requested authentication mode %lu\n", value);
            if (value != Ndis802_11AuthModeOpen && value != Ndis802_11AuthModeWPA2 &&
                value != Ndis802_11AuthModeWPA2PSK)
                return NDIS_STATUS_NOT_SUPPORTED;
            w->auth = value;
            break;
        case OID_802_11_ENCRYPTION_STATUS:
            if (value != Ndis802_11EncryptionDisabled && value != Ndis802_11Encryption3Enabled)
                return NDIS_STATUS_NOT_SUPPORTED;
            w->encryption = value;
            break;
        case OID_802_11_PRIVACY_FILTER:
            if (value > Ndis802_11PrivFilter8021xWEP)
                return NDIS_STATUS_INVALID_DATA;
            status = set_u32(w, BRCMF_C_SET_WEP_RESTRICT, value);
            if (NT_SUCCESS(status))
                w->privacy = value;
            break;
        case OID_802_11_INFRASTRUCTURE_MODE:
            if (value != Ndis802_11Infrastructure)
                return NDIS_STATUS_NOT_SUPPORTED;
            status = set_u32(w, BRCMF_C_SET_INFRA, 1);
            break;
        case OID_802_11_NETWORK_TYPE_IN_USE:
            if (value != Ndis802_11OFDM24 && value != Ndis802_11Automode)
                return NDIS_STATUS_NOT_SUPPORTED;
            break;
        default: /* OID_802_11_POWER_MODE, CAM / max PSP / fast PSP */
            if (value >= Ndis802_11PowerModeMax)
                return NDIS_STATUS_INVALID_DATA;
            status = set_u32(w, BRCMF_C_SET_PM, value);
            if (NT_SUCCESS(status))
                w->power = value;
            break;
        }
        break;
    default:
        return NDIS_STATUS_NOT_SUPPORTED;
    }
    if (!NT_SUCCESS(status))
        return NDIS_STATUS_FAILURE;
    *used = len;
    return NDIS_STATUS_SUCCESS;
short_input:
    *needed = size;
    return NDIS_STATUS_INVALID_LENGTH;
}

NDIS_STATUS brcm_wifi_oid(struct brcm_wifi *w, BOOLEAN set, NDIS_OID oid, PVOID data, ULONG length, PULONG used,
                          PULONG needed)
{
    *used = *needed = 0;
    if (length && !data)
        return NDIS_STATUS_INVALID_DATA;
    if (set)
        return set_oid(w, oid, data, length, used, needed);
    return query_oid(w, oid, data, length, used, needed);
}
