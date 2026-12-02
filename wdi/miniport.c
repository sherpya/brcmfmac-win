/* SPDX-License-Identifier: ISC */
#include <ntifs.h>
#include "adapter.h"
#include <TraceLoggingProvider.h>

TRACELOGGING_DEFINE_PROVIDER(trace, "brcmfmac-win.WDI",
    (0x4c6069f2, 0x924e, 0x419a, 0x88, 0xee, 0xb5, 0xf0, 0xc3, 0xe7, 0x65, 0x69));

static NDIS_HANDLE driver_handle;
void brcm_trace_tx_recovery(const char *stage, ULONG requested_bytes, NTSTATUS status)
{
    TraceLoggingWrite(trace, "TxPipeRecovery", TraceLoggingString(stage, "Stage"),
        TraceLoggingUInt32(requested_bytes, "RequestedBytes"), TraceLoggingNTStatus(status, "Status"));
}

void brcm_trace_up_rejected(LONG firmware_status, NTSTATUS query_status, ULONG radio_mask)
{
    TraceLoggingWrite(trace, "StationUpRejected", TraceLoggingInt32(firmware_status, "FirmwareStatus"),
                      TraceLoggingNTStatus(query_status, "GetRadio"), TraceLoggingHexUInt32(radio_mask, "RadioDisableMask"));
}

void brcm_trace_signal(ULONG expected, ULONG direction, ULONG field, ULONG size, ULONG value)
{
    if (direction) {
        TraceLoggingWrite(trace, "EapolUsbWrite", TraceLoggingUInt32(expected, "Tag"),
            TraceLoggingUInt32(field, "ExplicitSendComplete"), TraceLoggingUInt32(size, "UsbBytes"),
            TraceLoggingNTStatus((NTSTATUS)value));
    } else {
        TraceLoggingWrite(trace, "FirmwareSignal", TraceLoggingUInt32(expected, "ExpectedTag"),
            TraceLoggingUInt32(field, "Tlv"), TraceLoggingUInt32(size, "Length"), TraceLoggingHexUInt32(value, "TxStatus"));
    }
}
void brcm_trace_assoc_frames(const struct brcm_assoc_frames *f, NTSTATUS status)
{
    TraceLoggingWrite(trace, "AssociationFrames", TraceLoggingUInt32(f->info_bytes, "InfoBytes"),
        TraceLoggingUInt32(f->declared_req, "DeclaredRequest"), TraceLoggingUInt32(f->declared_resp, "DeclaredResponse"),
        TraceLoggingUInt32(f->req_bytes, "RequestBytes"), TraceLoggingUInt32(f->resp_bytes, "ResponseBytes"),
        TraceLoggingUInt16(f->response_aid, "AssociationId"), TraceLoggingNTStatus(status));
}
void brcm_trace_candidate(const WDI_CONNECT_BSS_ENTRY_CONTAINER *b, ULONG allowed, ULONG denied,
                          BOOLEAN address_ok, BOOLEAN security_ok, NTSTATUS status)
{
    TraceLoggingWrite(trace, "ConnectCandidate", TraceLoggingUInt32(b->ChannelInfo.BandId, "Band"),
        TraceLoggingUInt32(b->ChannelInfo.ChannelNumber, "Channel"), TraceLoggingUInt32(allowed, "AllowedCount"),
        TraceLoggingUInt32(denied, "DeniedCount"), TraceLoggingBoolean(address_ok, "AddressAllowed"),
        TraceLoggingBoolean(security_ok, "RsnCompatible"), TraceLoggingUInt32(b->BeaconFrame.ElementCount, "BeaconBytes"),
        TraceLoggingUInt32(b->ProbeResponseFrame.ElementCount, "ProbeBytes"), TraceLoggingUInt32(b->PMKID.ElementCount, "PmkidBytes"),
        TraceLoggingUInt32(b->AssociationRequestVendorIE.ElementCount, "VendorIeBytes"), TraceLoggingNTStatus(status));
}
void brcm_trace_connect(const WDI_TASK_CONNECT_PARAMETERS *args)
{
    const WDI_CONNECT_PARAMETERS_CONTAINER *p = &args->ConnectParameters;
    TraceLoggingWrite(trace, "ConnectRequest", TraceLoggingUInt32(args->PreferredBSSEntryList.ElementCount, "Candidates"),
        TraceLoggingUInt32(p->SSIDList.ElementCount, "Ssids"), TraceLoggingUInt32(p->AuthenticationAlgorithms.ElementCount, "AuthCount"),
        TraceLoggingUInt32(p->UnicastCipherAlgorithms.ElementCount, "UnicastCount"),
        TraceLoggingUInt32(p->MulticastCipherAlgorithms.ElementCount, "GroupCount"),
        TraceLoggingBoolean(p->ConnectionSettings.MFPEnabled, "Mfp"),
        TraceLoggingBoolean(p->ConnectionSettings.HostFIPSModeEnabled, "HostFips"));
}
void brcm_trace_frame(BOOLEAN transmit, USHORT type, ULONG id, LONG outcome)
{
    TraceLoggingWrite(trace, "Frame", TraceLoggingBoolean(transmit, "Transmit"),
                      TraceLoggingHexUInt16(type, "EtherType"), TraceLoggingUInt32(id, "Tag"),
                      TraceLoggingInt32(outcome, "Result"));
}
void brcm_trace_arp(const char *stage, USHORT operation, ULONG bytes, NTSTATUS status)
{
    TraceLoggingWrite(trace, "ArpPath", TraceLoggingString(stage, "Stage"), TraceLoggingUInt16(operation, "Operation"),
                      TraceLoggingUInt32(bytes, "Bytes"), TraceLoggingNTStatus(status));
}
DRIVER_INITIALIZE DriverEntry;
static MINIPORT_UNLOAD unload;
static MINIPORT_WDI_ALLOCATE_ADAPTER allocate_adapter;
static MINIPORT_WDI_FREE_ADAPTER free_adapter;
static MINIPORT_WDI_OPEN_ADAPTER open_adapter;
static MINIPORT_WDI_CLOSE_ADAPTER close_adapter;
static MINIPORT_DEVICE_PNP_EVENT_NOTIFY pnp_event;
static MINIPORT_SHUTDOWN shutdown_adapter;
static MINIPORT_WDI_START_ADAPTER_OPERATION start_operation;
static MINIPORT_WDI_STOP_ADAPTER_OPERATION stop_operation;

