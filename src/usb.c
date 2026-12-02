/* SPDX-License-Identifier: ISC
 * USB boot protocol adapted from Linux v6.12 brcmfmac/usb.c.
 * Copyright (c) 2011 Broadcom Corporation
 */
#include "usb.h"

#include <usb.h>
#define USB_KERNEL_IOCTL
#include <usbioctl.h>
#include <usbdlib.h>

#define USB_TAG 0x554d4642UL /* BFMU */
#define USB_TIMEOUT_MS 2000
#define RDL_CHUNK 1500
#define BCM43143 43143
#define POSTBOOT_ID 0xa123
#define TRX_MAGIC 0x30524448
#define TRX_UNCOMP_IMAGE 0x20
#define MAX_FIRMWARE_SIZE (4UL * 1024 * 1024)

enum download_command { DL_GETSTATE = 0, DL_GO = 2, DL_START = 3, DL_GETVER = 5, DL_RESETCFG = 8 };
enum download_state { DL_WAITING = 0, DL_READY = 1, DL_RUNNABLE = 4 };

struct trx_header {
    ULONG magic, length, crc, flags_version, offsets[3];
};

struct brcm_usb {
    PDEVICE_OBJECT lower;
    struct brcm_usb_boot_info boot_info;
    KEVENT stop;
    KMUTEX tx_mutex;
    BOOLEAN configured;
    UCHAR interface_number;
    USBD_PIPE_HANDLE rx, tx;
    USHORT tx_packet_size;
    BOOLEAN tx_timeout_reset; /* Protected by tx_mutex after firmware boot. */
    /* Resident staging for short control transfers during initialization. */
    union {
        USB_CONFIGURATION_DESCRIPTOR config;
        struct {
            ULONG chip, rev, ram_size, ram_base, board, board_rev;
        } id;
        struct {
            ULONG state, bytes;
        } dl;
    } reply;
};

static PVOID alloc_zero(SIZE_T size)
{
#ifdef BRCMF_WDI
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, size, USB_TAG);
#else
    PVOID p = ExAllocatePoolWithTag(NonPagedPool, size, USB_TAG);
    if (p)
        RtlZeroMemory(p, size);
    return p;
#endif
}

