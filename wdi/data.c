/* SPDX-License-Identifier: ISC */
#include "adapter.h"
#include "frame.h"

/* The default station port can scan before an AP peer exists. Keep the WDI
 * queues quiescent while disconnected and release every dequeued NBL. */
static NDIS_STATUS data_start(TAL_TXRX_HANDLE context, PWDI_TXRX_TARGET_CONFIGURATION config, PTAL_TXRX_PARAMETERS p)
{
    struct adapter *a = context;
    UNREFERENCED_PARAMETER(config);
    p->MaxOutstandingTransfers = 1;
    InterlockedExchange(&a->rx_enabled, 1);
    return NDIS_STATUS_SUCCESS;
}

static void data_stop(TAL_TXRX_HANDLE context) { InterlockedExchange(&((struct adapter *)context)->rx_enabled, 0); }
static void port_reset(TAL_TXRX_HANDLE context, WDI_PORT_ID port)
{
    UNREFERENCED_PARAMETER(context);
    UNREFERENCED_PARAMETER(port);
}
static void port_mode(TAL_TXRX_HANDLE context, WDI_PORT_ID port, WDI_OPERATION_MODE mode)
{
    UNREFERENCED_PARAMETER(mode);
    port_reset(context, port);
}
static void port_add(TAL_TXRX_HANDLE context, WDI_PORT_ID port, WDI_OPERATION_MODE mode)
{
    struct adapter *a = context;
    WDI_MAC_ADDRESS group = {{255,255,255,255,255,255}};
    if (mode & WDI_OPERATION_MODE_STA)
        a->data.PeerCreateIndication(a->data_handle, port, 0, group);
}
static void port_delete(TAL_TXRX_HANDLE context, WDI_PORT_ID port)
{
    struct adapter *a = context;
    NDIS_STATUS status;
    a->data.PeerDeleteIndication(a->data_handle, port, 0, &status);
}
static void peer_config(TAL_TXRX_HANDLE context, WDI_PORT_ID port, WDI_PEER_ID peer, PWDI_TXRX_PEER_CFG cfg)
{
    UNREFERENCED_PARAMETER(peer);
    UNREFERENCED_PARAMETER(cfg);
    port_reset(context, port);
}
static void peer_deleted(TAL_TXRX_HANDLE context, WDI_PORT_ID port, WDI_PEER_ID peer)
{
    UNREFERENCED_PARAMETER(port);
    if (peer == 1) InterlockedExchange(&((struct adapter *)context)->peer_deleting, 0);
}
static void tx_abort(TAL_TXRX_HANDLE context, WDI_PORT_ID port, WDI_PEER_ID peer, NDIS_STATUS *status)
{
    struct adapter *a = context;
    KIRQL irql;
    UNREFERENCED_PARAMETER(port);
    UNREFERENCED_PARAMETER(peer);
    KeAcquireSpinLock(&a->lock, &irql);
    a->tx_aborting = a->tx_active != 0;
    *status = a->tx_aborting ? NDIS_STATUS_PENDING : NDIS_STATUS_SUCCESS;
    KeReleaseSpinLock(&a->lock, irql);
}
static void tx_init(TAL_TXRX_HANDLE context, PNET_BUFFER_LIST nbl, NDIS_STATUS *status)
{
    UNREFERENCED_PARAMETER(nbl);
    *status = ((struct adapter *)context)->peer ? NDIS_STATUS_SUCCESS : NDIS_STATUS_MEDIA_DISCONNECTED;
}
static void tx_deinit(TAL_TXRX_HANDLE context, PNET_BUFFER_LIST nbl)
{
    UNREFERENCED_PARAMETER(context);
    UNREFERENCED_PARAMETER(nbl);
}
static void tx_send(TAL_TXRX_HANDLE context, WDI_PORT_ID port, WDI_PEER_ID peer, WDI_EXTENDED_TID tid,
                    UINT16 count, UINT32 active, BOOLEAN robust)
{
    struct adapter *a = context;
    PNET_BUFFER_LIST chain = NULL;
    UNREFERENCED_PARAMETER(port);
    UNREFERENCED_PARAMETER(peer);
    UNREFERENCED_PARAMETER(tid);
    UNREFERENCED_PARAMETER(count);
    UNREFERENCED_PARAMETER(active);
    UNREFERENCED_PARAMETER(robust);
    a->data.TxDequeueIndication(a->data_handle, WDI_QUANTUM_INVALID, 1, WDI_TX_CREDIT_INVALID, &chain);
    while (chain) {
        PNET_BUFFER_LIST next = NET_BUFFER_LIST_NEXT_NBL(chain);
        struct command *c = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*c), 'cFcB');
        BOOLEAN queued = FALSE;
        KIRQL irql;
        NET_BUFFER_LIST_NEXT_NBL(chain) = NULL;
        if (c) {
            c->adapter = a;
            c->frame = chain;
            KeAcquireSpinLock(&a->lock, &irql);
            if (a->peer && !a->tx_aborting && !a->stopping) {
                ++a->tx_active;
                InsertTailList(&a->commands, &c->entry);
                queued = TRUE;
            }
            KeReleaseSpinLock(&a->lock, irql);
            if (queued) KeSetEvent(&a->wake, IO_NO_INCREMENT, FALSE);
            else ExFreePoolWithTag(c, 'cFcB');
        }
        if (!queued) a->data.TxTransferCompleteIndication(a->data_handle, WDI_TxFrameStatus_TransferFailed, chain);
        chain = next;
    }
}
static void tx_complete(TAL_TXRX_HANDLE context, PNET_BUFFER_LIST nbl, WDI_TX_FRAME_STATUS result)
{
    UNREFERENCED_PARAMETER(result);
    tx_deinit(context, nbl);
}
static void queue_in_order(TAL_TXRX_HANDLE context, WDI_PEER_ID peer, UINT32 mask)
{
    UNREFERENCED_PARAMETER(context);
    UNREFERENCED_PARAMETER(peer);
    UNREFERENCED_PARAMETER(mask);
}
static void backlog(TAL_TXRX_HANDLE context, WDI_PORT_ID port, WDI_PEER_ID peer, BOOLEAN yes)
{
    UNREFERENCED_PARAMETER(yes);
    UNREFERENCED_PARAMETER(peer);
    port_reset(context, port);
}
static void rx_stop(TAL_TXRX_HANDLE context, WDI_PORT_ID port, NDIS_STATUS *status)
{
    struct adapter *a = context;
    KIRQL irql;
    UNREFERENCED_PARAMETER(port);
    KeAcquireSpinLock(&a->lock, &irql);
    a->rx_enabled = 0;
    a->rx_stopping = a->rx_indicating;
    *status = a->rx_stopping ? NDIS_STATUS_PENDING : NDIS_STATUS_SUCCESS;
    KeReleaseSpinLock(&a->lock, irql);
}
static void rx_flush(TAL_TXRX_HANDLE context, WDI_PORT_ID port)
{
    struct adapter *a = context;
    UNREFERENCED_PARAMETER(port);
    a->data.RxFlushConfirm(a->data_handle);
}
static void rx_get(TAL_TXRX_HANDLE context, WDI_PEER_ID peer, WDI_EXTENDED_TID tid, PNET_BUFFER_LIST *chain)
{
    struct adapter *a = context;
    UNREFERENCED_PARAMETER(peer);
    UNREFERENCED_PARAMETER(tid);
    *chain = InterlockedExchangePointer((PVOID volatile *)&a->rx_ready, NULL);
}
static void rx_restart(TAL_TXRX_HANDLE context, WDI_PORT_ID port)
{
    struct adapter *a = context;
    UNREFERENCED_PARAMETER(port);
    InterlockedExchange(&a->rx_enabled, 1);
    InterlockedExchange(&a->rx_paused, 0);
}
static void rx_resume(TAL_TXRX_HANDLE context) { InterlockedExchange(&((struct adapter *)context)->rx_paused, 0); }
static void rx_throttle(TAL_TXRX_HANDLE context, WDI_RX_THROTTLE_LEVEL level)
{
    UNREFERENCED_PARAMETER(context);
    UNREFERENCED_PARAMETER(level);
}
static void rx_rssi(TAL_TXRX_HANDLE context, PNET_BUFFER_LIST nbl, UINT8 *rssi)
{
    tx_deinit(context, nbl);
    *rssi = (UINT8)((struct adapter *)context)->last_quality;
}