void brcm_trace_command(NDIS_OID oid, ULONG transaction, NDIS_STATUS status)
{
    TraceLoggingWrite(trace, "Command", TraceLoggingHexUInt32(oid, "Oid"),
                      TraceLoggingUInt32(transaction, "Transaction"), TraceLoggingHexUInt32(status, "Status"));
}

void brcm_trace_scan(struct command *c, const char *stage, NTSTATUS status)
{
    struct adapter *a = c->adapter;
    KIRQL irql;
    NDIS_OID active_oid;
    NTSTATUS reader_status;
    ULONG buffered;
    LONG tx_active;
    BOOLEAN sending, indicating;
    KeAcquireSpinLock(&a->lock, &irql);
    active_oid = a->current ? a->current->oid : 0;
    sending = a->current && a->current->frame != NULL;
    indicating = a->rx_indicating;
    tx_active = a->tx_active;
    buffered = a->input_count;
    reader_status = a->input_status;
    KeReleaseSpinLock(&a->lock, irql);
    TraceLoggingWrite(trace, "ScanStage", TraceLoggingUInt32(c->header.TransactionId, "Transaction"),
        TraceLoggingString(stage, "Stage"), TraceLoggingNTStatus(status, "Status"),
        TraceLoggingHexUInt32(active_oid, "WorkerOid"), TraceLoggingBoolean(sending, "WorkerSending"),
        TraceLoggingBoolean(indicating, "RxIndicating"), TraceLoggingInt32(tx_active, "TxOutstanding"),
        TraceLoggingUInt32(buffered, "RxBuffered"), TraceLoggingNTStatus(reader_status, "ReaderStatus"));
}