static NTSTATUS NTAPI urb_complete(PDEVICE_OBJECT device, PIRP irp, PVOID event)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(irp);
    KeSetEvent((PKEVENT)event, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS submit(struct brcm_usb *usb, PURB urb, ULONG timeout_ms, BOOLEAN cleanup)
{
    KEVENT done;
    PVOID objects[2] = {&done, &usb->stop};
    LARGE_INTEGER timeout;
    PIRP irp;
    PIO_STACK_LOCATION stack;
    NTSTATUS status;

    if (!cleanup && KeReadStateEvent(&usb->stop))
        return STATUS_DEVICE_NOT_CONNECTED;
    irp = IoAllocateIrp(usb->lower->StackSize, FALSE);
    if (!irp)
        return STATUS_INSUFFICIENT_RESOURCES;
    KeInitializeEvent(&done, NotificationEvent, FALSE);
    stack = IoGetNextIrpStackLocation(irp);
    stack->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    stack->Parameters.DeviceIoControl.IoControlCode = IOCTL_INTERNAL_USB_SUBMIT_URB;
    stack->Parameters.Others.Argument1 = urb;
    IoSetCompletionRoutine(irp, urb_complete, &done, TRUE, TRUE, TRUE);
    status = IoCallDriver(usb->lower, irp);
    if (status == STATUS_PENDING) {
        timeout.QuadPart = -(LONGLONG)timeout_ms * 10000;
        status = KeWaitForMultipleObjects(cleanup ? 1 : 2, objects, WaitAny, Executive, KernelMode, FALSE,
                                          timeout_ms ? &timeout : NULL, NULL);
        if (status != STATUS_WAIT_0) {
            /* The completion routine retains ownership even if completion
             * wins the race with cancellation. Drain before freeing the IRP. */
            IoCancelIrp(irp);
            KeWaitForSingleObject(&done, Executive, KernelMode, FALSE, NULL);
            IoFreeIrp(irp);
            return status == STATUS_TIMEOUT ? STATUS_IO_TIMEOUT : STATUS_DEVICE_NOT_CONNECTED;
        }
    }
    status = irp->IoStatus.Status;
    IoFreeIrp(irp);
    if (urb->UrbHeader.Status == USBD_STATUS_DEVICE_GONE)
        return STATUS_DEVICE_NOT_CONNECTED;
    if (urb->UrbHeader.Status == USBD_STATUS_TIMEOUT)
        return STATUS_IO_TIMEOUT;
    if (!USBD_SUCCESS(urb->UrbHeader.Status) && NT_SUCCESS(status))
        return STATUS_IO_DEVICE_ERROR;
    return status;
}

static NTSTATUS control(struct brcm_usb *usb, USHORT function, UCHAR request, BOOLEAN read, PVOID buffer, ULONG length,
                        PULONG actual)
{
    PURB urb;
    NTSTATUS status;
    ULONG flags = read ? USBD_TRANSFER_DIRECTION_IN | USBD_SHORT_TRANSFER_OK : 0;

    *actual = 0;
    if (!buffer || !length || length > MAXUSHORT)
        return STATUS_INVALID_PARAMETER;
    urb = alloc_zero(sizeof(*urb));
    if (!urb)
        return STATUS_INSUFFICIENT_RESOURCES;
    UsbBuildVendorRequest(urb, function, sizeof(struct _URB_CONTROL_VENDOR_OR_CLASS_REQUEST), flags, 0, request, 0,
                          usb->interface_number, buffer, NULL, length, NULL);
    status = submit(usb, urb, USB_TIMEOUT_MS, FALSE);
    if (NT_SUCCESS(status)) {
        ULONG size = urb->UrbControlVendorClassRequest.TransferBufferLength;
        if (size > length || (!read && size != length))
            status = STATUS_DEVICE_DATA_ERROR;
        else
            *actual = size;
    }
    ExFreePool(urb);
    return status;
}

NTSTATUS brcm_usb_control(struct brcm_usb *usb, BOOLEAN read, PVOID buffer, ULONG length, PULONG actual)
{
    return control(usb, URB_FUNCTION_CLASS_INTERFACE, read ? 1 : 0, read, buffer, length, actual);
}

static NTSTATUS reset_pipe(struct brcm_usb *usb, PURB urb, USBD_PIPE_HANDLE pipe)
{
    RtlZeroMemory(urb, sizeof(*urb));
    urb->UrbHeader.Function = URB_FUNCTION_RESET_PIPE;
    urb->UrbHeader.Length = sizeof(struct _URB_PIPE_REQUEST);
    urb->UrbPipeRequest.PipeHandle = pipe;
    return submit(usb, urb, USB_TIMEOUT_MS, FALSE);
}

#ifndef BRCMF_WDI
static void brcm_trace_tx_recovery(const char *stage, ULONG requested_bytes, NTSTATUS status)
{
    DbgPrint("brcmfmac: bulk OUT %s (%lu bytes, status 0x%08lx)\n", stage, requested_bytes, (ULONG)status);
}
#endif

static NTSTATUS bulk(struct brcm_usb *usb, BOOLEAN read, PVOID buffer, ULONG length, PULONG actual, ULONG timeout_ms)
{
    PURB urb = alloc_zero(sizeof(*urb));
    USBD_PIPE_HANDLE pipe = read ? usb->rx : usb->tx;
    ULONG flags = read ? USBD_TRANSFER_DIRECTION_IN | USBD_SHORT_TRANSFER_OK : 0;
    NTSTATUS status;

    *actual = 0;
    if (!urb)
        return STATUS_INSUFFICIENT_RESOURCES;
    UsbBuildInterruptOrBulkTransferRequest(urb, sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER), pipe, buffer, NULL,
                                           length, flags, NULL);
    status = submit(usb, urb, timeout_ms, FALSE);
    if (NT_SUCCESS(status)) {
        ULONG size = urb->UrbBulkOrInterruptTransfer.TransferBufferLength;
        if (size > length || (!read && size != length))
            status = STATUS_DEVICE_DATA_ERROR;
        else
            *actual = size;
    } else if (!read && status == STATUS_IO_TIMEOUT && usb->boot_info.chip == POSTBOOT_ID) {
        /* submit has drained the cancelled IRP. tx_mutex excludes the next
         * write until the reset completes, including a terminating ZLP. */
        if (!usb->tx_timeout_reset && !KeReadStateEvent(&usb->stop)) {
            NTSTATUS reset_status;
            usb->tx_timeout_reset = TRUE;
            reset_status = reset_pipe(usb, urb, pipe);
            brcm_trace_tx_recovery("EndpointReset", length, reset_status);
        }
    } else if (urb->UrbHeader.Status == USBD_STATUS_STALL_PID || urb->UrbHeader.Status == USBD_STATUS_ENDPOINT_HALTED) {
        reset_pipe(usb, urb, pipe);
    }
    ExFreePool(urb);
    return status;
}