static void rx_release(struct adapter *a)
{
    KIRQL irql;
    KeAcquireSpinLock(&a->lock, &irql);
    if (--a->rx_refs == 0) KeSetEvent(&a->rx_drained, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&a->lock, irql);
}
static void rx_return(TAL_TXRX_HANDLE context, PNET_BUFFER_LIST chain)
{
    struct adapter *a = context;
    while (chain) {
        PNET_BUFFER_LIST next = NET_BUFFER_LIST_NEXT_NBL(chain);
        PMDL mdl = NET_BUFFER_FIRST_MDL(NET_BUFFER_LIST_FIRST_NB(chain));
        PVOID allocation = chain->MiniportReserved[1];
        a->data.FreeWiFiFrameMetaData(a->data_handle, chain->MiniportReserved[0]);
        NdisFreeNetBufferList(chain);
        IoFreeMdl(mdl);
        ExFreePoolWithTag(allocation, 'rFcB');
        rx_release(a);
        chain = next;
    }
}

static void receive(struct adapter *a, UCHAR *eth, ULONG length, USHORT type, UCHAR tid)
{
    UCHAR *frame = NULL;
    PMDL mdl = NULL;
    PNET_BUFFER_LIST nbl = NULL;
    PWDI_FRAME_METADATA metadata;
    NDIS_STATUS rc = NDIS_STATUS_RESOURCES;
    USHORT arp = type == 0x0806 && length >= 22 ? (USHORT)(eth[20] * 256 + eth[21]) : 0;
    BOOLEAN confirm;
    KIRQL irql;
    if (arp) brcm_trace_arp("UsbRx", arp, length, STATUS_SUCCESS);
    /* Some APs send message 1 before SET_SSID reaches bulk IN. Preserve it
     * for the matching candidate until WDI has seen association completion. */
    if (type == 0x888e && a->associating && !a->peer && !a->early_length &&
        length <= sizeof(a->early_eapol) && RtlCompareMemory(eth + 6, a->bssid.Address, 6) == 6) {
        RtlCopyMemory(a->early_eapol, eth, length);
        a->early_length = length;
        a->early_tid = tid;
        return;
    }
    KeAcquireSpinLock(&a->lock, &irql);
    if (!a->peer || !a->rx_pool || !a->rx_enabled || a->rx_paused || a->stopping ||
        (a->secure && !a->pairwise && type != 0x888e)) {
        KeReleaseSpinLock(&a->lock, irql);
        if (type == 0x888e)
            brcm_trace_frame(FALSE, type, 0, (LONG)NDIS_STATUS_ADAPTER_NOT_READY);
        if (arp) brcm_trace_arp("RxBlocked", arp, length, (NTSTATUS)NDIS_STATUS_ADAPTER_NOT_READY);
        return;
    }
    a->rx_indicating = TRUE;
    ++a->rx_refs;
    KeClearEvent(&a->rx_drained);
    KeReleaseSpinLock(&a->lock, irql);
    frame = ExAllocatePool2(POOL_FLAG_NON_PAGED, length + 18, 'rFcB');
    if (!frame || !brcm_frame_from_ethernet(frame, length + 18, eth, length, a->bssid.Address)) goto finish;
    mdl = IoAllocateMdl(frame, length + 18, FALSE, FALSE, NULL);
    if (!mdl) goto finish;
    MmBuildMdlForNonPagedPool(mdl);
    nbl = NdisAllocateNetBufferAndNetBufferList(a->rx_pool, 0, 0, mdl, 0, length + 18);
    if (!nbl) goto finish;
    metadata = a->data.AllocateWiFiFrameMetaData(a->data_handle);
    if (!metadata) goto finish;
    metadata->u.rxMetaData.PayloadType = WDI_FRAME_MSDU;
    metadata->pNBL = nbl;
    nbl->MiniportReserved[0] = metadata;
    nbl->MiniportReserved[1] = frame;
    nbl->SourceHandle = a->handle;
    KeAcquireSpinLock(&a->lock, &irql);
    ++a->rx_refs; /* ReturnFrames can run inline or after the indication. */
    KeReleaseSpinLock(&a->lock, irql);
    InterlockedExchangePointer((PVOID volatile *)&a->rx_ready, nbl);
    a->data.RxInorderDataIndication(a->data_handle, WDI_RX_INDICATION_PASSIVE | WDI_RX_INDICATION_FLAG_RESOURCES,
                                    1, tid, NULL, &rc);
    if (rc == NDIS_STATUS_PAUSED) InterlockedExchange(&a->rx_paused, 1);
    if (type == 0x888e) brcm_trace_frame(FALSE, type, 0, (LONG)rc);
    nbl = InterlockedExchangePointer((PVOID volatile *)&a->rx_ready, NULL);
    if (nbl) rx_return(a, nbl);
    frame = NULL;
    mdl = NULL;
    nbl = NULL;
finish:
    if (arp) brcm_trace_arp("RxResult", arp, length, (NTSTATUS)rc);
    if (nbl) NdisFreeNetBufferList(nbl);
    if (mdl) IoFreeMdl(mdl);
    if (frame) ExFreePoolWithTag(frame, 'rFcB');
    KeAcquireSpinLock(&a->lock, &irql);
    a->rx_indicating = FALSE;
    confirm = a->rx_stopping;
    a->rx_stopping = FALSE;
    KeReleaseSpinLock(&a->lock, irql);
    if (confirm) a->data.RxStopConfirm(a->data_handle);
    rx_release(a);
}