void brcm_trace_radio(ULONG transaction, BOOLEAN previous, BOOLEAN requested, NDIS_STATUS status)
{
    TraceLoggingWrite(trace, "RadioState", TraceLoggingUInt32(transaction, "Transaction"),
                      TraceLoggingBoolean(previous, "WasOn"), TraceLoggingBoolean(requested, "RequestedOn"),
                      TraceLoggingHexUInt32(status, "FirmwareStatus"));
}

void brcm_trace_stats_query(ULONG transaction, NDIS_OID active_oid, BOOLEAN active_tx, NDIS_STATUS status)
{
    TraceLoggingWrite(trace, "StatisticsQuery", TraceLoggingUInt32(transaction, "Transaction"),
                      TraceLoggingHexUInt32(active_oid, "WorkerOid"), TraceLoggingBoolean(active_tx, "WorkerSending"),
                      TraceLoggingHexUInt32(status, "Status"));
}

static IO_WORKITEM_ROUTINE_EX open_worker;
static void open_worker(void *io_object, void *context, PIO_WORKITEM work)
{
    struct adapter *a = context;
    struct brcm_usb_boot_info boot;
    HANDLE directory = NULL;
    NTSTATUS status;
    UNREFERENCED_PARAMETER(io_object);

    status = IoGetDriverDirectory(a->driver, DriverDirectoryImage, 0, &directory);
    if (NT_SUCCESS(status)) {
        status = brcm_usb_open(a->lower, directory, &a->usb);
        ZwClose(directory);
    }
    TraceLoggingWrite(trace, "UsbOpen", TraceLoggingNTStatus(status));
    if (NT_SUCCESS(status)) {
        brcm_usb_boot_info(a->usb, &boot);
        TraceLoggingWrite(trace, "FirmwareReady", TraceLoggingHexUInt32(boot.chip, "PostbootId"),
                          TraceLoggingUInt32(boot.firmware_bytes, "AcknowledgedBytes"),
                          TraceLoggingUInt32(boot.writes, "BulkWrites"));
        status = brcm_wifi_open(a->usb, &a->wifi, a->mac);
        TraceLoggingWrite(trace, "StationOpen", TraceLoggingNTStatus(status));
    }
    if (NT_SUCCESS(status)) {
        struct brcm_tx_signal_probe tx;
        status = brcm_wifi_probe_tx_signals(a->wifi, &tx);
        TraceLoggingWrite(trace, "TxStatusCapability", TraceLoggingNTStatus(tx.get_status, "Get"),
                          TraceLoggingInt32(tx.get_bcme, "GetFirmwareStatus"),
                          TraceLoggingHexUInt32(tx.original, "OriginalFlags"),
                          TraceLoggingNTStatus(tx.enable_status, "Enable"),
                          TraceLoggingInt32(tx.enable_bcme, "EnableFirmwareStatus"),
                          TraceLoggingNTStatus(tx.readback_status, "Readback"),
                          TraceLoggingHexUInt32(tx.enabled, "EnabledFlags"),
                          TraceLoggingNTStatus(tx.mode_status, "WlfcModeStatus"), TraceLoggingHexUInt32(tx.mode, "WlfcMode"),
                          TraceLoggingNTStatus(tx.restore_status, "Restore"));
        a->signal_flags = tx.original;
        a->tag_status = NT_SUCCESS(tx.readback_status) && (tx.enabled & 0x0e) == 0x0e;
    }
    if (NT_SUCCESS(status)) {
        OBJECT_ATTRIBUTES oa;
        InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
        a->radio = TRUE;
        status = brcm_input_start(a, &oa);
        if (NT_SUCCESS(status))
            status = PsCreateSystemThread(&a->worker, SYNCHRONIZE, &oa, NULL, NULL, brcm_wdi_worker, a);
    }
    if (!NT_SUCCESS(status)) {
        if (a->reader) {
            brcm_wdi_stop(a);
            brcm_usb_stop(a->usb);
            brcm_input_close(a);
        }
        if (a->wifi)
            brcm_wifi_close(a->wifi);
        if (a->usb)
            brcm_usb_close(a->usb, a->removed || status == STATUS_DEVICE_NOT_CONNECTED);
        a->usb = NULL;
        a->wifi = NULL;
    }
    IoFreeWorkItem(work);
    a->open_complete(a->handle, (NDIS_STATUS)status);
}