NTSTATUS brcm_usb_bulk(struct brcm_usb *usb, BOOLEAN read, PVOID buffer, ULONG length, PULONG actual)
{
    NTSTATUS status;
    ULONG ignored;

    *actual = 0;
    if (!buffer || !length)
        return STATUS_INVALID_PARAMETER;
    if (read)
        return bulk(usb, TRUE, buffer, length, actual, 0);

    /* Linux sets URB_ZERO_PACKET. Keep a terminating ZLP adjacent to its
     * payload even if two transmitters enter concurrently. */
    KeWaitForSingleObject(&usb->tx_mutex, Executive, KernelMode, FALSE, NULL);
    status = bulk(usb, FALSE, buffer, length, actual, USB_TIMEOUT_MS);
    if (NT_SUCCESS(status) && length % usb->tx_packet_size == 0) {
        status = bulk(usb, FALSE, NULL, 0, &ignored, USB_TIMEOUT_MS);
        if (!NT_SUCCESS(status))
            *actual = 0;
    }
    if (usb->tx_timeout_reset && NT_SUCCESS(status)) {
        usb->tx_timeout_reset = FALSE;
        brcm_trace_tx_recovery("WriteResumed", length, status);
    }
    KeReleaseMutex(&usb->tx_mutex, FALSE);
    return status;
}

NTSTATUS brcm_usb_read_timed(struct brcm_usb *usb, PVOID buffer, ULONG length, PULONG actual, ULONG timeout_ms)
{
    if (!buffer || !length || !timeout_ms)
        return STATUS_INVALID_PARAMETER;
    return bulk(usb, TRUE, buffer, length, actual, timeout_ms);
}

static NTSTATUS get_config(struct brcm_usb *usb, PUSB_CONFIGURATION_DESCRIPTOR buf, ULONG size)
{
    PURB urb = alloc_zero(sizeof(*urb));
    NTSTATUS status;

    if (!urb)
        return STATUS_INSUFFICIENT_RESOURCES;
    UsbBuildGetDescriptorRequest(urb, sizeof(struct _URB_CONTROL_DESCRIPTOR_REQUEST), USB_CONFIGURATION_DESCRIPTOR_TYPE,
                                 0, 0, buf, NULL, size, NULL);
    status = submit(usb, urb, USB_TIMEOUT_MS, FALSE);
    if (NT_SUCCESS(status) && urb->UrbControlDescriptorRequest.TransferBufferLength != size)
        status = STATUS_DEVICE_DATA_ERROR;
    ExFreePool(urb);
    return status;
}

/* This driver binds a single-interface BCM43143. Check descriptor boundaries
 * before passing the configuration to the XP USBD library. */
static PUSB_INTERFACE_DESCRIPTOR wlan_interface(PUSB_CONFIGURATION_DESCRIPTOR cfg, ULONG size)
{
    PUCHAR p = (PUCHAR)cfg;
    ULONG pos = cfg->bLength;
    PUSB_INTERFACE_DESCRIPTOR intf = NULL;
    ULONG eps = 0;
    if (cfg->bDescriptorType != USB_CONFIGURATION_DESCRIPTOR_TYPE || cfg->bLength != sizeof(*cfg) ||
        cfg->wTotalLength != size || cfg->bNumInterfaces != 1)
        return NULL;
    while (pos < size) {
        ULONG n = p[pos];
        if (n < 2 || n > size - pos)
            return NULL;
        switch (p[pos + 1]) {
        case USB_INTERFACE_DESCRIPTOR_TYPE:
            if (n < sizeof(*intf) || intf)
                return NULL;
            intf = (PUSB_INTERFACE_DESCRIPTOR)(p + pos);
            if (intf->bAlternateSetting || intf->bInterfaceClass != 0xff || intf->bInterfaceSubClass != 2 ||
                intf->bInterfaceProtocol != 0xff)
                return NULL;
            break;
        case USB_ENDPOINT_DESCRIPTOR_TYPE:
            if (!intf || n < sizeof(USB_ENDPOINT_DESCRIPTOR))
                return NULL;
            ++eps;
            break;
        }
        pos += n;
    }
    return intf && eps >= 2 && eps <= 30 && eps == intf->bNumEndpoints ? intf : NULL;
}

