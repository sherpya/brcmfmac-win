/* SPDX-License-Identifier: ISC */
#ifndef BRCMF_WIN_USB_H
#define BRCMF_WIN_USB_H

#include <ntddk.h>

struct brcm_usb;

/* PASSIVE_LEVEL. The NDIS wrapper owns lower for the adapter's lifetime. */
NTSTATUS brcm_usb_open(PDEVICE_OBJECT lower, struct brcm_usb **out);

/* IRQL <= DISPATCH_LEVEL. Wakes blocked callers and prevents further I/O. */
VOID brcm_usb_stop(struct brcm_usb *usb);

/* PASSIVE_LEVEL, after all users have exited. Skip unconfiguration on unplug. */
VOID brcm_usb_close(struct brcm_usb *usb, BOOLEAN removed);

/* PASSIVE_LEVEL, nonpaged transfer buffers. The caller serializes control
 * request/response pairs. Bulk IN waits for a packet, removal, or stop. */
NTSTATUS brcm_usb_control(struct brcm_usb *usb, BOOLEAN read, PVOID buffer, ULONG length, PULONG actual);
NTSTATUS brcm_usb_bulk(struct brcm_usb *usb, BOOLEAN read, PVOID buffer, ULONG length, PULONG actual);

#endif
