/* SPDX-License-Identifier: ISC
 * Windows 2000/XP NDIS 5.x upper edge for USB FullMAC adapters.
 */
#include "wifi.h"
#include "usb.h"

#define BRCM_TAG 0x4d637242UL /* BrcM */
#define FRAME_SIZE 1514
#define BCDC_HEAD 4
#define MCAST_MAX 32
#define TX_BATCH 16
#define RX_SIZE 8192
#define FILTER_BITS                                                                                                    \
    (NDIS_PACKET_TYPE_DIRECTED | NDIS_PACKET_TYPE_MULTICAST | NDIS_PACKET_TYPE_ALL_MULTICAST |                         \
     NDIS_PACKET_TYPE_BROADCAST)

NTSYSAPI NTSTATUS NTAPI ZwWaitForSingleObject(HANDLE, BOOLEAN, PLARGE_INTEGER);

/* All adapters use the version selected when the miniport is registered. */
#ifdef _X86_
static UCHAR ndis_minor_version = NDIS_MINIPORT_MINOR_VERSION;
#else
enum { ndis_minor_version = NDIS_MINIPORT_MINOR_VERSION };
#endif

struct oid_request {
    LIST_ENTRY link;
    BOOLEAN set;
    NDIS_OID oid;
    PVOID data;
    ULONG length;
    PULONG used;
    PULONG needed;
};

struct adapter {
    NDIS_HANDLE handle;
    struct brcm_usb *usb;
    struct brcm_wifi *wifi;
    HANDLE commands, receiver;
    KSPIN_LOCK lock;
    KEVENT wake;
    LIST_ENTRY queue, reset_marker;
    struct oid_request oid; /* NDIS serializes OID requests until completion. */
    BOOLEAN resetting, removed;
    volatile LONG stopping, connected, rx_failed;
    ULONG filter, lookahead, multicast_count;
    UCHAR multicast[MCAST_MAX * 6], mac[6];
    ULONG64 tx_ok, rx_ok, tx_errors, rx_errors;
    NDIS_HANDLE packet_pool, buffer_pool;
    PNDIS_PACKET rx_packet;
    PNDIS_BUFFER rx_buffer;
    UCHAR rx_usb[RX_SIZE], rx_ethernet[FRAME_SIZE], tx[BCDC_HEAD + FRAME_SIZE];
};

static const NDIS_OID generic_oids[] = {OID_GEN_SUPPORTED_LIST,
                                        OID_GEN_HARDWARE_STATUS,
                                        OID_GEN_MEDIA_SUPPORTED,
                                        OID_GEN_MEDIA_IN_USE,
                                        OID_GEN_MAXIMUM_LOOKAHEAD,
                                        OID_GEN_MAXIMUM_FRAME_SIZE,
                                        OID_GEN_LINK_SPEED,
                                        OID_GEN_TRANSMIT_BUFFER_SPACE,
                                        OID_GEN_RECEIVE_BUFFER_SPACE,
                                        OID_GEN_TRANSMIT_BLOCK_SIZE,
                                        OID_GEN_RECEIVE_BLOCK_SIZE,
                                        OID_GEN_VENDOR_ID,
                                        OID_GEN_VENDOR_DESCRIPTION,
                                        OID_GEN_CURRENT_PACKET_FILTER,
                                        OID_GEN_CURRENT_LOOKAHEAD,
                                        OID_GEN_DRIVER_VERSION,
                                        OID_GEN_MAXIMUM_TOTAL_SIZE,
                                        OID_GEN_MAC_OPTIONS,
                                        OID_GEN_MEDIA_CONNECT_STATUS,
                                        OID_GEN_MAXIMUM_SEND_PACKETS,
                                        OID_GEN_VENDOR_DRIVER_VERSION,
                                        OID_GEN_PHYSICAL_MEDIUM,
                                        OID_GEN_XMIT_OK,
                                        OID_GEN_RCV_OK,
                                        OID_GEN_XMIT_ERROR,
                                        OID_GEN_RCV_ERROR,
                                        OID_GEN_RCV_NO_BUFFER,
                                        OID_802_3_PERMANENT_ADDRESS,
                                        OID_802_3_CURRENT_ADDRESS,
                                        OID_802_3_MULTICAST_LIST,
                                        OID_802_3_MAXIMUM_LIST_SIZE,
                                        OID_802_3_RCV_ERROR_ALIGNMENT,
                                        OID_802_3_XMIT_ONE_COLLISION,
                                        OID_802_3_XMIT_MORE_COLLISIONS};

