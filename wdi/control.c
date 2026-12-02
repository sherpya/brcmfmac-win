/* SPDX-License-Identifier: ISC */
#include "adapter.h"
#include "scan.h"

/* All firmware commands run at PASSIVE_LEVEL in issue order. Task requests
 * relinquish their OID buffer before sending their final WDI indication. */
void brcm_indicate(struct command *c, ULONG id, NDIS_STATUS result, BOOLEAN unsolicited,
                     UCHAR *buffer, ULONG size)
{
    WDI_MESSAGE_HEADER local = c->header;
    NDIS_STATUS_INDICATION ind = {0};
    local.Status = result;
    if (unsolicited)
        local.TransactionId = WDI_TRANSACTION_ID_UNSOLICIT;
    if (buffer)
        RtlCopyMemory(buffer, &local, sizeof(local));
    ind.Header.Type = NDIS_OBJECT_TYPE_STATUS_INDICATION;
    ind.Header.Revision = NDIS_STATUS_INDICATION_REVISION_1;
    ind.Header.Size = NDIS_SIZEOF_STATUS_INDICATION_REVISION_1;
    ind.SourceHandle = c->adapter->handle;
    ind.StatusCode = WDI_DEFINE_INDICATION(id);
    ind.StatusBuffer = buffer ? (void *)buffer : (void *)&local;
    ind.StatusBufferSize = buffer ? size : sizeof(local);
    NdisMIndicateStatusEx(c->adapter->handle, &ind);
}

static void complete(struct command *c, NDIS_STATUS status, const UCHAR *body, ULONG size)
{
    PNDIS_OID_REQUEST request = c->request;
    WDI_MESSAGE_HEADER *h = request->DATA.METHOD_INFORMATION.InformationBuffer;
    if (size > request->DATA.METHOD_INFORMATION.OutputBufferLength - sizeof(*h)) {
        request->DATA.METHOD_INFORMATION.BytesNeeded = sizeof(*h) + size;
        status = NDIS_STATUS_BUFFER_TOO_SHORT;
    } else {
        if (size)
            RtlCopyMemory(h + 1, body, size);
        request->DATA.METHOD_INFORMATION.BytesWritten = sizeof(*h) + size;
    }
    request->DATA.METHOD_INFORMATION.BytesRead = sizeof(*h) + c->size;
    h->Status = status;
    c->request = NULL;
    NdisMOidRequestComplete(c->adapter->handle, request, status);
}

static NTSTATUS report_bss(void *arg, const UCHAR bssid[6], ULONG khz, LONG rssi, const UCHAR *beacon, ULONG length)
{
    struct command *c = arg;
    WDI_INDICATION_BSS_ENTRY_LIST_PARAMETERS list = {0};
    WDI_BSS_ENTRY_CONTAINER bss = {0};
    UCHAR *bytes = NULL;
    ULONG size;
    NDIS_STATUS status;
    RtlCopyMemory(bss.BSSID.Address, bssid, 6);
    bss.ChannelInfo.BandId = WDI_BAND_ID_2400;
    bss.ChannelInfo.ChannelNumber = khz == 2484000 ? 14 : (khz - 2407000) / 5000;
    bss.SignalInfo.RSSI = rssi;
    bss.SignalInfo.LinkQuality = rssi >= -50 ? 100 : rssi <= -100 ? 0 : (rssi + 100) * 2;
    bss.Optional.BeaconFrame_IsPresent = TRUE;
    bss.BeaconFrame.ElementCount = length;
    bss.BeaconFrame.pElements = (UCHAR *)beacon;
    list.Optional.DeviceDescriptor_IsPresent = TRUE;
    list.DeviceDescriptor.ElementCount = 1;
    list.DeviceDescriptor.pElements = &bss;
    status = GenerateWdiIndicationBssEntryListFromIhv(&list, sizeof(WDI_MESSAGE_HEADER), &c->adapter->tlv,
                                                     &size, &bytes);
    if (status == NDIS_STATUS_SUCCESS) {
        brcm_indicate(c, WDI_INDICATION_BSS_ENTRY_LIST, status, TRUE, bytes, size);
        FreeGenerated(bytes);
    }
    return (NTSTATUS)status;
}