static NTSTATUS configure(struct brcm_usb *usb)
{
    PUSB_CONFIGURATION_DESCRIPTOR cfg;
    USBD_INTERFACE_LIST_ENTRY list[2] = {0};
    PUSBD_INTERFACE_INFORMATION intf;
    PURB urb = NULL;
    ULONG size, i;
    NTSTATUS status;

    status = get_config(usb, &usb->reply.config, sizeof(usb->reply.config));
    if (!NT_SUCCESS(status))
        return status;
    size = usb->reply.config.wTotalLength;
    if (size < sizeof(*cfg) || size > 4096)
        return STATUS_DEVICE_DATA_ERROR;
    cfg = alloc_zero(size);
    if (!cfg)
        return STATUS_INSUFFICIENT_RESOURCES;
    status = get_config(usb, cfg, size);
    if (!NT_SUCCESS(status))
        goto out;
    list[0].InterfaceDescriptor = wlan_interface(cfg, size);
    if (!list[0].InterfaceDescriptor) {
        status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto out;
    }
    urb = USBD_CreateConfigurationRequestEx(cfg, list);
    if (!urb) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto out;
    }
    status = submit(usb, urb, USB_TIMEOUT_MS, FALSE);
    if (!NT_SUCCESS(status))
        goto out;
    usb->configured = TRUE;
    intf = list[0].Interface;
    if (!intf || intf->NumberOfPipes != list[0].InterfaceDescriptor->bNumEndpoints) {
        status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto out;
    }
    usb->interface_number = intf->InterfaceNumber;
    for (i = 0; i < intf->NumberOfPipes; ++i) {
        PUSBD_PIPE_INFORMATION pipe = &intf->Pipes[i];
        if (pipe->PipeType != UsbdPipeTypeBulk || !pipe->MaximumPacketSize)
            continue;
        if (USB_ENDPOINT_DIRECTION_IN(pipe->EndpointAddress)) {
            if (!usb->rx)
                usb->rx = pipe->PipeHandle;
        } else if (!usb->tx) {
            usb->tx = pipe->PipeHandle;
            usb->tx_packet_size = pipe->MaximumPacketSize;
        }
    }
    if (!usb->rx || !usb->tx)
        status = STATUS_DEVICE_CONFIGURATION_ERROR;
out:
    if (urb)
        ExFreePool(urb);
    ExFreePool(cfg);
    return status;
}

static NTSTATUS download_command(struct brcm_usb *usb, UCHAR command, ULONG reply_size, ULONG minimum)
{
    ULONG actual;
    NTSTATUS status;

    RtlZeroMemory(&usb->reply, sizeof(usb->reply));
    status = control(usb, URB_FUNCTION_VENDOR_INTERFACE, command, TRUE, &usb->reply, reply_size, &actual);
    if (NT_SUCCESS(status) && actual < minimum)
        return STATUS_DEVICE_DATA_ERROR;
    return status;
}

static BOOLEAN valid_trx(const UCHAR *image, ULONG length)
{
    const struct trx_header *header = (const struct trx_header *)image;
    ULONG i, bit, crc = MAXULONG;
    if (length < sizeof(*header) || header->magic != TRX_MAGIC || header->length != length ||
        !(header->flags_version & TRX_UNCOMP_IMAGE) || !header->offsets[0] ||
        header->offsets[0] > length - sizeof(*header))
        return FALSE;
    /* TRX uses reflected CRC-32 starting at flags_version, without final xor. */
    for (i = FIELD_OFFSET(struct trx_header, flags_version); i < length; ++i) {
        crc ^= image[i];
        for (bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320UL : 0);
    }
    return crc == header->crc;
}

