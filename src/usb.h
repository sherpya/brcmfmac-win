/* SPDX-License-Identifier: ISC */
#ifndef BRCMF_WIN_USB_H
#define BRCMF_WIN_USB_H

#include <ntddk.h>

struct brcm_usb;
struct brcm_usb_boot_info {
    ULONG chip, firmware_bytes, writes;
};
void brcm_usb_boot_info(const struct brcm_usb *usb, struct brcm_usb_boot_info *info);
#ifdef BRCMF_WDI
void brcm_trace_tx_recovery(const char *stage, ULONG requested_bytes, NTSTATUS status);
#endif

/* PASSIVE_LEVEL. The NDIS wrapper owns lower for the adapter's lifetime. */
/* firmware_directory is a borrowed Driver Store directory during open.
 * The legacy package passes NULL to use its XP installation path. */
NTSTATUS brcm_usb_open(PDEVICE_OBJECT lower, HANDLE firmware_directory, struct brcm_usb **out);

/* IRQL <= DISPATCH_LEVEL. Wakes blocked callers and prevents further I/O. */
VOID brcm_usb_stop(struct brcm_usb *usb);

/* PASSIVE_LEVEL, after all users have exited. Skip unconfiguration on unplug. */
VOID brcm_usb_close(struct brcm_usb *usb, BOOLEAN removed);

/* PASSIVE_LEVEL, nonpaged transfer buffers. The caller serializes control
 * request/response pairs. Bulk IN waits for a packet, removal, or stop. */
NTSTATUS brcm_usb_control(struct brcm_usb *usb, BOOLEAN read, PVOID buffer, ULONG length, PULONG actual);
NTSTATUS brcm_usb_bulk(struct brcm_usb *usb, BOOLEAN read, PVOID buffer, ULONG length, PULONG actual);
NTSTATUS brcm_usb_read_timed(struct brcm_usb *usb, PVOID buffer, ULONG length, PULONG actual, ULONG timeout_ms);

#endif