static NDIS_STATUS scan(struct command *c)
{
    WDI_SCAN_PARAMETERS args = {0};
    struct adapter *a = c->adapter;
    NDIS_STATUS rc = ParseWdiTaskScanToIhv(c->size, c->input, &a->tlv, &args);
    if (rc == NDIS_STATUS_SUCCESS) {
        const WDI_SSID *ssid = args.SSIDList.ElementCount ? args.SSIDList.pElements : NULL;
        if (!a->radio)
            rc = NDIS_STATUS_DOT11_POWER_STATE_INVALID;
        else if (args.SSIDList.ElementCount > 1 || (ssid && ssid->ElementCount > 32))
            rc = NDIS_STATUS_INVALID_DATA;
        else
            rc = (NDIS_STATUS)brcm_scan_run(c,
                args.ScanModeParameters.AllowedScanType != WDI_SCAN_TYPE_ACTIVE_ONLY,
                ssid ? ssid->pElements : NULL, ssid ? (UCHAR)ssid->ElementCount : 0,
                report_bss);
    }
    CleanupParsedWdiTaskScanToIhv(&args);
    return rc;
}

static ULONG task_completion(NDIS_OID oid)
{
    switch (oid) {
    case OID_WDI_TASK_CREATE_PORT: return WDI_INDICATION_CREATE_PORT_COMPLETE;
    case OID_WDI_TASK_DELETE_PORT: return WDI_INDICATION_DELETE_PORT_COMPLETE;
    case OID_WDI_TASK_SCAN: return WDI_INDICATION_SCAN_COMPLETE;
    case OID_WDI_TASK_CONNECT: return WDI_INDICATION_CONNECT_COMPLETE;
    case OID_WDI_TASK_DISCONNECT: return WDI_INDICATION_DISCONNECT_COMPLETE;
    case OID_WDI_TASK_SET_RADIO_STATE: return WDI_INDICATION_SET_RADIO_STATE_COMPLETE;
    case OID_WDI_TASK_DOT11_RESET: return WDI_INDICATION_DOT11_RESET_COMPLETE;
    case OID_WDI_TASK_CHANGE_OPERATION_MODE: return WDI_INDICATION_CHANGE_OPERATION_MODE_COMPLETE;
    default: return 0;
    }
}

static NDIS_STATUS set_radio(struct command *c)
{
    struct adapter *a = c->adapter;
    WDI_SET_RADIO_STATE_PARAMETERS p = {0};
    WDI_INDICATION_RADIO_STATUS_PARAMETERS update = {0};
    struct command radio_event = {0};
    BOOLEAN previous = a->radio;
    ULONG size;
    UCHAR *out = NULL;
    NDIS_STATUS rc = ParseWdiTaskSetRadioStateToIhv(c->size, c->input, &a->tlv, &p);
    if (rc == NDIS_STATUS_SUCCESS) {
        update.RadioState.HardwareState = TRUE; /* This dongle has no hardware radio switch. */
        update.RadioState.SoftwareState = !!p.SoftwareRadioState;
        rc = GenerateWdiIndicationRadioStatusFromIhv(&update, sizeof(WDI_MESSAGE_HEADER), &a->tlv, &size, &out);
    }
    CleanupParsedWdiTaskSetRadioStateToIhv(&p);
    if (rc != NDIS_STATUS_SUCCESS)
        return rc;
    rc = (NDIS_STATUS)brcm_wifi_radio(a->wifi, !update.RadioState.SoftwareState);
    if (rc == NDIS_STATUS_SUCCESS) {
        a->radio = update.RadioState.SoftwareState;
        /* The Microsoft WDI sample indicates RF changes on the adapter object. */
        radio_event.adapter = a;
        radio_event.header.PortId = WDI_PORT_ID_ADAPTER;
        brcm_indicate(&radio_event, WDI_INDICATION_RADIO_STATUS, rc, TRUE, out, size);
    }
    brcm_trace_radio(c->header.TransactionId, previous, update.RadioState.SoftwareState, rc);
    FreeGenerated(out);
    return rc;
}