static NTSTATUS read_firmware(HANDLE directory, PUCHAR *image, PULONG size)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\SystemRoot\\System32\\drivers\\brcmfmac43143.bin");
    UNICODE_STRING relative = RTL_CONSTANT_STRING(L"brcmfmac43143.bin");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    FILE_STANDARD_INFORMATION info;
    HANDLE file;
    ULONG length;
    PUCHAR buffer;
    NTSTATUS status;

    InitializeObjectAttributes(&oa, directory ? &relative : &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE,
                               directory, NULL);
    status = ZwCreateFile(&file, FILE_READ_DATA | SYNCHRONIZE, &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                          FILE_OPEN, FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (!NT_SUCCESS(status))
        return status;
    status = ZwQueryInformationFile(file, &iosb, &info, sizeof(info), FileStandardInformation);
    if (!NT_SUCCESS(status))
        goto out;
    if (info.EndOfFile.QuadPart < (LONGLONG)sizeof(struct trx_header) || info.EndOfFile.QuadPart > MAX_FIRMWARE_SIZE) {
        status = STATUS_INVALID_IMAGE_FORMAT;
        goto out;
    }
    length = info.EndOfFile.LowPart;
    buffer = alloc_zero(length);
    if (!buffer) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto out;
    }
    status = ZwReadFile(file, NULL, NULL, NULL, &iosb, buffer, length, NULL, NULL);
    if (NT_SUCCESS(status) && (iosb.Information != length || !valid_trx(buffer, length)))
        status = STATUS_INVALID_IMAGE_FORMAT;
    if (NT_SUCCESS(status)) {
        *image = buffer;
        *size = length;
    } else {
        ExFreePool(buffer);
    }
out:
    ZwClose(file);
    return status;
}

static void delay_ms(ULONG ms)
{
    LARGE_INTEGER delay;
    delay.QuadPart = -(LONGLONG)ms * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &delay);
}

static NTSTATUS download(struct brcm_usb *usb, PUCHAR image, ULONG length)
{
    ULONG sent = 0, acknowledged = 0;
    ULONG actual, chunk;
    ULONGLONG last_progress;
    NTSTATUS status;

    status = download_command(usb, DL_START, sizeof(usb->reply.dl), sizeof(usb->reply.dl));
    if (!NT_SUCCESS(status))
        return status;
    if (usb->reply.dl.state != DL_WAITING || usb->reply.dl.bytes != 0)
        return STATUS_DEVICE_PROTOCOL_ERROR;
    last_progress = KeQueryInterruptTime();
    for (;;) {
        if (acknowledged == sent && sent < length) {
            chunk = min(length - sent, RDL_CHUNK);
            /* The boot ROM requires a short final packet on every write. */
            if (chunk % 64 == 0)
                chunk -= 4;
            status = bulk(usb, FALSE, image + sent, chunk, &actual, USB_TIMEOUT_MS);
            if (!NT_SUCCESS(status))
                return status;
            sent += chunk;
            ++usb->boot_info.writes;
        }
        status = download_command(usb, DL_GETSTATE, sizeof(usb->reply.dl), sizeof(usb->reply.dl));
        if (!NT_SUCCESS(status))
            return status;
        if (usb->reply.dl.bytes > sent || usb->reply.dl.bytes < acknowledged)
            return STATUS_DEVICE_PROTOCOL_ERROR;
        if (usb->reply.dl.state == DL_RUNNABLE) {
            if (usb->reply.dl.bytes != length)
                return STATUS_DEVICE_DATA_ERROR;
            DbgPrint("brcmfmac: boot ROM acknowledged %lu firmware bytes\n", usb->reply.dl.bytes);
            usb->boot_info.firmware_bytes = usb->reply.dl.bytes;
            return download_command(usb, DL_GO, sizeof(usb->reply.dl), 0);
        }
        if (usb->reply.dl.state != DL_READY && usb->reply.dl.state != DL_WAITING) {
            DbgPrint("brcmfmac: firmware rejected at byte %lu (boot ROM state %lu)\n", usb->reply.dl.bytes,
                     usb->reply.dl.state);
            return STATUS_DEVICE_DATA_ERROR;
        }
        if (usb->reply.dl.bytes != acknowledged) {
            acknowledged = usb->reply.dl.bytes;
            last_progress = KeQueryInterruptTime();
        } else {
            if (KeQueryInterruptTime() - last_progress >= USB_TIMEOUT_MS * 10000ULL)
                return STATUS_IO_TIMEOUT;
            delay_ms(1);
        }
    }
}