static NDIS_STATUS allocate_adapter(NDIS_HANDLE handle, NDIS_HANDLE driver, PNDIS_MINIPORT_INIT_PARAMETERS init,
                                    PNDIS_WDI_INIT_PARAMETERS wdi, PNDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES attr)
{
    struct adapter *a = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*a), 'aFcB');
    UNREFERENCED_PARAMETER(init);
    if (!a)
        return NDIS_STATUS_RESOURCES;
    a->driver = driver;
    a->handle = handle;
    a->open_complete = wdi->OpenAdapterCompleteHandler;
    a->close_complete = wdi->CloseAdapterCompleteHandler;
    NdisMGetDeviceProperty(handle, NULL, &a->fdo, &a->lower, NULL, NULL);
    if (!a->fdo || !a->lower) {
        ExFreePoolWithTag(a, 'aFcB');
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }
    a->close_work = IoAllocateWorkItem(a->fdo);
    if (!a->close_work) {
        ExFreePoolWithTag(a, 'aFcB');
        return NDIS_STATUS_RESOURCES;
    }
    a->tlv.PeerVersion = min(wdi->WdiVersion, BRCM_WDI_VERSION);
    TraceLoggingWrite(trace, "WdiVersion", TraceLoggingHexUInt32(wdi->WdiVersion, "Host"),
                      TraceLoggingHexUInt32(a->tlv.PeerVersion, "Negotiated"));
    KeInitializeSpinLock(&a->lock);
    KeInitializeEvent(&a->wake, SynchronizationEvent, FALSE);
    KeInitializeEvent(&a->input_ready, NotificationEvent, FALSE);
    KeInitializeEvent(&a->input_space, NotificationEvent, TRUE);
    InitializeListHead(&a->commands);
    attr->Header.Type = NDIS_OBJECT_TYPE_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES;
    attr->Header.Revision = NDIS_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_2;
    attr->Header.Size = NDIS_SIZEOF_MINIPORT_ADAPTER_REGISTRATION_ATTRIBUTES_REVISION_2;
    attr->MiniportAdapterContext = a;
    attr->AttributeFlags = NDIS_MINIPORT_ATTRIBUTES_NDIS_WDM | NDIS_MINIPORT_ATTRIBUTES_SURPRISE_REMOVE_OK;
    attr->InterfaceType = NdisInterfacePNPBus;
    return NDIS_STATUS_SUCCESS;
}

static NDIS_STATUS open_adapter(NDIS_HANDLE context, PNDIS_MINIPORT_INIT_PARAMETERS init)
{
    struct adapter *a = context;
    PIO_WORKITEM work = IoAllocateWorkItem(a->fdo);
    UNREFERENCED_PARAMETER(init);
    if (!work)
        return NDIS_STATUS_RESOURCES;
    a->stopping = FALSE;
    IoQueueWorkItemEx(work, open_worker, DelayedWorkQueue, a);
    return NDIS_STATUS_SUCCESS;
}

static IO_WORKITEM_ROUTINE close_worker;
static void close_worker(PDEVICE_OBJECT device, void *context)
{
    struct adapter *a = context;
    UNREFERENCED_PARAMETER(device);
    if (a->usb)
        brcm_usb_stop(a->usb);
    if (a->worker) {
        ZwWaitForSingleObject(a->worker, FALSE, NULL);
        ZwClose(a->worker);
        a->worker = NULL;
    }
    brcm_input_close(a);
    if (a->wifi)
        brcm_wifi_close(a->wifi);
    if (a->usb)
        brcm_usb_close(a->usb, (BOOLEAN)(a->removed != 0));
    a->usb = NULL;
    a->wifi = NULL;
    a->close_complete(a->handle, NDIS_STATUS_SUCCESS);
}