static NDIS_STATUS oid_copy(struct oid_request *r, const void *value, ULONG size)
{
    if (r->length < size) {
        *r->needed = size;
        return NDIS_STATUS_INVALID_LENGTH;
    }
    if (size)
        RtlCopyMemory(r->data, value, size);
    *r->used = size;
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS supported_oids(struct oid_request *r)
{
    NDIS_OID *list = r->data;
    UINT n = sizeof(generic_oids) / sizeof(*list) + brcm_wifi_oid_count;
    UINT i, j;
    ULONG bytes = n * sizeof(*list);
    if (r->length < bytes) {
        *r->needed = bytes;
        return NDIS_STATUS_INVALID_LENGTH;
    }
    RtlCopyMemory(list, generic_oids, sizeof(generic_oids));
    RtlCopyMemory(list + RTL_NUMBER_OF(generic_oids), brcm_wifi_oids, brcm_wifi_oid_count * sizeof(*list));
    for (i = 1; i < n; ++i) {
        NDIS_OID key = list[i];
        for (j = i; j && list[j - 1] > key; --j)
            list[j] = list[j - 1];
        list[j] = key;
    }
    *r->used = bytes;
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS query_oid(struct adapter *a, struct oid_request *r)
{
    static const char description[] = "Broadcom BCM43143 USB FullMAC";
    USHORT version = (NDIS_MINIPORT_MAJOR_VERSION << 8) | ndis_minor_version;
    ULONG value = 0;
    switch (r->oid) {
    case OID_GEN_SUPPORTED_LIST:
        return supported_oids(r);
    case OID_GEN_HARDWARE_STATUS:
        value = NdisHardwareStatusReady;
        break;
    case OID_GEN_MEDIA_SUPPORTED:
    case OID_GEN_MEDIA_IN_USE:
        value = NdisMedium802_3;
        break;
    case OID_GEN_PHYSICAL_MEDIUM:
        value = NdisPhysicalMediumWirelessLan;
        break;
    case OID_GEN_MAXIMUM_LOOKAHEAD:
    case OID_GEN_MAXIMUM_FRAME_SIZE:
        value = FRAME_SIZE - 14;
        break;
    case OID_GEN_LINK_SPEED:
        if (a->connected && !NT_SUCCESS(brcm_wifi_rate(a->wifi, &value)))
            return NDIS_STATUS_FAILURE;
        break;
    case OID_GEN_TRANSMIT_BUFFER_SPACE:
    case OID_GEN_RECEIVE_BUFFER_SPACE:
    case OID_GEN_TRANSMIT_BLOCK_SIZE:
    case OID_GEN_RECEIVE_BLOCK_SIZE:
    case OID_GEN_MAXIMUM_TOTAL_SIZE:
        value = FRAME_SIZE;
        break;
    case OID_GEN_VENDOR_ID:
        /* NDIS stores the three OUI bytes in network order in memory. */
        RtlCopyMemory(&value, a->mac, 3);
        break;
    case OID_GEN_VENDOR_DESCRIPTION:
        return oid_copy(r, description, sizeof(description));
    case OID_GEN_CURRENT_PACKET_FILTER:
        value = a->filter;
        break;
    case OID_GEN_CURRENT_LOOKAHEAD:
        value = a->lookahead;
        break;
    case OID_GEN_DRIVER_VERSION:
        return oid_copy(r, &version, sizeof(version));
    case OID_GEN_MAC_OPTIONS:
        value = NDIS_MAC_OPTION_COPY_LOOKAHEAD_DATA | NDIS_MAC_OPTION_NO_LOOPBACK | NDIS_MAC_OPTION_TRANSFERS_NOT_PEND;
        break;
    case OID_GEN_MEDIA_CONNECT_STATUS:
        value = a->connected ? NdisMediaStateConnected : NdisMediaStateDisconnected;
        break;
    case OID_GEN_MAXIMUM_SEND_PACKETS:
        value = TX_BATCH;
        break;
    case OID_GEN_VENDOR_DRIVER_VERSION:
        value = 0x00010203;
        break;
    case OID_802_3_CURRENT_ADDRESS:
    case OID_802_3_PERMANENT_ADDRESS:
        return oid_copy(r, a->mac, sizeof(a->mac));
    case OID_802_3_MULTICAST_LIST:
        return oid_copy(r, a->multicast, a->multicast_count * 6);
    case OID_802_3_MAXIMUM_LIST_SIZE:
        value = MCAST_MAX;
        break;
    case OID_802_3_RCV_ERROR_ALIGNMENT:
    case OID_802_3_XMIT_ONE_COLLISION:
    case OID_802_3_XMIT_MORE_COLLISIONS:
        break;
    default:
        return brcm_wifi_oid(a->wifi, FALSE, r->oid, r->data, r->length, r->used, r->needed);
    }
    return oid_copy(r, &value, sizeof(value));
}

static NDIS_STATUS set_oid(struct adapter *a, struct oid_request *r)
{
    ULONG value;
    NDIS_STATUS status;
    KIRQL irql;
    switch (r->oid) {
    case OID_802_3_MULTICAST_LIST:
        if (r->length % 6)
            return NDIS_STATUS_INVALID_LENGTH;
        if (r->length / 6 > MCAST_MAX)
            return NDIS_STATUS_MULTICAST_FULL;
        status = brcm_wifi_filter(a->wifi, a->filter, r->data, r->length / 6);
        if (status != NDIS_STATUS_SUCCESS)
            return status;
        KeAcquireSpinLock(&a->lock, &irql);
        if (r->length)
            RtlCopyMemory(a->multicast, r->data, r->length);
        a->multicast_count = r->length / 6;
        KeReleaseSpinLock(&a->lock, irql);
        *r->used = r->length;
        return status;
    case OID_GEN_CURRENT_LOOKAHEAD:
    case OID_GEN_CURRENT_PACKET_FILTER:
        if (r->length < sizeof(value)) {
            *r->needed = sizeof(value);
            return NDIS_STATUS_INVALID_LENGTH;
        }
        RtlCopyMemory(&value, r->data, sizeof(value));
        if (r->oid == OID_GEN_CURRENT_LOOKAHEAD) {
            if (value > FRAME_SIZE - 14)
                return NDIS_STATUS_INVALID_DATA;
            a->lookahead = value;
        } else {
            if (value & ~FILTER_BITS)
                return NDIS_STATUS_NOT_SUPPORTED;
            status = brcm_wifi_filter(a->wifi, value, a->multicast, a->multicast_count);
            if (status != NDIS_STATUS_SUCCESS)
                return status;
            KeAcquireSpinLock(&a->lock, &irql);
            a->filter = value;
            KeReleaseSpinLock(&a->lock, irql);
        }
        *r->used = sizeof(value);
        return NDIS_STATUS_SUCCESS;
    default:
        return brcm_wifi_oid(a->wifi, TRUE, r->oid, r->data, r->length, r->used, r->needed);
    }
}

/* MiniportReserved holds a FIFO link until the packet is returned to NDIS.
 * Commands and sends share the FIFO so that a key update cannot overtake EAPOL. */
static NDIS_STATUS transmit(struct adapter *a, PNDIS_PACKET packet)
{
    PNDIS_BUFFER buf;
    ULONG pos = BCDC_HEAD, actual;
    NTSTATUS status;
    NdisQueryPacket(packet, NULL, NULL, &buf, NULL);
    while (buf) {
        PVOID data;
        UINT len;
        NdisQueryBufferSafe(buf, &data, &len, NormalPagePriority);
        if (len > sizeof(a->tx) - pos || (len && !data))
            return NDIS_STATUS_FAILURE;
        if (len) {
            RtlCopyMemory(a->tx + pos, data, len);
            pos += len;
        }
        NdisGetNextBuffer(buf, &buf);
    }
    if (pos < BCDC_HEAD + 14)
        return NDIS_STATUS_INVALID_PACKET;
    a->tx[0] = 2 << 4; /* BCDC v2, primary interface, no firmware signalling. */
    status = brcm_usb_bulk(a->usb, FALSE, a->tx, pos, &actual);
    return NT_SUCCESS(status) && actual == pos ? NDIS_STATUS_SUCCESS : NDIS_STATUS_FAILURE;
}

static void link_status(struct adapter *a, BOOLEAN up)
{
    if (InterlockedExchange(&a->connected, up) != up) {
        NdisMIndicateStatus(a->handle, up ? NDIS_STATUS_MEDIA_CONNECT : NDIS_STATUS_MEDIA_DISCONNECT, NULL, 0);
        NdisMIndicateStatusComplete(a->handle);
    }
}

static VOID NTAPI command_thread(PVOID context)
{
    struct adapter *a = context;
    for (;;) {
        PLIST_ENTRY entry;
        KIRQL irql;
        BOOLEAN abort;
        NDIS_STATUS status;
        KeAcquireSpinLock(&a->lock, &irql);
        if (IsListEmpty(&a->queue)) {
            BOOLEAN quit = a->stopping != 0;
            KeClearEvent(&a->wake);
            KeReleaseSpinLock(&a->lock, irql);
            if (quit)
                break;
            KeWaitForSingleObject(&a->wake, Executive, KernelMode, FALSE, NULL);
            continue;
        }
        entry = RemoveHeadList(&a->queue);
        abort = a->stopping || a->resetting;
        KeReleaseSpinLock(&a->lock, irql);
        status = NDIS_STATUS_REQUEST_ABORTED;
        if (entry == &a->oid.link) {
            BOOLEAN set = a->oid.set;
            if (!abort)
                status = set ? set_oid(a, &a->oid) : query_oid(a, &a->oid);
            if (set) {
                if (a->oid.oid == OID_802_11_DISASSOCIATE && status == NDIS_STATUS_SUCCESS)
                    link_status(a, FALSE);
                NdisMSetInformationComplete(a->handle, status);
            } else {
                NdisMQueryInformationComplete(a->handle, status);
            }
        } else if (entry == &a->reset_marker) {
            if (!a->stopping && !a->rx_failed)
                status = NT_SUCCESS(brcm_wifi_reset(a->wifi)) ? NDIS_STATUS_SUCCESS : NDIS_STATUS_HARD_ERRORS;
            link_status(a, FALSE);
            KeAcquireSpinLock(&a->lock, &irql);
            a->filter = 0;
            a->multicast_count = 0;
            a->resetting = FALSE;
            KeReleaseSpinLock(&a->lock, irql);
            NdisMResetComplete(a->handle, status, TRUE);
        } else {
            PNDIS_PACKET packet = CONTAINING_RECORD(entry, NDIS_PACKET, MiniportReserved);
            if (!abort)
                status = transmit(a, packet);
            KeAcquireSpinLock(&a->lock, &irql);
            if (status == NDIS_STATUS_SUCCESS)
                ++a->tx_ok;
            else if (!abort)
                ++a->tx_errors;
            KeReleaseSpinLock(&a->lock, irql);
            NdisMSendComplete(a->handle, packet, status);
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static BOOLEAN accepts_frame(struct adapter *a, const UCHAR *dst)
{
    static const UCHAR broadcast[6] = {255, 255, 255, 255, 255, 255};
    ULONG i;
    if (RtlEqualMemory(dst, broadcast, 6))
        return (a->filter & NDIS_PACKET_TYPE_BROADCAST) != 0;
    if (!(dst[0] & 1))
        return (a->filter & NDIS_PACKET_TYPE_DIRECTED) && RtlEqualMemory(dst, a->mac, 6);
    if (a->filter & NDIS_PACKET_TYPE_ALL_MULTICAST)
        return TRUE;
    if (a->filter & NDIS_PACKET_TYPE_MULTICAST)
        for (i = 0; i < a->multicast_count; ++i)
            if (RtlEqualMemory(dst, a->multicast + 6 * i, 6))
                return TRUE;
    return FALSE;
}

static void stop(struct adapter *a);

static VOID NTAPI receive_thread(PVOID context)
{
    struct adapter *a = context;
    UINT errors = 0;
    while (!a->stopping) {
        UCHAR *frame = a->rx_usb;
        ULONG len = 0;
        KIRQL irql;
        BOOLEAN connected = FALSE, changed = FALSE, data;
        NTSTATUS status = brcm_usb_bulk(a->usb, TRUE, frame, sizeof(a->rx_usb), &len);
        if (a->stopping)
            break;
        if (!NT_SUCCESS(status)) {
            LARGE_INTEGER pause;
            BOOLEAN unplugged = status == STATUS_DEVICE_NOT_CONNECTED || status == STATUS_NO_SUCH_DEVICE;
            KeAcquireSpinLock(&a->lock, &irql);
            ++a->rx_errors;
            KeReleaseSpinLock(&a->lock, irql);
            if (++errors >= 3 || unplugged) {
                /* NDIS 5.0 has no surprise-removal callback. Halt joins this worker. */
                if (ndis_minor_version == 0 && unplugged) {
                    a->removed = TRUE;
                    stop(a);
                }
                InterlockedExchange(&a->rx_failed, TRUE);
                link_status(a, FALSE);
                break;
            }
            pause.QuadPart = -1000000; /* Back off 100 ms after a pipe error. */
            KeDelayExecutionThread(KernelMode, FALSE, &pause);
            continue;
        }
        errors = 0;
        data = brcm_wifi_rx(a->wifi, &frame, &len, &connected, &changed);
        if (changed)
            link_status(a, connected);
        if (!data || len < 14 || len > FRAME_SIZE)
            continue;
        KeAcquireSpinLock(&a->lock, &irql);
        data = !a->resetting && accepts_frame(a, frame);
        if (data)
            ++a->rx_ok;
        KeReleaseSpinLock(&a->lock, irql);
        if (data) {
            RtlCopyMemory(a->rx_ethernet, frame, len);
            NdisAdjustBufferLength(a->rx_buffer, len);
            NdisRecalculatePacketCounts(a->rx_packet);
            NDIS_SET_PACKET_HEADER_SIZE(a->rx_packet, 14);
            /* Protocols must copy before returning. One RX worker owns this MDL. */
            NDIS_SET_PACKET_STATUS(a->rx_packet, NDIS_STATUS_RESOURCES);
            NdisMIndicateReceivePacket(a->handle, &a->rx_packet, 1);
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID NTAPI send_packets(NDIS_HANDLE context, PPNDIS_PACKET packets, UINT count)
{
    struct adapter *a = context;
    KIRQL irql;
    UINT i;
    KeAcquireSpinLock(&a->lock, &irql);
    if (!a->stopping && !a->resetting) {
        for (i = 0; i < count; ++i)
            InsertTailList(&a->queue, (PLIST_ENTRY)packets[i]->MiniportReserved);
        KeSetEvent(&a->wake, IO_NO_INCREMENT, FALSE);
        KeReleaseSpinLock(&a->lock, irql);
        return;
    }
    KeReleaseSpinLock(&a->lock, irql);
    for (i = 0; i < count; ++i)
        NdisMSendComplete(a->handle, packets[i], NDIS_STATUS_REQUEST_ABORTED);
}

static VOID NTAPI cancel_send(NDIS_HANDLE context, PVOID id)
{
    struct adapter *a = context;
    LIST_ENTRY cancelled;
    PLIST_ENTRY node, next;
    KIRQL irql;
    InitializeListHead(&cancelled);
    KeAcquireSpinLock(&a->lock, &irql);
    for (node = a->queue.Flink; node != &a->queue; node = next) {
        PNDIS_PACKET p;
        next = node->Flink;
        if (node == &a->oid.link || node == &a->reset_marker)
            continue;
        p = CONTAINING_RECORD(node, NDIS_PACKET, MiniportReserved);
        if (NdisGetPacketCancelId(p) == id) {
            RemoveEntryList(node);
            InsertTailList(&cancelled, node);
        }
    }
    KeReleaseSpinLock(&a->lock, irql);
    while (!IsListEmpty(&cancelled)) {
        node = RemoveHeadList(&cancelled);
        NdisMSendComplete(a->handle, CONTAINING_RECORD(node, NDIS_PACKET, MiniportReserved),
                          NDIS_STATUS_REQUEST_ABORTED);
    }
}

static NDIS_STATUS queue_oid(struct adapter *a, BOOLEAN set, NDIS_OID oid, PVOID data, ULONG length, PULONG used,
                             PULONG needed)
{
    KIRQL irql;
    NDIS_STATUS status;
    *used = *needed = 0;
    KeAcquireSpinLock(&a->lock, &irql);
    if (a->stopping || a->resetting) {
        status = a->stopping ? NDIS_STATUS_CLOSING : NDIS_STATUS_RESET_IN_PROGRESS;
    } else {
        a->oid.set = set;
        a->oid.oid = oid;
        a->oid.data = data;
        a->oid.length = length;
        a->oid.used = used;
        a->oid.needed = needed;
        InsertTailList(&a->queue, &a->oid.link);
        KeSetEvent(&a->wake, IO_NO_INCREMENT, FALSE);
        status = NDIS_STATUS_PENDING;
    }
    KeReleaseSpinLock(&a->lock, irql);
    return status;
}

static NDIS_STATUS NTAPI query(NDIS_HANDLE context, NDIS_OID oid, PVOID data, ULONG length, PULONG used, PULONG needed)
{
    struct adapter *a = context;
    struct oid_request r = {.data = data, .length = length, .used = used, .needed = needed};
    const ULONG64 *counter;
    ULONG64 count = 0;
    ULONG low;
    NDIS_STATUS status = NDIS_STATUS_SUCCESS;
    KIRQL irql;

    /* Local counters can be queried even while the worker waits on a USB write. */
    switch (oid) {
    case OID_GEN_XMIT_OK:
        counter = &a->tx_ok;
        break;
    case OID_GEN_RCV_OK:
        counter = &a->rx_ok;
        break;
    case OID_GEN_XMIT_ERROR:
        counter = &a->tx_errors;
        break;
    case OID_GEN_RCV_ERROR:
        counter = &a->rx_errors;
        break;
    case OID_GEN_RCV_NO_BUFFER:
        counter = NULL;
        break;
    default:
        return queue_oid(a, FALSE, oid, data, length, used, needed);
    }

    *used = *needed = 0;
    KeAcquireSpinLock(&a->lock, &irql);
    if (a->stopping || a->resetting)
        status = a->stopping ? NDIS_STATUS_CLOSING : NDIS_STATUS_RESET_IN_PROGRESS;
    else if (counter)
        count = *counter;
    KeReleaseSpinLock(&a->lock, irql);
    if (status != NDIS_STATUS_SUCCESS)
        return status;
    if (length >= sizeof(count))
        return oid_copy(&r, &count, sizeof(count));
    low = (ULONG)count;
    return oid_copy(&r, &low, sizeof(low));
}

static NDIS_STATUS NTAPI set(NDIS_HANDLE a, NDIS_OID oid, PVOID data, ULONG length, PULONG used, PULONG needed)
{
    return queue_oid(a, TRUE, oid, data, length, used, needed);
}

static NDIS_STATUS NTAPI reset(PBOOLEAN addressing, NDIS_HANDLE context)
{
    struct adapter *a = context;
    KIRQL irql;
    NDIS_STATUS status;
    *addressing = TRUE;
    KeAcquireSpinLock(&a->lock, &irql);
    if (a->stopping || a->rx_failed)
        status = NDIS_STATUS_HARD_ERRORS;
    else if (a->resetting)
        status = NDIS_STATUS_RESET_IN_PROGRESS;
    else {
        a->resetting = TRUE;
        InsertTailList(&a->queue, &a->reset_marker);
        KeSetEvent(&a->wake, IO_NO_INCREMENT, FALSE);
        status = NDIS_STATUS_PENDING;
    }
    KeReleaseSpinLock(&a->lock, irql);
    return status;
}

static BOOLEAN NTAPI check_hang(NDIS_HANDLE context)
{
    struct adapter *a = context;
    return !a->stopping && a->rx_failed;
}

static void stop(struct adapter *a)
{
    KIRQL irql;
    KeAcquireSpinLock(&a->lock, &irql);
    InterlockedExchange(&a->stopping, TRUE);
    KeSetEvent(&a->wake, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&a->lock, irql);
    if (a->usb)
        brcm_usb_stop(a->usb);
}

static VOID NTAPI pnp(NDIS_HANDLE context, NDIS_DEVICE_PNP_EVENT event, PVOID info, ULONG length)
{
    struct adapter *a = context;
    UNREFERENCED_PARAMETER(info);
    UNREFERENCED_PARAMETER(length);
    if (event == NdisDevicePnPEventSurpriseRemoved) {
        a->removed = TRUE;
        stop(a);
    }
}

static VOID NTAPI shutdown(PVOID context)
{
    /* Shutdown can run above DISPATCH_LEVEL. The USB host owns bus shutdown. */
    struct adapter *a = context;
    InterlockedExchange(&a->stopping, TRUE);
}

static void join(HANDLE thread)
{
    if (thread) {
        ZwWaitForSingleObject(thread, FALSE, NULL);
        ZwClose(thread);
    }
}

static void release_adapter(struct adapter *a)
{
    stop(a);
    join(a->commands);
    join(a->receiver);
    if (a->wifi)
        brcm_wifi_close(a->wifi);
    if (a->usb)
        brcm_usb_close(a->usb, a->removed);
    if (a->rx_packet) {
        NdisReinitializePacket(a->rx_packet);
        NdisFreePacket(a->rx_packet);
    }
    if (a->rx_buffer)
        NdisFreeBuffer(a->rx_buffer);
    if (a->packet_pool)
        NdisFreePacketPool(a->packet_pool);
    if (a->buffer_pool)
        NdisFreeBufferPool(a->buffer_pool);
    ExFreePoolWithTag(a, BRCM_TAG);
}

static VOID NTAPI halt(NDIS_HANDLE context)
{
    struct adapter *a = context;
    if (ndis_minor_version == 0)
        NdisMDeregisterAdapterShutdownHandler(a->handle);
    release_adapter(a);
}

static NDIS_STATUS allocate_rx(struct adapter *a)
{
    NDIS_STATUS status;
    NdisAllocatePacketPool(&status, &a->packet_pool, 1, 0);
    if (status != NDIS_STATUS_SUCCESS)
        return status;
    NdisAllocateBufferPool(&status, &a->buffer_pool, 1);
    if (status != NDIS_STATUS_SUCCESS)
        return status;
    NdisAllocatePacket(&status, &a->rx_packet, a->packet_pool);
    if (status != NDIS_STATUS_SUCCESS)
        return status;
    NdisAllocateBuffer(&status, &a->rx_buffer, a->buffer_pool, a->rx_ethernet, sizeof(a->rx_ethernet));
    if (status == NDIS_STATUS_SUCCESS)
        NdisChainBufferAtFront(a->rx_packet, a->rx_buffer);
    return status;
}

static NDIS_STATUS NTAPI initialize(PNDIS_STATUS open_error, PUINT selected, PNDIS_MEDIUM media, UINT media_count,
                                    NDIS_HANDLE handle, NDIS_HANDLE configuration)
{
    struct adapter *a;
    OBJECT_ATTRIBUTES attr;
    PDEVICE_OBJECT lower = NULL;
    NTSTATUS status;
    UINT i, stage = 1;
    UNREFERENCED_PARAMETER(configuration);
    *open_error = NDIS_STATUS_SUCCESS;
    for (i = 0; i < media_count; ++i)
        if (media[i] == NdisMedium802_3)
            break;
    if (i == media_count)
        return NDIS_STATUS_UNSUPPORTED_MEDIA;
    *selected = i;
    a = ExAllocatePoolWithTag(NonPagedPool, sizeof(*a), BRCM_TAG);
    if (!a)
        return NDIS_STATUS_RESOURCES;
    RtlZeroMemory(a, sizeof(*a));
    a->handle = handle;
    a->lookahead = FRAME_SIZE - 14;
    InitializeListHead(&a->queue);
    KeInitializeSpinLock(&a->lock);
    KeInitializeEvent(&a->wake, NotificationEvent, FALSE);
    NdisMSetAttributesEx(handle, a, 5,
                         NDIS_ATTRIBUTE_DESERIALIZE | NDIS_ATTRIBUTE_SURPRISE_REMOVE_OK |
                             NDIS_ATTRIBUTE_USES_SAFE_BUFFER_APIS,
                         NdisInterfaceUSB);
    NdisMGetDeviceProperty(handle, NULL, NULL, &lower, NULL, NULL);
    status = lower ? brcm_usb_open(lower, NULL, &a->usb) : STATUS_NO_SUCH_DEVICE;
    if (!NT_SUCCESS(status))
        goto fail;
    stage = 2;
    status = brcm_wifi_open(a->usb, &a->wifi, a->mac);
    if (!NT_SUCCESS(status))
        goto fail;
    stage = 3;
    status = allocate_rx(a);
    if (!NT_SUCCESS(status))
        goto fail;
    InitializeObjectAttributes(&attr, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    stage = 4;
    status = PsCreateSystemThread(&a->commands, SYNCHRONIZE, &attr, NULL, NULL, command_thread, a);
    if (!NT_SUCCESS(status))
        goto fail;
    status = PsCreateSystemThread(&a->receiver, SYNCHRONIZE, &attr, NULL, NULL, receive_thread, a);
    if (!NT_SUCCESS(status))
        goto fail;
    if (ndis_minor_version == 0)
        NdisMRegisterAdapterShutdownHandler(handle, a, shutdown);
    NdisMIndicateStatus(handle, NDIS_STATUS_MEDIA_DISCONNECT, NULL, 0);
    NdisMIndicateStatusComplete(handle);
    return NDIS_STATUS_SUCCESS;
fail:
    DbgPrint("brcmfmac: initialization stage %u failed (0x%08lx)\n", stage, (ULONG)status);
    NdisWriteErrorLogEntry(handle, NDIS_ERROR_CODE_HARDWARE_FAILURE, 2, stage, (ULONG)status);
    release_adapter(a);
    return NDIS_STATUS_FAILURE;
}

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    NDIS_MINIPORT_CHARACTERISTICS c;
    NDIS_HANDLE wrapper = NULL;
    NDIS_STATUS status;
    NdisMInitializeWrapper(&wrapper, driver, registry, NULL);
    if (!wrapper)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(&c, sizeof(c));
    c.MajorNdisVersion = NDIS_MINIPORT_MAJOR_VERSION;
    c.MinorNdisVersion = NDIS_MINIPORT_MINOR_VERSION;
    c.InitializeHandler = initialize;
    c.HaltHandler = halt;
    c.CheckForHangHandler = check_hang;
    c.ResetHandler = reset;
    c.QueryInformationHandler = query;
    c.SetInformationHandler = set;
    c.SendPacketsHandler = send_packets;
    c.AdapterShutdownHandler = shutdown;
    c.PnPEventNotifyHandler = pnp;
    c.CancelSendPacketsHandler = cancel_send;
    status = NdisMRegisterMiniport(wrapper, &c, sizeof(c));
#ifdef _X86_
    if (status == NDIS_STATUS_BAD_VERSION || status == NDIS_STATUS_BAD_CHARACTERISTICS) {
        /* NDIS 5.0 consumes only the prefix preceding the 5.1 callbacks. */
        C_ASSERT(FIELD_OFFSET(NDIS_MINIPORT_CHARACTERISTICS, CancelSendPacketsHandler) ==
                 sizeof(NDIS50_MINIPORT_CHARACTERISTICS));
        c.MinorNdisVersion = 0;
        ndis_minor_version = c.MinorNdisVersion;
        status = NdisMRegisterMiniport(wrapper, &c, sizeof(NDIS50_MINIPORT_CHARACTERISTICS));
    }
#endif
    if (status == NDIS_STATUS_SUCCESS)
        DbgPrint("brcmfmac: registered NDIS 5.%u miniport\n", (UINT)ndis_minor_version);
    else
        NdisTerminateWrapper(wrapper, NULL);
    return status;
}