void brcm_deliver_early_eapol(struct adapter *a)
{
    ULONG length = a->early_length;
    if (length && a->peer && a->rx_enabled && !a->rx_paused) {
        a->early_length = 0;
        receive(a, a->early_eapol, length, 0x888e, a->early_tid);
    }
}

NTSTATUS brcm_poll(struct adapter *a, ULONG timeout, ULONG tag, int *outcome)
{
    ULONG length;
    UCHAR *frame = a->rx_buffer;
    BOOLEAN linked = FALSE, changed;
    NTSTATUS rc = brcm_input_read(a, timeout, &length);
    if (tag && NT_SUCCESS(rc) && length >= 4) {
        ULONG i = 4, end = 4U + 4U * frame[3];
        if (end > length || end == 4) brcm_trace_signal(tag, 0, 0, length, 0);
        while (end <= length && i < end) {
            ULONG type = frame[i++], n, word = 0;
            if (type == 255) continue;
            if (i == end || (n = frame[i++]) > end - i) break;
            if ((type == 4 || type == 19) && n >= sizeof(word)) RtlCopyMemory(&word, frame + i, sizeof(word));
            brcm_trace_signal(tag, 0, type, n, word);
            i += n;
        }
    }
    if (!NT_SUCCESS(rc) || length < 4 || (frame[0] >> 4) != 2 || (frame[2] & 15))
        return rc;
    if (tag) *outcome = brcm_frame_tx_status(frame, length, tag);
    if (brcm_wifi_rx(a->wifi, &frame, &length, &linked, &changed))
        receive(a, frame, length, (USHORT)(frame[12] * 256 + frame[13]), a->rx_buffer[1] & 7);
    else if (changed && !linked && a->peer)
        brcm_station_down(a, WDI_ASSOC_STATUS_DISASSOCIATE_UNABLE_TO_MAINTAIN);
    return rc;
}