static NDIS_STATUS close_adapter(NDIS_HANDLE context)
{
    struct adapter *a = context;
    brcm_wdi_stop(a);
    IoQueueWorkItem(a->close_work, close_worker, DelayedWorkQueue, a);
    return NDIS_STATUS_SUCCESS;
}

static void free_adapter(NDIS_HANDLE context)
{
    struct adapter *a = context;
    IoFreeWorkItem(a->close_work);
    ExFreePoolWithTag(a, 'aFcB');
}

static void pnp_event(NDIS_HANDLE context, PNET_DEVICE_PNP_EVENT event)
{
    if (event->DevicePnPEvent == NdisDevicePnPEventSurpriseRemoved) {
        InterlockedExchange(&((struct adapter *)context)->removed, 1);
        brcm_wdi_stop(context);
    }
}

static void shutdown_adapter(NDIS_HANDLE context, NDIS_SHUTDOWN_ACTION action)
{
    UNREFERENCED_PARAMETER(action);
    InterlockedExchange(&((struct adapter *)context)->removed, 1);
}

static NDIS_STATUS start_operation(NDIS_HANDLE context)
{
    UNREFERENCED_PARAMETER(context);
    return NDIS_STATUS_SUCCESS;
}

static void stop_operation(NDIS_HANDLE context)
{
    UNREFERENCED_PARAMETER(context);
}

static void unload(PDRIVER_OBJECT driver)
{
    UNREFERENCED_PARAMETER(driver);
    NdisMDeregisterWdiMiniportDriver(driver_handle);
    TraceLoggingUnregister(trace);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    NDIS_MINIPORT_DRIVER_CHARACTERISTICS ndis = {0};
    NDIS_MINIPORT_DRIVER_WDI_CHARACTERISTICS wdi = {0};
    NDIS_STATUS status;
    TraceLoggingRegister(trace);
    ndis.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_DRIVER_CHARACTERISTICS;
    ndis.Header.Revision = NDIS_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
    ndis.Header.Size = NDIS_SIZEOF_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_2;
    ndis.MajorNdisVersion = 6;
    ndis.MinorNdisVersion = 50;
    ndis.MinorDriverVersion = 2;
    ndis.UnloadHandler = unload;
    ndis.DevicePnPEventNotifyHandler = pnp_event;
    ndis.ShutdownHandlerEx = shutdown_adapter;
    ndis.OidRequestHandler = brcm_wdi_request;
    ndis.CancelOidRequestHandler = brcm_wdi_cancel;
    wdi.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_WDI_CHARACTERISTICS;
    wdi.Header.Revision = NDIS_MINIPORT_DRIVER_WDI_CHARACTERISTICS_REVISION_1;
    wdi.Header.Size = NDIS_SIZEOF_MINIPORT_WDI_CHARACTERISTICS_REVISION_1;
    wdi.WdiVersion = BRCM_WDI_VERSION;
    wdi.AllocateAdapterHandler = allocate_adapter;
    wdi.FreeAdapterHandler = free_adapter;
    wdi.OpenAdapterHandler = open_adapter;
    wdi.CloseAdapterHandler = close_adapter;
    wdi.StartOperationHandler = start_operation;
    wdi.StopOperationHandler = stop_operation;
    wdi.TalTxRxInitializeHandler = brcm_data_init;
    wdi.TalTxRxDeinitializeHandler = brcm_data_deinit;
    status = NdisMRegisterWdiMiniportDriver(driver, registry, driver, &ndis, &wdi, &driver_handle);
    TraceLoggingWrite(trace, "DriverRegistration", TraceLoggingHexUInt32(status, "NdisStatus"));
    if (status != NDIS_STATUS_SUCCESS)
        TraceLoggingUnregister(trace);
    return status;
}