static NTSTATUS boot(struct brcm_usb *usb, HANDLE directory)
{
    PUCHAR image = NULL;
    ULONG length = 0, tries;
    NTSTATUS status;

    status = download_command(usb, DL_GETVER, sizeof(usb->reply.id), 2 * sizeof(ULONG));
    if (!NT_SUCCESS(status))
        return status;
    if (usb->reply.id.chip != POSTBOOT_ID) {
        if (usb->reply.id.chip != BCM43143)
            return STATUS_NOT_SUPPORTED;
        status = read_firmware(directory, &image, &length);
        if (!NT_SUCCESS(status)) {
            DbgPrint("brcmfmac: cannot load brcmfmac43143.bin (0x%08lx)\n", (ULONG)status);
            return status;
        }
        status = download(usb, image, length);
        ExFreePool(image);
        if (!NT_SUCCESS(status))
            return status;

        for (tries = 0; tries < 10; ++tries) {
            delay_ms(100);
            status = download_command(usb, DL_GETVER, sizeof(usb->reply.id), sizeof(ULONG));
            if (NT_SUCCESS(status) && usb->reply.id.chip == POSTBOOT_ID)
                break;
            if (status == STATUS_DEVICE_NOT_CONNECTED || status == STATUS_NO_SUCH_DEVICE)
                return status;
        }
        if (tries == 10)
            return STATUS_DEVICE_NOT_READY;
    }
    DbgPrint("brcmfmac: postboot chip 0x%lx (%s start)\n", usb->reply.id.chip, length ? "cold" : "warm");
    usb->boot_info.chip = usb->reply.id.chip;
    return download_command(usb, DL_RESETCFG, sizeof(usb->reply.id), 0);
}

NTSTATUS brcm_usb_open(PDEVICE_OBJECT lower, HANDLE firmware_directory, struct brcm_usb **out)
{
    struct brcm_usb *usb;
    NTSTATUS status;

    *out = NULL;
    if (!lower)
        return STATUS_INVALID_PARAMETER;
    usb = alloc_zero(sizeof(*usb));
    if (!usb)
        return STATUS_INSUFFICIENT_RESOURCES;
    usb->lower = lower;
    KeInitializeEvent(&usb->stop, NotificationEvent, FALSE);
    KeInitializeMutex(&usb->tx_mutex, 0);
    status = configure(usb);
    if (NT_SUCCESS(status))
        status = boot(usb, firmware_directory);
    if (!NT_SUCCESS(status)) {
        DbgPrint("brcmfmac: USB initialization failed (0x%08lx)\n", (ULONG)status);
        brcm_usb_close(usb, status == STATUS_DEVICE_NOT_CONNECTED || status == STATUS_NO_SUCH_DEVICE);
        return status;
    }
    *out = usb;
    return STATUS_SUCCESS;
}

VOID brcm_usb_stop(struct brcm_usb *usb)
{
    KeSetEvent(&usb->stop, IO_NO_INCREMENT, FALSE);
}

void brcm_usb_boot_info(const struct brcm_usb *usb, struct brcm_usb_boot_info *info)
{
    *info = usb->boot_info;
}

VOID brcm_usb_close(struct brcm_usb *usb, BOOLEAN removed)
{
    brcm_usb_stop(usb);
    if (usb->configured && !removed) {
        PURB urb = alloc_zero(sizeof(*urb));
        if (urb) {
            UsbBuildSelectConfigurationRequest(urb, sizeof(struct _URB_SELECT_CONFIGURATION), NULL);
            submit(usb, urb, USB_TIMEOUT_MS, TRUE);
            ExFreePool(urb);
        }
    }
    ExFreePool(usb);
}