static NDIS_STATUS execute(struct command *c, UCHAR **output, ULONG *size)
{
    struct adapter *a = c->adapter;
    NDIS_STATUS rc;
    switch (c->oid) {
    case OID_WDI_GET_ADAPTER_CAPABILITIES:
        return brcm_capabilities(a, size, output);
    case OID_WDI_SET_ADAPTER_CONFIGURATION: {
        WDI_SET_FIRMWARE_CONFIGURATION_PARAMETERS p = {0};
        rc = ParseWdiSetAdapterConfigurationToIhv(c->size, c->input, &a->tlv, &p);
        if (rc == NDIS_STATUS_SUCCESS && p.Optional.MacAddress_IsPresent &&
            RtlCompareMemory(p.MacAddress.Address, a->mac, 6) != 6)
            rc = NDIS_STATUS_NOT_SUPPORTED;
        CleanupParsedWdiSetAdapterConfigurationToIhv(&p);
        return rc;
    }
    case OID_WDI_TASK_CREATE_PORT: {
        WDI_TASK_CREATE_PORT_PARAMETERS p = {0};
        WDI_INDICATION_CREATE_PORT_COMPLETE_PARAMETERS done = {0};
        rc = ParseWdiTaskCreatePortToIhv(c->size, c->input, &a->tlv, &p);
        if (rc == NDIS_STATUS_SUCCESS) {
            if (a->port_created || p.CreatePortParameters.NdisPortNumber != 0 ||
                !(p.CreatePortParameters.OpModeMask & WDI_OPERATION_MODE_STA))
                rc = NDIS_STATUS_NOT_SUPPORTED;
            else {
                RtlCopyMemory(done.PortAttributes.MacAddress.Address, a->mac, 6);
                done.PortAttributes.PortNumber = 0;
                rc = GenerateWdiIndicationCreatePortCompleteFromIhv(&done, sizeof(WDI_MESSAGE_HEADER),
                                                                    &a->tlv, size, output);
                a->port_created = (rc == NDIS_STATUS_SUCCESS);
            }
        }
        CleanupParsedWdiTaskCreatePortToIhv(&p);
        return rc;
    }
    case OID_WDI_TASK_DELETE_PORT:
        a->port_created = FALSE;
        return NDIS_STATUS_SUCCESS;
    case OID_WDI_TASK_CHANGE_OPERATION_MODE: {
        WDI_TASK_CHANGE_OPERATION_MODE_PARAMETERS p = {0};
        rc = ParseWdiTaskChangeOperationModeToIhv(c->size, c->input, &a->tlv, &p);
        if (rc == NDIS_STATUS_SUCCESS && p.OperationMode != WDI_OPERATION_MODE_STA)
            rc = NDIS_STATUS_NOT_SUPPORTED;
        CleanupParsedWdiTaskChangeOperationModeToIhv(&p);
        return rc;
    }
    case OID_WDI_TASK_SCAN:
        return scan(c);
    case OID_WDI_TASK_DOT11_RESET:
        brcm_station_down(a, WDI_ASSOC_STATUS_DISASSOCIATE_BY_DEVICE_RESET);
        return (NDIS_STATUS)brcm_wifi_reset(a->wifi);
    case OID_WDI_TASK_CONNECT:
    case OID_WDI_TASK_DISCONNECT:
    case OID_WDI_SET_ADD_CIPHER_KEYS:
    case OID_WDI_SET_DELETE_CIPHER_KEYS:
    case OID_WDI_SET_PRIVACY_EXEMPTION_LIST:
        return brcm_station_request(c);
    case OID_WDI_TASK_SET_RADIO_STATE:
        return set_radio(c);
    case OID_WDI_SET_RECEIVE_PACKET_FILTER: {
        WDI_SET_RECEIVE_PACKET_FILTER_PARAMETERS p = {0};
        rc = ParseWdiSetReceivePacketFilterToIhv(c->size, c->input, &a->tlv, &p);
        if (rc == NDIS_STATUS_SUCCESS) {
            rc = brcm_wifi_filter(a->wifi, p.PacketFilterType, a->multicast, a->multicast_count);
            if (rc == NDIS_STATUS_SUCCESS)
                a->filter = p.PacketFilterType;
        }
        CleanupParsedWdiSetReceivePacketFilterToIhv(&p);
        return rc;
    }
    case OID_WDI_SET_MULTICAST_LIST: {
        WDI_SET_MULTICAST_LIST_PARAMETERS p = {0};
        rc = ParseWdiSetMulticastListToIhv(c->size, c->input, &a->tlv, &p);
        if (rc == NDIS_STATUS_SUCCESS) {
            ULONG n = p.MulticastList.ElementCount;
            rc = brcm_wifi_filter(a->wifi, a->filter, (const UCHAR *)p.MulticastList.pElements, n);
            if (rc == NDIS_STATUS_SUCCESS) {
                a->multicast_count = n;
                if (n)
                    RtlCopyMemory(a->multicast, p.MulticastList.pElements, n * 6);
            }
        }
        CleanupParsedWdiSetMulticastListToIhv(&p);
        return rc;
    }
    default:
        return NDIS_STATUS_NOT_SUPPORTED;
    }
}