void brcm_send_frame(struct command *c)
{
    static const UCHAR fifo_by_priority[] = {1,0,0,1,2,2,3,3};
    struct adapter *a = c->adapter;
    PNET_BUFFER_LIST nbl = c->frame;
    PNET_BUFFER nb = NET_BUFFER_LIST_FIRST_NB(nbl);
    PWDI_FRAME_METADATA m = nbl->MiniportReserved[0];
    WDI_FRAME_ID id = m->FrameID;
    BOOLEAN explicit_status = m->u.txMetaData.bTxCompleteRequired;
    ULONG length = NET_BUFFER_DATA_LENGTH(nb), actual, n, tag = 0;
    USHORT type = 0, arp = 0;
    UCHAR *storage = NULL, *in, *out, priority = m->u.txMetaData.ExTID;
    WDI_TX_FRAME_STATUS result = WDI_TxFrameStatus_TransferFailed;
    int outcome = -1;
    BOOLEAN confirm, transferred = FALSE;
    KIRQL irql;
    if (a->tx_aborting || c->cancelled || !a->peer || length < 32 || length > 2350 || NET_BUFFER_NEXT_NB(nb)) goto done;
    storage = ExAllocatePool2(POOL_FLAG_NON_PAGED, 2 * length + 16, 'tFcB');
    if (!storage) goto done;
    in = NdisGetDataBuffer(nb, length, storage, 1, 0);
    if (!in) goto done;
    out = storage + length;
    n = (ULONG)brcm_frame_to_bcdc(out, length + 16, in, length, priority <= 7 ? priority : 0);
    if (!n) goto done;
    type = (USHORT)(out[16] * 256 + out[17]);
    if (type == 0x0806 && n >= 26) {
        arp = (USHORT)(out[24] * 256 + out[25]);
        brcm_trace_arp("WdiTx", arp, n, STATUS_SUCCESS);
    }
    if ((a->secure && !a->pairwise && type != 0x888e) ||
        (m->u.txMetaData.ExemptionAction == WDI_EXEMPT_ALWAYS && a->secure && a->pairwise) ||
        ((explicit_status || type == 0x888e) && !a->tag_status)) goto done;
    /* Ordinary WDI sends only require a USB transfer completion. Leave them
     * on the firmware-managed USB path. Use the host TX-status protocol for
     * the EAPOL/key barrier and explicit per-frame send completions. */
    if (explicit_status || type == 0x888e) {
        ULONG serial = ++a->tx_serial;
        if (!a->signal_active && !NT_SUCCESS(brcm_wifi_tx_signals(a->wifi, a->signal_flags | 0x0e)))
            goto done;
        a->signal_active = TRUE;
        tag = 0x08000000 | ((ULONG)fifo_by_priority[out[1]] << 24) | (serial & 0x00ffffff);
        RtlMoveMemory(out + 12, out + 4, n - 4);
        out[3] = 2;
        out[4] = 5; out[5] = 4;
        RtlCopyMemory(out + 6, &tag, 4);
        out[10] = out[11] = 255;
        n += 8;
    } else if (a->signal_active) {
        if (!NT_SUCCESS(brcm_wifi_tx_signals(a->wifi, a->signal_flags))) goto done;
        a->signal_active = FALSE;
    }
    {
        NTSTATUS usb_status = brcm_usb_bulk(a->usb, FALSE, out, n, &actual);
        if (arp) brcm_trace_arp("UsbTxResult", arp, actual, usb_status);
        if (type == 0x888e) brcm_trace_signal(tag, 1, explicit_status, actual, (ULONG)usb_status);
        if (!NT_SUCCESS(usb_status) || actual != n) goto done;
    }
    transferred = TRUE;
    if (tag && (explicit_status || type == 0x888e)) {
        ULONGLONG until = KeQueryInterruptTime() + 15000000ULL;
        while (a->peer && !a->tx_aborting && !c->cancelled && outcome < 0 && KeQueryInterruptTime() < until) {
            NTSTATUS rx = brcm_poll(a, 50, tag, &outcome);
            if (!NT_SUCCESS(rx) && rx != STATUS_IO_TIMEOUT) break;
        }
        result = outcome == 0 || outcome == 5 ? WDI_TxFrameStatus_Ok :
                 outcome == 4 ? WDI_TxFrameStatus_NoAck : WDI_TxFrameStatus_Discard;
    } else result = WDI_TxFrameStatus_Ok;
done:
    if (a->signal_active && !a->removed && NT_SUCCESS(brcm_wifi_tx_signals(a->wifi, a->signal_flags)))
        a->signal_active = FALSE;
    if (type == 0x888e || !transferred) brcm_trace_frame(TRUE, type, tag, outcome);
    if (storage) ExFreePoolWithTag(storage, 'tFcB');
    a->data.TxTransferCompleteIndication(a->data_handle,
        transferred && (explicit_status || result == WDI_TxFrameStatus_Ok) ? WDI_TxFrameStatus_Ok : WDI_TxFrameStatus_TransferFailed, nbl);
    if (transferred && explicit_status)
        a->data.TxSendCompleteIndication(a->data_handle, result, 1, &id, NULL);
    KeAcquireSpinLock(&a->lock, &irql);
    confirm = --a->tx_active == 0 && a->tx_aborting;
    if (confirm) a->tx_aborting = FALSE;
    KeReleaseSpinLock(&a->lock, irql);
    if (confirm) a->data.TxAbortConfirm(a->data_handle);
}
NDIS_STATUS brcm_data_init(NDIS_HANDLE context, NDIS_HANDLE handle, PNDIS_WDI_DATA_API api, PTAL_TXRX_HANDLE tal,
                           PNDIS_MINIPORT_WDI_DATA_HANDLERS h, UINT32 *extra)
{
    struct adapter *a = context;
    NET_BUFFER_LIST_POOL_PARAMETERS pool = {0};
    if (api->Header.Size < NDIS_SIZEOF_WDI_DATA_API_REVISION_1)
        return NDIS_STATUS_INVALID_LENGTH;
    pool.Header.Type = NDIS_OBJECT_TYPE_DEFAULT;
    pool.Header.Revision = NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    pool.Header.Size = NDIS_SIZEOF_NET_BUFFER_LIST_POOL_PARAMETERS_REVISION_1;
    pool.ProtocolId = NDIS_PROTOCOL_ID_DEFAULT;
    pool.fAllocateNetBuffer = TRUE;
    pool.PoolTag = 'nFcB';
    a->rx_pool = NdisAllocateNetBufferListPool(a->handle, &pool);
    if (!a->rx_pool) return NDIS_STATUS_RESOURCES;
    KeInitializeEvent(&a->rx_drained, NotificationEvent, TRUE);
    RtlCopyMemory(&a->data, api, min(sizeof(a->data), api->Header.Size));
    a->data_handle = handle;
    *tal = context;
    *extra = 0;
    RtlZeroMemory(h, NDIS_SIZEOF_MINIPORT_WDI_DATA_HANDLERS_REVISION_1);
    h->Header.Type = NDIS_OBJECT_TYPE_MINIPORT_WDI_DATA_HANDLERS;
    h->Header.Revision = NDIS_OBJECT_TYPE_MINIPORT_WDI_DATA_HANDLERS_REVISION_1;
    h->Header.Size = NDIS_SIZEOF_MINIPORT_WDI_DATA_HANDLERS_REVISION_1;
    h->TalTxRxStartHandler = data_start;
    h->TalTxRxStopHandler = data_stop;
    h->TalTxRxAddPortHandler = port_add;
    h->TalTxRxDeletePortHandler = port_delete;
    h->TalTxRxSetPortOpModeHandler = port_mode;
    h->TalTxRxResetPortHandler = port_reset;
    h->TalTxRxPeerConfigHandler = peer_config;
    h->TalTxRxPeerDeleteConfirmHandler = peer_deleted;
    h->TxAbortHandler = tx_abort;
    h->TxTargetDescInitHandler = tx_init;
    h->TxTargetDescDeInitHandler = tx_deinit;
    h->TxDataSendHandler = h->TxTalSendHandler = tx_send;
    h->TxTalSendCompleteHandler = tx_complete;
    h->TxTalQueueInOrderHandler = queue_in_order;
    h->TxPeerBacklogHandler = backlog;
    h->RxStopHandler = rx_stop;
    h->RxFlushHandler = rx_flush;
    h->RxRestartHandler = rx_restart;
    h->RxGetMpdusHandler = rx_get;
    h->RxReturnFramesHandler = rx_return;
    h->RxResumeHandler = rx_resume;
    h->RxThrottleHandler = rx_throttle;
    h->RxPpduRssiHandler = rx_rssi;
    return NDIS_STATUS_SUCCESS;
}
void brcm_data_deinit(TAL_TXRX_HANDLE context)
{
    struct adapter *a = context;
    KIRQL irql;
    KeAcquireSpinLock(&a->lock, &irql);
    a->rx_enabled = 0;
    KeReleaseSpinLock(&a->lock, irql);
    KeWaitForSingleObject(&a->rx_drained, Executive, KernelMode, FALSE, NULL);
    NdisFreeNetBufferListPool(a->rx_pool);
    a->rx_pool = NULL;
    a->data_handle = NULL;
}
