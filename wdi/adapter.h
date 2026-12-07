/* SPDX-License-Identifier: ISC */
#ifndef BRCM_WDI_ADAPTER_H
#define BRCM_WDI_ADAPTER_H
#include <ndis.h>
#include <dot11wdi.h>
#include <wditypes.hpp>
#include <wlan/1.0/TlvGeneratorParser.hpp>
#include "../src/usb.h"
#include "../src/wifi.h"

struct command;
struct input_slot;
#define BRCM_WDI_VERSION WDI_VERSION_1_1_6
struct adapter {
    NDIS_HANDLE handle;
    PDEVICE_OBJECT fdo, lower;
    PDRIVER_OBJECT driver;
    PIO_WORKITEM close_work;
    NDIS_WDI_OPEN_ADAPTER_COMPLETE_HANDLER open_complete;
    NDIS_WDI_CLOSE_ADAPTER_COMPLETE_HANDLER close_complete;
    struct brcm_usb *usb;
    struct brcm_wifi *wifi;
    UCHAR mac[6], multicast[32 * 6];
    ULONG filter, multicast_count;
    TLV_CONTEXT tlv;
    HANDLE worker;
    KEVENT wake;
    KSPIN_LOCK lock;
    LIST_ENTRY commands;
    struct command *current;
    BOOLEAN stopping, radio, port_created;
    BOOLEAN tag_status, signal_active, secure, pairwise;
    ULONG signal_flags, tx_serial;
    volatile LONG peer, peer_deleting;
    WDI_MAC_ADDRESS bssid;
    BOOLEAN associating;
    UCHAR early_eapol[1536], early_tid;
    ULONG early_length;
    UCHAR rx_buffer[16384];
    struct input_slot *input;
    HANDLE reader;
    KEVENT input_ready, input_space;
    ULONG input_head, input_tail, input_count;
    NTSTATUS input_status;
    NDIS_HANDLE rx_pool;
    PNET_BUFFER_LIST rx_ready;
    volatile LONG rx_enabled, rx_paused, tx_active, tx_aborting;
    KEVENT rx_drained;
    LONG rx_refs;
    BOOLEAN rx_indicating, rx_stopping;
    LONG last_quality;
    volatile LONG removed;
    NDIS_HANDLE data_handle;
    NDIS_WDI_DATA_API data;
};

struct command {
    LIST_ENTRY entry;
    struct adapter *adapter;
    PNDIS_OID_REQUEST request;
    PNET_BUFFER_LIST frame;
    NDIS_OID oid;
    PVOID request_id;
    WDI_MESSAGE_HEADER header;
    ULONG size;
    volatile LONG cancelled;
    UCHAR input[1];
};

MINIPORT_OID_REQUEST brcm_wdi_request;
MINIPORT_CANCEL_OID_REQUEST brcm_wdi_cancel;
KSTART_ROUTINE brcm_wdi_worker;
void brcm_wdi_stop(struct adapter *adapter);
MINIPORT_WDI_TAL_TXRX_INITIALIZE brcm_data_init;
MINIPORT_WDI_TAL_TXRX_DEINITIALIZE brcm_data_deinit;
void brcm_trace_command(NDIS_OID oid, ULONG transaction, NDIS_STATUS status);
void brcm_trace_scan(struct command *c, const char *stage, NTSTATUS status);
void brcm_trace_radio(ULONG transaction, BOOLEAN previous, BOOLEAN requested, NDIS_STATUS status);
void brcm_trace_stats_query(ULONG transaction, NDIS_OID active_oid, BOOLEAN active_tx, NDIS_STATUS status);
NDIS_STATUS brcm_capabilities(struct adapter *adapter, ULONG *size, UCHAR **output);
void brcm_indicate(struct command *c, ULONG id, NDIS_STATUS result, BOOLEAN unsolicited, UCHAR *buffer, ULONG size);
NDIS_STATUS brcm_station_request(struct command *c);
void brcm_station_down(struct adapter *a, WDI_ASSOC_STATUS reason);
NTSTATUS brcm_poll(struct adapter *a, ULONG timeout, ULONG tag, int *outcome);
NTSTATUS brcm_input_start(struct adapter *a, POBJECT_ATTRIBUTES oa);
void brcm_input_close(struct adapter *a);
NTSTATUS brcm_input_read(struct adapter *a, ULONG timeout_ms, ULONG *length);
void brcm_send_frame(struct command *c);
void brcm_deliver_early_eapol(struct adapter *a);
void brcm_trace_frame(BOOLEAN transmit, USHORT type, ULONG id, LONG outcome);
void brcm_trace_arp(const char *stage, USHORT operation, ULONG bytes, NTSTATUS status);
void brcm_trace_connect(const WDI_TASK_CONNECT_PARAMETERS *args);
void brcm_trace_signal(ULONG expected, ULONG direction, ULONG tlv, ULONG size, ULONG word);
void brcm_trace_assoc_frames(const struct brcm_assoc_frames *frames, NTSTATUS status);
void brcm_trace_candidate(const WDI_CONNECT_BSS_ENTRY_CONTAINER *b, ULONG allowed, ULONG denied,
                          BOOLEAN address_ok, BOOLEAN security_ok, NTSTATUS status);

#endif /* BRCM_WDI_ADAPTER_H */