void brcm_wdi_worker(PVOID context)
{
    struct adapter *a = context;
    for (;;) {
        ULONG size = 0, indication;
        UCHAR *out = NULL;
        KIRQL irql;
        struct command *c;
        NDIS_STATUS rc;
        brcm_deliver_early_eapol(a);
        KeAcquireSpinLock(&a->lock, &irql);
        if (IsListEmpty(&a->commands)) {
            BOOLEAN stop = a->stopping;
            BOOLEAN input = a->input_count != 0 || (a->peer && !NT_SUCCESS(a->input_status));
            KeReleaseSpinLock(&a->lock, irql);
            if (stop)
                break;
            if (input) {
                int unused;
                NTSTATUS rx = brcm_poll(a, 0, 0, &unused);
                if (!NT_SUCCESS(rx) && rx != STATUS_IO_TIMEOUT)
                    brcm_station_down(a, WDI_ASSOC_STATUS_DISASSOCIATE_UNABLE_TO_MAINTAIN);
            } else
                KeWaitForSingleObject(&a->wake, Executive, KernelMode, FALSE, NULL);
            continue;
        }
        c = CONTAINING_RECORD(RemoveHeadList(&a->commands), struct command, entry);
        a->current = c;
        KeReleaseSpinLock(&a->lock, irql);
        if (c->frame) {
            int unused;
            brcm_send_frame(c);
            (void)brcm_poll(a, 0, 0, &unused);
            goto release;
        }
        indication = task_completion(c->oid);
        if (c->oid == OID_WDI_TASK_SCAN)
            brcm_trace_scan(c, "Dequeued", STATUS_PENDING);
        if (indication)
            complete(c, NDIS_STATUS_SUCCESS, NULL, 0);
        if (c->oid == OID_WDI_TASK_SCAN)
            brcm_trace_scan(c, "Acknowledged", STATUS_SUCCESS);
        rc = c->cancelled ? NDIS_STATUS_REQUEST_ABORTED : execute(c, &out, &size);
        brcm_trace_command(c->oid, c->header.TransactionId, rc);
        if (indication)
            brcm_indicate(c, indication, rc, FALSE, out, size);
        else
            complete(c, rc, out, size);
        if (c->oid == OID_WDI_TASK_SCAN)
            brcm_trace_scan(c, "CompletionIndicated", rc);
        if (out)
            FreeGenerated(out);
release:
        KeAcquireSpinLock(&a->lock, &irql);
        a->current = NULL;
        KeReleaseSpinLock(&a->lock, irql);
        RtlSecureZeroMemory(c->input, c->size);
        ExFreePoolWithTag(c, 'cFcB');
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static void cancel_matching(struct adapter *a, void *id, const WDI_CANCEL_PARAMETERS_STRUCT *task, BOOLEAN stop)
{
    KIRQL irql;
    LIST_ENTRY *p;
    struct command *c;
    KeAcquireSpinLock(&a->lock, &irql);
    if (stop)
        a->stopping = TRUE;
    p = a->commands.Flink;
    c = a->current;
    for (;;) {
        if (c && (stop || (task ? c->oid == task->OriginalTaskOID && c->header.PortId == task->OriginalPortId &&
                                      c->header.TransactionId == task->OriginalTransactionId : c->request_id == id)))
            InterlockedExchange(&c->cancelled, 1);
        if (p == &a->commands)
            break;
        c = CONTAINING_RECORD(p, struct command, entry);
        p = p->Flink;
    }
    KeReleaseSpinLock(&a->lock, irql);
    KeSetEvent(&a->wake, IO_NO_INCREMENT, FALSE);
}

void brcm_wdi_stop(struct adapter *a)
{
    cancel_matching(a, NULL, NULL, TRUE);
    KeSetEvent(&a->input_ready, IO_NO_INCREMENT, FALSE);
    KeSetEvent(&a->input_space, IO_NO_INCREMENT, FALSE);
}

void brcm_wdi_cancel(NDIS_HANDLE context, PVOID request_id)
{
    cancel_matching(context, request_id, NULL, FALSE);
}

NDIS_STATUS brcm_wdi_request(NDIS_HANDLE context, PNDIS_OID_REQUEST r)
{
    struct adapter *a = context;
    WDI_MESSAGE_HEADER *h;
    struct command *c;
    KIRQL irql;
    ULONG in;
    if (r->RequestType != NdisRequestMethod)
        return NDIS_STATUS_NOT_SUPPORTED;
    in = r->DATA.METHOD_INFORMATION.InputBufferLength;
    h = r->DATA.METHOD_INFORMATION.InformationBuffer;
    if (!h || in < sizeof(*h) || in > 65535 || r->DATA.METHOD_INFORMATION.OutputBufferLength < sizeof(*h))
        return NDIS_STATUS_INVALID_LENGTH;
    if (r->DATA.METHOD_INFORMATION.Oid == OID_WDI_GET_STATISTICS) {
        /* There are no per-peer MAC / PHY counters to report yet. This
         * header-only answer must not wait behind an escan or bulk OUT. */
        NDIS_OID active_oid;
        BOOLEAN active_tx;
        NDIS_STATUS rc;
        KeAcquireSpinLock(&a->lock, &irql);
        active_oid = a->current ? a->current->oid : 0;
        active_tx = a->current && a->current->frame != NULL;
        rc = a->stopping ? NDIS_STATUS_ADAPTER_REMOVED : NDIS_STATUS_NOT_SUPPORTED;
        KeReleaseSpinLock(&a->lock, irql);
        r->DATA.METHOD_INFORMATION.BytesRead = in;
        r->DATA.METHOD_INFORMATION.BytesWritten = sizeof(*h);
        h->Status = rc;
        brcm_trace_stats_query(h->TransactionId, active_oid, active_tx, rc);
        return rc;
    }
    if (r->DATA.METHOD_INFORMATION.Oid == OID_WDI_ABORT_TASK) {
        WDI_TASK_ABORT_PARAMETERS abort = {0};
        NDIS_STATUS rc = ParseWdiAbortTaskToIhv(in - sizeof(*h), (UCHAR *)(h + 1), &a->tlv, &abort);
        if (rc == NDIS_STATUS_SUCCESS)
            cancel_matching(a, NULL, &abort.CancelParameters, FALSE);
        CleanupParsedWdiAbortTaskToIhv(&abort);
        r->DATA.METHOD_INFORMATION.BytesRead = in;
        r->DATA.METHOD_INFORMATION.BytesWritten = sizeof(*h);
        h->Status = rc;
        return rc;
    }
    c = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*c) + in - sizeof(*h), 'cFcB');
    if (!c)
        return NDIS_STATUS_RESOURCES;
    c->adapter = a;
    c->request = r;
    c->request_id = r->RequestId;
    c->oid = r->DATA.METHOD_INFORMATION.Oid;
    c->header = *h;
    c->size = in - sizeof(*h);
    RtlCopyMemory(c->input, h + 1, c->size);
    if (c->oid == OID_WDI_TASK_SCAN)
        brcm_trace_scan(c, "Received", STATUS_PENDING);
    KeAcquireSpinLock(&a->lock, &irql);
    if (a->stopping) {
        KeReleaseSpinLock(&a->lock, irql);
        RtlSecureZeroMemory(c->input, c->size);
        ExFreePoolWithTag(c, 'cFcB');
        return NDIS_STATUS_ADAPTER_REMOVED;
    }
    InsertTailList(&a->commands, &c->entry);
    KeReleaseSpinLock(&a->lock, irql);
    KeSetEvent(&a->wake, IO_NO_INCREMENT, FALSE);
    return NDIS_STATUS_PENDING;
}
