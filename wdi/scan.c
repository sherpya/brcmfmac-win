/* SPDX-License-Identifier: ISC */
#include "scan.h"
#include "adapter.h"

/* The worker consumes queued bulk IN packets and checks for cancellation between reads. */
NTSTATUS brcm_scan_run(struct command *c, BOOLEAN passive, const UCHAR *ssid, UCHAR ssid_length,
                       brcm_bss_visitor *visit)
{
    struct adapter *a = c->adapter;
    const ULONGLONG deadline = KeQueryInterruptTime() + 15ULL * 10000000;
    NTSTATUS status = brcm_wifi_scan(a->wifi, passive, ssid, ssid_length);
    brcm_trace_scan(c, "FirmwareRequestReturned", status);
    if (!NT_SUCCESS(status))
        return status;
    for (;;) {
        int unused;
        if (InterlockedCompareExchange(&c->cancelled, 0, 0)) {
            status = STATUS_CANCELLED;
            break;
        }
        if (KeQueryInterruptTime() >= deadline) {
            status = STATUS_IO_TIMEOUT;
            break;
        }
        status = brcm_poll(a, 250, 0, &unused);
        if (status == STATUS_IO_TIMEOUT)
            continue;
        if (!NT_SUCCESS(status))
            break;
        status = brcm_wifi_scan_status(a->wifi);
        if (status != STATUS_PENDING)
            break;
    }
    brcm_trace_scan(c, "ScanWaitEnded", status);
    if (NT_SUCCESS(status))
        status = brcm_wifi_visit_bss(a->wifi, visit, c);
    else
        brcm_wifi_end_scan(a->wifi);
    return status;
}
