/* SPDX-License-Identifier: ISC */
#include <ntifs.h>
#include "adapter.h"

/* The reader keeps bulk IN posted while the command worker sends TCP ACKs
 * or talks to the firmware. Only the command worker consumes completed
 * packets, including EAPOL and per-frame TX status, in USB arrival order. */
#define SLOT_COUNT 32
struct input_slot {
    ULONG length;
    UCHAR bytes[sizeof(((struct adapter *)0)->rx_buffer)];
};

static KSTART_ROUTINE reader;
static void reader(PVOID context)
{
    struct adapter *a = context;
    KIRQL irql;
    NTSTATUS status = STATUS_DEVICE_NOT_CONNECTED;
    ULONG errors = 0;
    for (;;) {
        struct input_slot *slot;
        KeWaitForSingleObject(&a->input_space, Executive, KernelMode, FALSE, NULL);
        KeAcquireSpinLock(&a->lock, &irql);
        if (a->stopping) {
            KeReleaseSpinLock(&a->lock, irql);
            break;
        }
        slot = &a->input[a->input_tail];
        KeReleaseSpinLock(&a->lock, irql);
        status = brcm_usb_bulk(a->usb, TRUE, slot->bytes, sizeof(slot->bytes), &slot->length);
        if (!NT_SUCCESS(status)) {
            LARGE_INTEGER pause;
            if (status == STATUS_DEVICE_NOT_CONNECTED || a->removed || ++errors == 3)
                break;
            pause.QuadPart = -100000;
            KeDelayExecutionThread(KernelMode, FALSE, &pause);
            continue;
        }
        errors = 0;
        if (!slot->length) continue;
        KeAcquireSpinLock(&a->lock, &irql);
        a->input_tail = (a->input_tail + 1) % SLOT_COUNT;
        if (++a->input_count == SLOT_COUNT)
            KeClearEvent(&a->input_space);
        KeSetEvent(&a->input_ready, IO_NO_INCREMENT, FALSE);
        KeSetEvent(&a->wake, IO_NO_INCREMENT, FALSE);
        KeReleaseSpinLock(&a->lock, irql);
    }
    KeAcquireSpinLock(&a->lock, &irql);
    a->input_status = NT_SUCCESS(status) ? STATUS_DEVICE_NOT_CONNECTED : status;
    KeSetEvent(&a->input_ready, IO_NO_INCREMENT, FALSE);
    KeSetEvent(&a->wake, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&a->lock, irql);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

NTSTATUS brcm_input_start(struct adapter *a, POBJECT_ATTRIBUTES oa)
{
    NTSTATUS rc;
    a->input = ExAllocatePool2(POOL_FLAG_NON_PAGED, SLOT_COUNT * sizeof(*a->input), 'iFcB');
    if (!a->input) return STATUS_INSUFFICIENT_RESOURCES;
    a->input_head = a->input_tail = a->input_count = 0;
    a->input_status = STATUS_SUCCESS;
    KeClearEvent(&a->input_ready);
    KeSetEvent(&a->input_space, IO_NO_INCREMENT, FALSE);
    rc = PsCreateSystemThread(&a->reader, SYNCHRONIZE, oa, NULL, NULL, reader, a);
    if (!NT_SUCCESS(rc)) {
        ExFreePoolWithTag(a->input, 'iFcB');
        a->input = NULL;
    }
    return rc;
}

NTSTATUS brcm_input_read(struct adapter *a, ULONG timeout_ms, ULONG *length)
{
    KIRQL irql;
    NTSTATUS rc;
    struct input_slot *slot;
    LARGE_INTEGER timeout;
    *length = 0;
    timeout.QuadPart = -10000LL * timeout_ms;
    rc = KeWaitForSingleObject(&a->input_ready, Executive, KernelMode, FALSE, &timeout);
    if (rc == STATUS_TIMEOUT) return STATUS_IO_TIMEOUT;
    KeAcquireSpinLock(&a->lock, &irql);
    if (a->stopping || !a->input_count) {
        rc = a->stopping ? STATUS_CANCELLED : a->input_status;
        KeReleaseSpinLock(&a->lock, irql);
        return rc;
    }
    slot = &a->input[a->input_head];
    KeReleaseSpinLock(&a->lock, irql);
    *length = slot->length;
    RtlCopyMemory(a->rx_buffer, slot->bytes, *length);
    KeAcquireSpinLock(&a->lock, &irql);
    a->input_head = (a->input_head + 1) % SLOT_COUNT;
    if (!--a->input_count && NT_SUCCESS(a->input_status) && !a->stopping)
        KeClearEvent(&a->input_ready);
    KeSetEvent(&a->input_space, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&a->lock, irql);
    return STATUS_SUCCESS;
}

void brcm_input_close(struct adapter *a)
{
    if (a->reader) {
        ZwWaitForSingleObject(a->reader, FALSE, NULL);
        ZwClose(a->reader);
        a->reader = NULL;
        ExFreePoolWithTag(a->input, 'iFcB');
        a->input = NULL;
    }
}
